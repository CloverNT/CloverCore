#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Services/GroupService.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] bool
    IsDeletedMemberObj(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> o) {
        return ToBool(isolate, GetProperty(ctx, o, "isDelete"), false);
    }

    [[nodiscard]] auto ParseGroupMemberObj(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const std::int64_t           groupId,
                                           const v8::Local<v8::Object>  o) -> GroupMemberInfo {
        GroupMemberInfo m{};
        m.groupId                = groupId;
        m.uid                    = ToUtf8(isolate, GetProperty(ctx, o, "uid"));
        m.uin                    = ToInt64(ctx, GetProperty(ctx, o, "uin"));
        m.nickname               = ToUtf8(isolate, GetProperty(ctx, o, "nick"));
        m.card                   = ToUtf8(isolate, GetProperty(ctx, o, "cardName"));
        const int roleNum        = ToInt32(ctx, GetProperty(ctx, o, "role"));
        m.role                   = roleNum == 4 ? "owner" : roleNum == 3 ? "admin" : "member";
        m.specialTitle           = ToUtf8(isolate, GetProperty(ctx, o, "memberSpecialTitle"));
        m.specialTitleExpireTime = ToInt64(ctx, GetProperty(ctx, o, "specialTitleExpireTime"));
        m.joinTime               = ToInt64(ctx, GetProperty(ctx, o, "joinTime"));
        m.lastSpeakTime          = ToInt64(ctx, GetProperty(ctx, o, "lastSpeakTime"));
        m.shutUpTimestamp        = ToInt64(ctx, GetProperty(ctx, o, "shutUpTime"));
        m.level =
                ToInt32(ctx, GetProperty(ctx, o, "memberRealLevel"), ToInt32(ctx, GetProperty(ctx, o, "memberLevel")));
        m.unfriendly = (ToInt32(ctx, GetProperty(ctx, o, "creditLevel"), 0) == 1);
        if (m.uin == 0 && !m.uid.empty()) {
            m.uin = ResolveUinFromKernelSync(isolate, ctx, m.uid);
        } else if (m.uin > 0 && !m.uid.empty()) {
            NtStore::instance().recordUidUin(m.uid, m.uin);
        }
        if (m.uin > 0) {
            m.avatarUrl = FormatUserAvatarUrl(m.uin);
        }
        if (!m.uid.empty()) {
            (void) NtStore::instance().upsertGroupMemberSnapshot(groupId, m);
        }
        return m;
    }

    void EnrichMembersFromCachedProfilesSync(v8::Isolate*                  isolate,
                                             const v8::Local<v8::Context>  ctx,
                                             const std::int64_t            groupId,
                                             std::vector<GroupMemberInfo>& out) {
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
                        V8Str(isolate, "CloverCore"),
                        MakeV8StringArray(isolate, ctx, allUids),
                };
                if (auto pm = CallMethod(ctx, profSvc, "getCoreAndBaseInfo", pArgs); pm && !pm->IsEmpty()) {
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
                if (const auto pv = LookupV8MapOrObject(isolate, ctx, profileMap, m.uid);
                    !pv.IsEmpty() && pv->IsObject()) {
                    const auto pObj = pv.As<v8::Object>();
                    if (const auto baseVal = GetProperty(ctx, pObj, "baseInfo");
                        !baseVal.IsEmpty() && baseVal->IsObject()) {
                        const auto base = baseVal.As<v8::Object>();
                        if (m.sex == 0) {
                            m.sex = ToInt32(ctx, GetProperty(ctx, base, "sex"), 0);
                        }
                        if (m.age == 0) {
                            m.age = ToInt32(ctx, GetProperty(ctx, base, "age"), 0);
                        }
                    }
                }
            }
            m.cardChangeable =
                    selfIsOwner || (selfIsAdmin && m.role == "member") || (self.uin > 0 && m.uin == self.uin);
        }
    }

    [[nodiscard]] auto ExtractMembersFromResult(v8::Isolate*                 isolate,
                                                const v8::Local<v8::Context> ctx,
                                                const std::int64_t           groupId,
                                                const v8::Local<v8::Value>   v,
                                                bool* outSawDeleted = nullptr) -> std::vector<GroupMemberInfo> {
        std::vector<GroupMemberInfo> out;
        if (!v->IsObject()) {
            return out;
        }
        v8::Local<v8::Value> infos;
        if (const auto resObj = GetProperty(ctx, v.As<v8::Object>(), "result");
            !resObj.IsEmpty() && resObj->IsObject()) {
            infos = GetProperty(ctx, resObj.As<v8::Object>(), "infos");
        }
        if (infos.IsEmpty() || infos->IsUndefined() || infos->IsNull()) {
            infos = GetProperty(ctx, v.As<v8::Object>(), "infos");
        }
        if (infos.IsEmpty() || infos->IsUndefined() || infos->IsNull()) {
            return out;
        }
        ForEachV8MapOrObject(isolate, ctx, infos, [&](const std::string&, const v8::Local<v8::Value> val) {
            if (!val->IsObject()) {
                return;
            }
            const auto valObj = val.As<v8::Object>();
            if (IsDeletedMemberObj(isolate, ctx, valObj)) {
                if (outSawDeleted != nullptr) {
                    *outSawDeleted = true;
                }
                return;
            }
            out.push_back(ParseGroupMemberObj(isolate, ctx, groupId, valObj));
        });
        EnrichMembersFromCachedProfilesSync(isolate, ctx, groupId, out);
        return out;
    }

    [[nodiscard]] auto RequireGroupMemberUid(const std::int64_t groupId, const std::int64_t userUin)
            -> Async::Future<std::string> {
        if (groupId <= 0 || userUin <= 0) {
            co_return Unexpected(
                    MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId or userUin"));
        }
        if (auto uid = co_await Client().user().resolveUid(userUin); uid && !uid->empty()) {
            co_return std::move(*uid);
        }
        if (auto mem = co_await Client().group().getMemberInfo(groupId, userUin, true);
            mem && *mem && !(*mem)->uid.empty()) {
            co_return std::move((*mem)->uid);
        }
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("Member {} UID not found in group {}", userUin, groupId)));
    }

} // namespace

auto GroupService::getList(const bool forceRefresh) const -> Async::Future<std::vector<GroupInfo>> {
    if (!forceRefresh) {
        if (const auto cached = NtStore::instance().listGroups(); !cached.empty()) {
            return Async::Future<std::vector<GroupInfo>>::resolved(cached);
        }
    }
    return NtSessionBridge::instance().runAsync<std::vector<GroupInfo>>(
            [forceRefresh](v8::Isolate*                                  iso,
                           const v8::Local<v8::Context>                  ctx,
                           const Async::Promise<std::vector<GroupInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto [waitFut, cancelWait]   = NtEventRouter::instance().awaitGroupListUpdate(iso, ctx, 5000);
                v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, forceRefresh)};
                const auto           res     = CallMethod(ctx, grpSvc, "getGroupList", args);
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, cancelWait, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                           const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "getGroupList"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<GroupInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.resolve(NtStore::instance().listGroups());
                                }
                            });
                        },
                        [cancelWait, p](const std::string& errStr) mutable {
                            const auto err =
                                    MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            cancelWait(err);
                            p.reject(err);
                        });
            });
}

auto GroupService::getInfo(const std::int64_t groupId, const bool forceRefresh) const
        -> Async::Future<std::optional<GroupInfo>> {
    if (groupId <= 0) {
        co_return std::nullopt;
    }
    if (!forceRefresh) {
        if (auto cached = NtStore::instance().getGroup(groupId)) {
            co_return cached;
        }
    }

    const auto grpCode          = std::to_string(groupId);
    auto       queryBatchCached = [&]() -> Async::Future<std::optional<GroupInfo>> {
        return CallKernel<std::optional<GroupInfo>>(
                "GroupService",
                "batchQueryCachedGroupDetailInfo",
                [grpCode](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array codes = {grpCode};
                    const auto       req   = v8::Object::New(iso);
                    SetProperty(ctx, req, "groupCodes", MakeV8StringArray(iso, ctx, codes));
                    args.emplace_back(req);
                },
                [](v8::Isolate*                 iso,
                   const v8::Local<v8::Context> c,
                   const v8::Local<v8::Value>   bv) -> std::optional<GroupInfo> {
                    if (bv->IsObject()) {
                        if (const auto items = GetProperty(c, bv.As<v8::Object>(), "items");
                            items->IsArray() && items.As<v8::Array>()->Length() > 0) {
                            v8::Local<v8::Value> first;
                            if (items.As<v8::Array>()->Get(c, 0).ToLocal(&first) && first->IsObject()) {
                                bool hasRole = false;
                                if (auto parsed = ParseGroupObject(iso, c, first.As<v8::Object>(), &hasRole);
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

    auto liveRes = co_await NtSessionBridge::instance().runAsync<std::optional<GroupInfo>>(
            [groupId, grpCode](v8::Isolate*                                    iso,
                               const v8::Local<v8::Context>                    ctx,
                               const Async::Promise<std::optional<GroupInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto [waitFut, cancelWait] = NtEventRouter::instance().awaitGroupDetailChange(iso, ctx, groupId, 3000);
                v8::Local<v8::Value> args[2] = {V8Str(iso, grpCode),
                                                v8::Integer::New(iso, 2 /* GroupInfoSource.kDataCard */)};
                const auto           res     = CallMethod(ctx, grpSvc, "getGroupDetailInfo", args);
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, cancelWait, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                           const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "getGroupDetailInfo"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<GroupInfo> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::optional{std::move(*evRes)});
                                } else {
                                    p.resolve(std::nullopt);
                                }
                            });
                        },
                        [cancelWait, p](const std::string& errStr) mutable {
                            const auto err =
                                    MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            cancelWait(err);
                            p.reject(err);
                        });
            });
    if (!liveRes) {
        co_return Unexpected(liveRes.error());
    }
    if (*liveRes) {
        co_return std::move(*liveRes);
    }
    auto afterBatch = co_await queryBatchCached();
    if (!afterBatch) {
        co_return Unexpected(afterBatch.error());
    }
    co_return std::move(*afterBatch);
}

auto GroupService::getMemberList(const std::int64_t groupId, const bool forceRefresh) const
        -> Async::Future<std::vector<GroupMemberInfo>> {
    return CallKernel<std::vector<GroupMemberInfo>>(
            "GroupService",
            "getAllMemberList",
            [groupId, forceRefresh](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Boolean::New(iso, forceRefresh));
            },
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return ExtractMembersFromResult(iso, c, groupId, v);
            });
}

auto GroupService::getMemberInfo(const std::int64_t groupId, const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<GroupMemberInfo>> {
    if (groupId <= 0 || userUin <= 0) {
        co_return std::nullopt;
    }
    std::string resolvedUid;
    if (auto uid = co_await Client().user().resolveUid(userUin); uid && !uid->empty()) {
        resolvedUid = std::move(*uid);
        struct SingleLookup {
            std::optional<GroupMemberInfo> member;
            bool                           sawDeleted{false};
        };
        auto singleRes = co_await CallKernel<SingleLookup>(
                "GroupService",
                "getMemberInfoForMqq",
                [groupId, targetUid = resolvedUid, forceRefresh](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array uids = {targetUid};
                    args.emplace_back(V8Str(iso, std::to_string(groupId)));
                    args.emplace_back(MakeV8StringArray(iso, ctx, uids));
                    args.emplace_back(v8::Boolean::New(iso, forceRefresh));
                },
                [groupId, userUin](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    SingleLookup res{};
                    if (auto list = ExtractMembersFromResult(iso, c, groupId, v, &res.sawDeleted); !list.empty()) {
                        if (list[0].uin == 0) {
                            list[0].uin       = userUin;
                            list[0].avatarUrl = FormatUserAvatarUrl(userUin);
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

    auto list = co_await getMemberList(groupId, forceRefresh);
    if (!list) {
        co_return Unexpected(list.error());
    }
    for (auto& m: *list) {
        if (m.uin == userUin || (!resolvedUid.empty() && m.uid == resolvedUid)) {
            co_return std::move(m);
        }
    }
    co_return std::nullopt;
}

auto GroupService::searchMembers(const std::int64_t groupId, std::string keyword) const
        -> Async::Future<std::vector<GroupMemberInfo>> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto all = co_await getMemberList(groupId, false);
    if (!all) {
        co_return Unexpected(all.error());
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
        return !field.empty() && toLowerAscii(field).contains(needle);
    };

    std::vector<GroupMemberInfo> filtered;
    for (auto& m: *all) {
        const auto uinStr = m.uin > 0 ? std::to_string(m.uin) : std::string{};
        if (matchField(m.nickname) || matchField(m.card) || matchField(m.specialTitle) || matchField(uinStr) ||
            matchField(m.uid)) {
            filtered.push_back(std::move(m));
        }
    }
    co_return filtered;
}

auto GroupService::getShutUpMemberList(const std::int64_t groupId) const
        -> Async::Future<std::vector<GroupMemberInfo>> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto all = co_await getMemberList(groupId, true);
    if (!all) {
        co_return Unexpected(all.error());
    }
    const auto                   now = NowUnixSeconds();
    std::vector<GroupMemberInfo> muted;
    for (auto& m: *all) {
        if (m.shutUpTimestamp > now) {
            muted.push_back(std::move(m));
        }
    }
    co_return muted;
}

auto GroupService::getRemainAtAllCount(const std::int64_t groupId) const -> Async::Future<GroupAtAllRemainInfo> {
    return CallKernel<GroupAtAllRemainInfo>(
            "GroupService",
            "getGroupRemainAtTimes",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                GroupAtAllRemainInfo info{};
                if (!val->IsObject()) {
                    return info;
                }
                const auto atVal = GetProperty(ctx, val.As<v8::Object>(), "atInfo");
                if (atVal.IsEmpty() || !atVal->IsObject()) {
                    return info;
                }
                const auto atObj              = atVal.As<v8::Object>();
                info.canAtAll                 = ToBool(iso, GetProperty(ctx, atObj, "canAtAll"), false);
                info.remainAtAllCountForUin   = ToInt32(ctx, GetProperty(ctx, atObj, "RemainAtAllCountForUin"), 0);
                info.remainAtAllCountForGroup = ToInt32(ctx, GetProperty(ctx, atObj, "RemainAtAllCountForGroup"), 0);
                return info;
            });
}

auto GroupService::kickMember(const std::int64_t groupId,
                              const std::int64_t userUin,
                              const bool         rejectAddAgain,
                              std::string        reason) const -> Async::Future<> {
    auto uid = co_await RequireGroupMemberUid(groupId, userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    auto r = co_await CallKernel<int>(
            "GroupService",
            "kickMember",
            [groupId, targetUid = *uid, rejectAddAgain, reason = std::move(reason)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array uids = {targetUid};
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(MakeV8StringArray(iso, ctx, uids));
                args.emplace_back(v8::Boolean::New(iso, rejectAddAgain));
                args.emplace_back(V8Str(iso, reason));
            },
            [targetUid = *uid](
                    v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) -> Expected<int> {
                if (v->IsObject()) {
                    if (const auto rlVal = GetProperty(c, v.As<v8::Object>(), "resultList"); rlVal->IsArray()) {
                        const auto arr = rlVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> item;
                            if (!arr->Get(c, i).ToLocal(&item) || !item->IsObject()) {
                                continue;
                            }
                            const auto io      = item.As<v8::Object>();
                            const auto itemUid = ToUtf8(iso, GetProperty(c, io, "uid"));
                            if (const auto itemRes = ToInt32(c, GetProperty(c, io, "result"), 0);
                                (itemUid.empty() || itemUid == targetUid) && itemRes != 0) {
                                return Unexpected(MakeError(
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
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto GroupService::muteMember(const std::int64_t groupId,
                              const std::int64_t userUin,
                              const std::int32_t durationSeconds) const -> Async::Future<> {
    auto uid = co_await RequireGroupMemberUid(groupId, userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid(
                "GroupService",
                "setMemberShutUp",
                [groupId, targetUid = *uid, durationSeconds](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto memItem = v8::Object::New(iso);
                    SetPropertyStr(ctx, memItem, "uid", targetUid);
                    SetPropertyInt(ctx, memItem, "timeStamp", durationSeconds > 0 ? durationSeconds : 0);
                    const auto memList = v8::Array::New(iso, 1);
                    (void) memList->Set(ctx, 0, memItem);
                    args.emplace_back(V8Str(iso, std::to_string(groupId)));
                    args.emplace_back(memList);
                });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto GroupService::muteAll(const std::int64_t groupId, const bool enable) const -> Async::Future<> {
    return CallKernelVoid(
            "GroupService",
            "setGroupShutUp",
            [groupId, enable](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Boolean::New(iso, enable));
            });
}

auto GroupService::setAdmin(const std::int64_t groupId, const std::int64_t userUin, const bool enable) const
        -> Async::Future<> {
    auto uid = co_await RequireGroupMemberUid(groupId, userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid("GroupService",
                                         "modifyMemberRole",
                                         [groupId, targetUid = *uid, enable](v8::Isolate* iso,
                                                                             v8::Local<v8::Context>,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(V8Str(iso, std::to_string(groupId)));
                                             args.emplace_back(V8Str(iso, targetUid));
                                             args.emplace_back(v8::Integer::New(iso, enable ? 3 : 2));
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto GroupService::transferGroup(const std::int64_t groupId, const std::int64_t targetUin) const -> Async::Future<> {
    auto newOwnerUid = co_await RequireGroupMemberUid(groupId, targetUin);
    if (!newOwnerUid) {
        co_return Unexpected(newOwnerUid.error());
    }
    std::string oldOwnerUid = NtStore::instance().getSelfAccount().uid;
    if (oldOwnerUid.empty()) {
        if (auto selfRes = co_await Client().auth().getSelfInfo(); selfRes && !selfRes->uid.empty()) {
            oldOwnerUid = std::move(selfRes->uid);
        }
    }
    if (oldOwnerUid.empty()) {
        if (auto grp = co_await getInfo(groupId, false); grp && *grp && !(*grp)->ownerUid.empty()) {
            oldOwnerUid = std::move((*grp)->ownerUid);
        }
    }
    if (oldOwnerUid.empty()) {
        co_return Unexpected(ErrorCategory::Nt, CommonErrorCode::InvalidState, "current owner uid unavailable");
    }
    if (auto r = co_await CallKernelVoid(
                "GroupService",
                "transferGroup",
                [groupId, oldUid = std::move(oldOwnerUid), newUid = *newOwnerUid](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, std::to_string(groupId)));
                    args.emplace_back(V8Str(iso, oldUid));
                    args.emplace_back(V8Str(iso, newUid));
                });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto GroupService::setCard(const std::int64_t groupId, const std::int64_t userUin, std::string card) const
        -> Async::Future<> {
    auto uid = co_await RequireGroupMemberUid(groupId, userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid(
                "GroupService",
                "modifyMemberCardName",
                [groupId, targetUid = *uid, card = std::move(card)](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, std::to_string(groupId)));
                    args.emplace_back(V8Str(iso, targetUid));
                    args.emplace_back(V8Str(iso, card));
                });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto GroupService::setSpecialTitle(const std::int64_t groupId,
                                   const std::int64_t userUin,
                                   std::string        specialTitle,
                                   const std::int64_t durationSeconds) const -> Async::Future<> {
    auto uid = co_await RequireGroupMemberUid(groupId, userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    co_return co_await Protocol::SetGroupSpecialTitle0x8fc_2(groupId, *uid, std::move(specialTitle), durationSeconds);
}

auto GroupService::setIdentityTitleInfo(const std::int64_t groupId,
                                        const std::int64_t userUin,
                                        const std::int32_t titleId) const -> Async::Future<> {
    if (groupId <= 0) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    if (const auto self = NtStore::instance().getSelfAccount(); userUin > 0 && self.uin > 0 && userUin != self.uin) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Plugin,
                          CommonErrorCode::InvalidArgument,
                          "setIdentityTitleInfo only applies to self; use setGroupSpecialTitle for other members"));
    }
    return CallKernelVoid("GroupService",
                          "setIdentityTitleInfo",
                          [groupId, titleId](v8::Isolate*                       iso,
                                             const v8::Local<v8::Context>       ctx,
                                             std::vector<v8::Local<v8::Value>>& args) {
                              const auto req = v8::Object::New(iso);
                              SetPropertyStr(ctx, req, "groupId", std::to_string(groupId));
                              SetPropertyInt(ctx, req, "titleId", titleId);
                              args.emplace_back(req);
                          });
}

auto GroupService::setName(const std::int64_t groupId, std::string groupName) const -> Async::Future<> {
    const bool isConf = NtStore::instance().isGroupConf(groupId);
    return CallKernelVoid("GroupService",
                          "modifyGroupName",
                          [groupId, name = std::move(groupName), isConf](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                              args.emplace_back(V8Str(iso, name));
                              args.emplace_back(v8::Boolean::New(iso, isConf));
                          });
}

auto GroupService::setRemark(const std::int64_t groupId, std::string remark) const -> Async::Future<> {
    return CallKernelVoid("GroupService",
                          "modifyGroupRemark",
                          [groupId, remark = std::move(remark)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                              args.emplace_back(V8Str(iso, remark));
                          });
}

auto GroupService::setMsgMask(const std::int64_t groupId, const std::int32_t maskType) const -> Async::Future<> {
    return CallKernelVoid(
            "GroupService",
            "setGroupMsgMask",
            [groupId, maskType](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Integer::New(iso, maskType));
            });
}

auto GroupService::setTop(const std::int64_t groupId, const bool isTop) const -> Async::Future<> {
    return CallKernelVoid(
            "GroupService",
            "setTop",
            [groupId, isTop](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Boolean::New(iso, isTop));
            });
}

auto GroupService::setAvatar(const std::int64_t groupId, std::string imageFile) const -> Async::Future<> {
    auto resolved = co_await ResolveMediaResourceAsync(std::move(imageFile), "jpg");
    if (!resolved) {
        throw std::runtime_error(resolved.error().message);
    }
    const auto localPath = PathToUtf8(resolved->localPath);
    if (auto res = co_await CallKernelVoid("GroupService",
                                           "setHeader",
                                           [groupId, localPath](v8::Isolate* iso,
                                                                v8::Local<v8::Context>,
                                                                std::vector<v8::Local<v8::Value>>& args) {
                                               args.emplace_back(V8Str(iso, std::to_string(groupId)));
                                               args.emplace_back(V8Str(iso, localPath));
                                           });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return {};
}

auto GroupService::quit(const std::int64_t groupId) const -> Async::Future<> {
    return CallKernelVoid("GroupService",
                          "quitGroup",
                          [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                          });
}

auto GroupService::dismiss(const std::int64_t groupId) const -> Async::Future<> {
    return CallKernelVoid("GroupService",
                          "destroyGroup",
                          [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                          });
}

} // namespace CloverNT::Nt
