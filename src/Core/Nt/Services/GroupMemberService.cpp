#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] bool
    isDeletedMemberObj(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> o) {
        return toBool(isolate, getProp(ctx, o, "isDelete"), false);
    }

    [[nodiscard]] auto parseGroupMemberObj(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const std::int64_t           groupId,
                                           const v8::Local<v8::Object>  o) -> Nt::GroupMemberInfo {
        Nt::GroupMemberInfo m{};
        m.groupId                = groupId;
        m.uid                    = toUtf8(isolate, getProp(ctx, o, "uid"));
        m.uin                    = toInt64(ctx, getProp(ctx, o, "uin"));
        m.nickname               = toUtf8(isolate, getProp(ctx, o, "nick"));
        m.card                   = toUtf8(isolate, getProp(ctx, o, "cardName"));
        const int roleNum        = toInt32(ctx, getProp(ctx, o, "role"));
        m.role                   = roleNum == 4 ? "owner" : roleNum == 3 ? "admin" : "member";
        m.specialTitle           = toUtf8(isolate, getProp(ctx, o, "memberSpecialTitle"));
        m.specialTitleExpireTime = toInt64(ctx, getProp(ctx, o, "specialTitleExpireTime"));
        m.joinTime               = toInt64(ctx, getProp(ctx, o, "joinTime"));
        m.lastSpeakTime          = toInt64(ctx, getProp(ctx, o, "lastSpeakTime"));
        m.shutUpTimestamp        = toInt64(ctx, getProp(ctx, o, "shutUpTime"));
        m.level      = toInt32(ctx, getProp(ctx, o, "memberRealLevel"), toInt32(ctx, getProp(ctx, o, "memberLevel")));
        m.unfriendly = (toInt32(ctx, getProp(ctx, o, "creditLevel"), 0) == 1);
        if (m.uin == 0 && !m.uid.empty()) {
            m.uin = resolveUinFromKernelSync(isolate, ctx, m.uid);
        } else if (m.uin > 0 && !m.uid.empty()) {
            NtStore::instance().recordUidUin(m.uid, m.uin);
        }
        if (m.uin > 0) {
            m.avatarUrl = formatUserAvatarUrl(m.uin);
        }
        if (!m.uid.empty()) {
            (void) NtStore::instance().upsertGroupMemberSnapshot(groupId, m);
        }
        return m;
    }

    void enrichMembersFromCachedProfilesSync(v8::Isolate*                      isolate,
                                             const v8::Local<v8::Context>      ctx,
                                             const std::int64_t                groupId,
                                             std::vector<Nt::GroupMemberInfo>& out) {
        if (out.empty()) {
            return;
        }
        std::vector<std::string> allUids;
        allUids.reserve(out.size());
        for (const auto& m: out) {
            if (!m.uid.empty()) {
                allUids.push_back(m.uid);
            }
        }
        v8::Local<v8::Value> profileMap;
        if (!allUids.empty()) {
            if (const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
                !profSvc.IsEmpty()) {
                v8::Local<v8::Value> pArgs[2] = {
                        v8Str(isolate, "CloverCore"),
                        makeV8StringArray(isolate, ctx, allUids),
                };
                if (auto pm = callMethod(ctx, profSvc, "getCoreAndBaseInfo", pArgs); pm && !pm->IsEmpty()) {
                    profileMap = *pm;
                }
            }
        }
        const auto self        = NtStore::instance().getSelfAccount();
        const auto grp         = NtStore::instance().getGroup(groupId);
        bool       selfIsOwner = grp ? grp->isOwner : false;
        bool       selfIsAdmin = grp ? grp->isAdmin : false;
        if (!grp && self.uin > 0) {
            for (const auto& m: out) {
                if (m.uin == self.uin) {
                    selfIsOwner = (m.role == "owner");
                    selfIsAdmin = (m.role == "owner" || m.role == "admin");
                    break;
                }
            }
        }
        for (auto& m: out) {
            m.groupId = groupId;
            if (!profileMap.IsEmpty() && !m.uid.empty()) {
                if (const auto pv = lookupV8MapOrObject(isolate, ctx, profileMap, m.uid);
                    !pv.IsEmpty() && pv->IsObject()) {
                    const auto pObj = pv.As<v8::Object>();
                    if (const auto baseVal = getProp(ctx, pObj, "baseInfo");
                        !baseVal.IsEmpty() && baseVal->IsObject()) {
                        const auto base = baseVal.As<v8::Object>();
                        if (m.sex == 0) {
                            m.sex = toInt32(ctx, getProp(ctx, base, "sex"), 0);
                        }
                        if (m.age == 0) {
                            m.age = toInt32(ctx, getProp(ctx, base, "age"), 0);
                        }
                    }
                }
            }
            m.cardChangeable =
                    selfIsOwner || (selfIsAdmin && m.role == "member") || (self.uin > 0 && m.uin == self.uin);
        }
    }

    [[nodiscard]] auto extractMembersFromResult(v8::Isolate*                 isolate,
                                                const v8::Local<v8::Context> ctx,
                                                const std::int64_t           groupId,
                                                const v8::Local<v8::Value>   v,
                                                bool* outSawDeleted = nullptr) -> std::vector<Nt::GroupMemberInfo> {
        std::vector<Nt::GroupMemberInfo> out;
        if (!v->IsObject()) {
            return out;
        }
        const auto resObj = getProp(ctx, v.As<v8::Object>(), "result");
        if (resObj.IsEmpty() || !resObj->IsObject()) {
            return out;
        }
        const auto infos = getProp(ctx, resObj.As<v8::Object>(), "infos");
        forEachV8MapOrObject(isolate, ctx, infos, [&](const std::string&, const v8::Local<v8::Value> val) {
            if (!val->IsObject()) {
                return;
            }
            const auto valObj = val.As<v8::Object>();
            if (isDeletedMemberObj(isolate, ctx, valObj)) {
                if (outSawDeleted != nullptr) {
                    *outSawDeleted = true;
                }
                return;
            }
            out.push_back(parseGroupMemberObj(isolate, ctx, groupId, valObj));
        });
        enrichMembersFromCachedProfilesSync(isolate, ctx, groupId, out);
        return out;
    }

    [[nodiscard]] auto requireGroupMemberUid(NtEngineServiceBackend& backend,
                                             const std::int64_t      groupId,
                                             const std::int64_t      userUin) -> Async::Future<std::string> {
        if (groupId <= 0 || userUin <= 0) {
            co_return unexpected(
                    makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId or userUin"));
        }
        if (auto uid = co_await backend.resolveUid(userUin); uid && !uid->empty()) {
            co_return std::move(*uid);
        }
        if (auto mem = co_await backend.getGroupMemberInfo(groupId, userUin, true);
            mem && *mem && !(*mem)->uid.empty()) {
            co_return std::move((*mem)->uid);
        }
        co_return unexpected(makeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("Member {} UID not found in group {}", userUin, groupId)));
    }

} // namespace

auto NtEngineServiceBackend::getGroupList(const bool forceRefresh) -> Async::Future<std::vector<Nt::GroupInfo>> {
    if (!forceRefresh) {
        if (const auto cached = NtStore::instance().listGroups(); !cached.empty()) {
            return Async::Future<std::vector<Nt::GroupInfo>>::resolved(cached);
        }
    }
    return NtSessionBridge::instance().runAsync<std::vector<Nt::GroupInfo>>(
            [forceRefresh](v8::Isolate*                                      iso,
                           const v8::Local<v8::Context>                      ctx,
                           const Async::Promise<std::vector<Nt::GroupInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto                 waitFut = NtEventRouter::instance().awaitGroupListUpdate(iso, ctx, 5000);
                v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, forceRefresh)};
                const auto           res     = callMethod(ctx, grpSvc, "getGroupList", args);
                if (!res) {
                    NtEventRouter::instance().cancelGroupListUpdate(res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                               const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getGroupList"); !ok) {
                                NtEventRouter::instance().cancelGroupListUpdate(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<Nt::GroupInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.resolve(NtStore::instance().listGroups());
                                }
                            });
                        },
                        [p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelGroupListUpdate(err);
                            p.reject(err);
                        });
            });
}

auto NtEngineServiceBackend::getGroupInfo(const std::int64_t groupId, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::GroupInfo>> {
    if (groupId <= 0) {
        co_return std::nullopt;
    }
    if (!forceRefresh) {
        if (auto cached = NtStore::instance().getGroup(groupId)) {
            co_return cached;
        }
    }

    const auto grpCode          = std::to_string(groupId);
    auto       queryBatchCached = [&]() -> Async::Future<std::optional<Nt::GroupInfo>> {
        return callKernel<std::optional<Nt::GroupInfo>>(
                "GroupService",
                "batchQueryCachedGroupDetailInfo",
                [grpCode](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array codes = {grpCode};
                    const auto       req   = v8::Object::New(iso);
                    setProp(ctx, req, "groupCodes", makeV8StringArray(iso, ctx, codes));
                    args.emplace_back(req);
                },
                [](v8::Isolate*                 iso,
                   const v8::Local<v8::Context> c,
                   const v8::Local<v8::Value>   bv) -> std::optional<Nt::GroupInfo> {
                    if (bv->IsObject()) {
                        if (const auto items = getProp(c, bv.As<v8::Object>(), "items");
                            items->IsArray() && items.As<v8::Array>()->Length() > 0) {
                            v8::Local<v8::Value> first;
                            if (items.As<v8::Array>()->Get(c, 0).ToLocal(&first) && first->IsObject()) {
                                bool hasRole = false;
                                if (auto parsed = parseGroupObject(iso, c, first.As<v8::Object>(), &hasRole);
                                    parsed.groupId > 0) {
                                    NtStore::instance().upsertGroup(parsed, hasRole);
                                    return NtStore::instance().getGroup(parsed.groupId).value_or(std::move(parsed));
                                }
                            }
                        }
                    }
                    return std::nullopt;
                });
    };

    if (!forceRefresh) {
        if (auto batchRes = co_await queryBatchCached(); batchRes && *batchRes) {
            co_return std::move(*batchRes);
        }
    }

    auto liveRes = co_await NtSessionBridge::instance().runAsync<std::optional<Nt::GroupInfo>>(
            [groupId, grpCode](v8::Isolate*                                        iso,
                               const v8::Local<v8::Context>                        ctx,
                               const Async::Promise<std::optional<Nt::GroupInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitGroupDetailChange(iso, ctx, groupId, 3000);
                v8::Local<v8::Value> args[2] = {v8Str(iso, grpCode),
                                                v8::Integer::New(iso, 2 /* GroupInfoSource.kDataCard */)};
                const auto           res     = callMethod(ctx, grpSvc, "getGroupDetailInfo", args);
                if (!res) {
                    NtEventRouter::instance().cancelGroupDetailChange(groupId, res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, groupId, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                        const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getGroupDetailInfo"); !ok) {
                                NtEventRouter::instance().cancelGroupDetailChange(groupId, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<Nt::GroupInfo> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::optional{std::move(*evRes)});
                                } else {
                                    p.resolve(std::nullopt);
                                }
                            });
                        },
                        [groupId, p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelGroupDetailChange(groupId, err);
                            p.reject(err);
                        });
            });
    if (!liveRes) {
        co_return unexpected(liveRes.error());
    }
    if (*liveRes) {
        co_return std::move(*liveRes);
    }
    auto afterBatch = co_await queryBatchCached();
    if (!afterBatch) {
        co_return unexpected(afterBatch.error());
    }
    co_return std::move(*afterBatch);
}

auto NtEngineServiceBackend::getGroupMemberList(const std::int64_t groupId, const bool forceRefresh)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    return callKernel<std::vector<Nt::GroupMemberInfo>>(
            "GroupService",
            "getAllMemberList",
            [groupId, forceRefresh](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Boolean::New(iso, forceRefresh));
            },
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return extractMembersFromResult(iso, c, groupId, v);
            });
}

auto NtEngineServiceBackend::getGroupMemberInfo(const std::int64_t groupId,
                                                const std::int64_t userUin,
                                                const bool         forceRefresh)
        -> Async::Future<std::optional<Nt::GroupMemberInfo>> {
    if (groupId <= 0 || userUin <= 0) {
        co_return std::nullopt;
    }
    if (auto uid = co_await resolveUid(userUin); uid && !uid->empty()) {
        struct SingleLookup {
            std::optional<Nt::GroupMemberInfo> member;
            bool                               sawDeleted{false};
        };
        auto singleRes = co_await callKernel<SingleLookup>(
                "GroupService",
                "getMemberInfoForMqq",
                [groupId, targetUid = *uid, forceRefresh](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array uids = {targetUid};
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(makeV8StringArray(iso, ctx, uids));
                    args.emplace_back(v8::Boolean::New(iso, forceRefresh));
                },
                [groupId, userUin](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    SingleLookup res{};
                    if (auto list = extractMembersFromResult(iso, c, groupId, v, &res.sawDeleted); !list.empty()) {
                        if (list[0].uin == 0) {
                            list[0].uin       = userUin;
                            list[0].avatarUrl = formatUserAvatarUrl(userUin);
                        }
                        res.member = std::move(list[0]);
                    }
                    return res;
                });
        if (singleRes) {
            if (singleRes->member) {
                co_return std::move(singleRes->member);
            }
            if (singleRes->sawDeleted) {
                co_return std::nullopt;
            }
        }
    }

    auto list = co_await getGroupMemberList(groupId, forceRefresh);
    if (!list) {
        co_return unexpected(list.error());
    }
    for (auto& m: *list) {
        if (m.uin == userUin) {
            co_return std::move(m);
        }
    }
    co_return std::nullopt;
}

auto NtEngineServiceBackend::searchGroupMembers(const std::int64_t groupId, const std::string keyword)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    if (groupId <= 0) {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto all = co_await getGroupMemberList(groupId, false);
    if (!all) {
        co_return unexpected(all.error());
    }
    if (keyword.empty()) {
        co_return std::move(*all);
    }

    const auto toLowerAscii = [](const std::string_view sv) -> std::string {
        std::string out;
        out.reserve(sv.size());
        for (const unsigned char ch: sv) {
            out.push_back(static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch));
        }
        return out;
    };
    const auto needle     = toLowerAscii(keyword);
    const auto matchField = [&](const std::string_view field) -> bool {
        return !field.empty() && toLowerAscii(field).find(needle) != std::string::npos;
    };

    std::vector<Nt::GroupMemberInfo> filtered;
    for (auto& m: *all) {
        const auto uinStr = m.uin > 0 ? std::to_string(m.uin) : std::string{};
        if (matchField(m.nickname) || matchField(m.card) || matchField(m.specialTitle) || matchField(uinStr) ||
            matchField(m.uid)) {
            filtered.push_back(std::move(m));
        }
    }
    co_return filtered;
}

auto NtEngineServiceBackend::getGroupShutUpMemberList(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    if (groupId <= 0) {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto all = co_await getGroupMemberList(groupId, true);
    if (!all) {
        co_return unexpected(all.error());
    }
    const auto                       now = nowUnixSeconds();
    std::vector<Nt::GroupMemberInfo> muted;
    for (auto& m: *all) {
        if (m.shutUpTimestamp > now) {
            muted.push_back(std::move(m));
        }
    }
    co_return muted;
}

auto NtEngineServiceBackend::getGroupRemainAtAllCount(const std::int64_t groupId)
        -> Async::Future<Nt::GroupAtAllRemainInfo> {
    return callKernel<Nt::GroupAtAllRemainInfo>(
            "GroupService",
            "getGroupRemainAtTimes",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                Nt::GroupAtAllRemainInfo info{};
                if (!val->IsObject()) {
                    return info;
                }
                const auto atVal = getProp(ctx, val.As<v8::Object>(), "atInfo");
                if (atVal.IsEmpty() || !atVal->IsObject()) {
                    return info;
                }
                const auto atObj              = atVal.As<v8::Object>();
                info.canAtAll                 = toBool(iso, getProp(ctx, atObj, "canAtAll"), false);
                info.remainAtAllCountForUin   = toInt32(ctx, getProp(ctx, atObj, "RemainAtAllCountForUin"), 0);
                info.remainAtAllCountForGroup = toInt32(ctx, getProp(ctx, atObj, "RemainAtAllCountForGroup"), 0);
                return info;
            });
}

auto NtEngineServiceBackend::kickGroupMember(const std::int64_t groupId,
                                             const std::int64_t userUin,
                                             const bool         rejectAddAgain,
                                             std::string        reason) -> Async::Future<void> {
    auto uid = co_await requireGroupMemberUid(*this, groupId, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    auto r = co_await callKernel<int>(
            "GroupService",
            "kickMember",
            [groupId, targetUid = *uid, rejectAddAgain, reason = std::move(reason)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array uids = {targetUid};
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(makeV8StringArray(iso, ctx, uids));
                args.emplace_back(v8::Boolean::New(iso, rejectAddAgain));
                args.emplace_back(v8Str(iso, reason));
            },
            [targetUid = *uid](
                    v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) -> Expected<int> {
                if (v->IsObject()) {
                    if (const auto rlVal = getProp(c, v.As<v8::Object>(), "resultList"); rlVal->IsArray()) {
                        const auto arr = rlVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> item;
                            if (!arr->Get(c, i).ToLocal(&item) || !item->IsObject()) {
                                continue;
                            }
                            const auto io      = item.As<v8::Object>();
                            const auto itemUid = toUtf8(iso, getProp(c, io, "uid"));
                            if (const auto itemRes = toInt32(c, getProp(c, io, "result"), 0);
                                (itemUid.empty() || itemUid == targetUid) && itemRes != 0) {
                                return unexpected(makeError(
                                        ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("kickMember failed for {}: result={}", targetUid, itemRes)));
                            }
                        }
                    }
                }
                return 0;
            });
    if (!r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::muteGroupMember(const std::int64_t groupId,
                                             const std::int64_t userUin,
                                             const std::int32_t durationSeconds) -> Async::Future<void> {
    auto uid = co_await requireGroupMemberUid(*this, groupId, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "setMemberShutUp",
                [groupId, targetUid = *uid, durationSeconds](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto memItem = v8::Object::New(iso);
                    setPropStr(ctx, memItem, "uid", targetUid);
                    setPropInt(ctx, memItem, "timeStamp", durationSeconds > 0 ? durationSeconds : 0);
                    const auto memList = v8::Array::New(iso, 1);
                    (void) memList->Set(ctx, 0, memItem);
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(memList);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::muteGroupAll(const std::int64_t groupId, const bool enable) -> Async::Future<void> {
    return callKernelVoid(
            "GroupService",
            "setGroupShutUp",
            [groupId, enable](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Boolean::New(iso, enable));
            });
}

auto NtEngineServiceBackend::setGroupAdmin(const std::int64_t groupId, const std::int64_t userUin, const bool enable)
        -> Async::Future<void> {
    auto uid = co_await requireGroupMemberUid(*this, groupId, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("GroupService",
                                         "modifyMemberRole",
                                         [groupId, targetUid = *uid, enable](v8::Isolate* iso,
                                                                             v8::Local<v8::Context>,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, std::to_string(groupId)));
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Integer::New(iso, enable ? 3 : 2));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::transferGroup(const std::int64_t groupId, const std::int64_t targetUin)
        -> Async::Future<void> {
    auto newOwnerUid = co_await requireGroupMemberUid(*this, groupId, targetUin);
    if (!newOwnerUid) {
        throw std::runtime_error(newOwnerUid.error().message);
    }
    std::string oldOwnerUid = NtStore::instance().getSelfAccount().uid;
    if (oldOwnerUid.empty()) {
        if (auto selfRes = co_await getSelfInfo(); selfRes && !selfRes->uid.empty()) {
            oldOwnerUid = std::move(selfRes->uid);
        }
    }
    if (oldOwnerUid.empty()) {
        if (auto grp = co_await getGroupInfo(groupId, false); grp && *grp && !(*grp)->ownerUid.empty()) {
            oldOwnerUid = std::move((*grp)->ownerUid);
        }
    }
    if (oldOwnerUid.empty()) {
        throw std::runtime_error("current owner uid unavailable");
    }
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "transferGroup",
                [groupId, oldUid = std::move(oldOwnerUid), newUid = *newOwnerUid](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8Str(iso, oldUid));
                    args.emplace_back(v8Str(iso, newUid));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setGroupCard(const std::int64_t groupId, const std::int64_t userUin, std::string card)
        -> Async::Future<void> {
    auto uid = co_await requireGroupMemberUid(*this, groupId, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "modifyMemberCardName",
                [groupId, targetUid = *uid, card = std::move(card)](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8Str(iso, targetUid));
                    args.emplace_back(v8Str(iso, card));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setGroupSpecialTitle(const std::int64_t groupId,
                                                  const std::int64_t userUin,
                                                  std::string        specialTitle,
                                                  const std::int64_t durationSeconds) -> Async::Future<void> {
    auto uid = co_await requireGroupMemberUid(*this, groupId, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await PacketFallback::setGroupSpecialTitle0x8fc_2(
                groupId, *uid, std::move(specialTitle), durationSeconds);
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setGroupIdentityTitleInfo(const std::int64_t groupId,
                                                       const std::int64_t userUin,
                                                       const std::int32_t titleId,
                                                       const std::string  titleText) -> Async::Future<void> {
    (void) titleText;
    if (groupId <= 0) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    if (const auto self = NtStore::instance().getSelfAccount(); userUin > 0 && self.uin > 0 && userUin != self.uin) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin,
                          CommonErrorCode::InvalidArgument,
                          "setIdentityTitleInfo only applies to self; use setGroupSpecialTitle for other members"));
    }
    return callKernelVoid("GroupService",
                          "setIdentityTitleInfo",
                          [groupId, titleId](v8::Isolate*                       iso,
                                             const v8::Local<v8::Context>       ctx,
                                             std::vector<v8::Local<v8::Value>>& args) {
                              const auto req = v8::Object::New(iso);
                              setPropStr(ctx, req, "groupId", std::to_string(groupId));
                              setPropInt(ctx, req, "titleId", titleId);
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::setGroupName(const std::int64_t groupId, std::string groupName) -> Async::Future<void> {
    const bool isConf = NtStore::instance().isGroupConf(groupId);
    return callKernelVoid("GroupService",
                          "modifyGroupName",
                          [groupId, name = std::move(groupName), isConf](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8Str(iso, name));
                              args.emplace_back(v8::Boolean::New(iso, isConf));
                          });
}

auto NtEngineServiceBackend::setGroupRemark(const std::int64_t groupId, std::string remark) -> Async::Future<void> {
    return callKernelVoid("GroupService",
                          "modifyGroupRemark",
                          [groupId, remark = std::move(remark)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8Str(iso, remark));
                          });
}

auto NtEngineServiceBackend::setGroupMsgMask(const std::int64_t groupId, const std::int32_t maskType)
        -> Async::Future<void> {
    return callKernelVoid(
            "GroupService",
            "setGroupMsgMask",
            [groupId, maskType](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Integer::New(iso, maskType));
            });
}

auto NtEngineServiceBackend::setGroupTop(const std::int64_t groupId, const bool isTop) -> Async::Future<void> {
    return callKernelVoid(
            "GroupService",
            "setTop",
            [groupId, isTop](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Boolean::New(iso, isTop));
            });
}

auto NtEngineServiceBackend::setGroupAvatar(const std::int64_t groupId, std::string imageFile) -> Async::Future<void> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        throw std::runtime_error(resolved.error().message);
    }
    const auto localPath = pathToUtf8(resolved->localPath);
    if (auto res = co_await callKernelVoid("GroupService",
                                           "setHeader",
                                           [groupId, localPath](v8::Isolate* iso,
                                                                v8::Local<v8::Context>,
                                                                std::vector<v8::Local<v8::Value>>& args) {
                                               args.emplace_back(v8Str(iso, std::to_string(groupId)));
                                               args.emplace_back(v8Str(iso, localPath));
                                           });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::quitGroup(const std::int64_t groupId) -> Async::Future<void> {
    return callKernelVoid("GroupService",
                          "quitGroup",
                          [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                          });
}

auto NtEngineServiceBackend::dismissGroup(const std::int64_t groupId) -> Async::Future<void> {
    return callKernelVoid("GroupService",
                          "destroyGroup",
                          [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                          });
}

} // namespace CloverNT::Core::NtEngine
