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
#include <format>
#include <stdexcept>
#include <utility>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto parseGroupMemberObj(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const std::int64_t           groupId,
                                           v8::Local<v8::Object>        o) -> Nt::GroupMemberInfo {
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
        m.shutUpTimestamp        = toInt64(ctx, getProp(ctx, o, "shutUpTimestamp"));
        m.level      = toInt32(ctx, getProp(ctx, o, "memberRealLevel"), toInt32(ctx, getProp(ctx, o, "memberLevel")));
        m.sex        = toInt32(ctx, getProp(ctx, o, "sex"), 0);
        m.age        = toInt32(ctx, getProp(ctx, o, "age"), 0);
        m.unfriendly = toBool(isolate, getProp(ctx, o, "isRobot"), false);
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

    [[nodiscard]] auto parseFriendObj(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> ctx,
                                      v8::Local<v8::Object>        o,
                                      const std::int32_t           catId   = 0,
                                      const std::string&           catName = {}) -> Nt::FriendInfo {
        Nt::FriendInfo f{};
        const auto core = getProp(ctx, o, "coreInfo")->IsObject() ? getProp(ctx, o, "coreInfo").As<v8::Object>() : o;
        const auto base = getProp(ctx, o, "baseInfo")->IsObject() ? getProp(ctx, o, "baseInfo").As<v8::Object>() : o;
        f.uid           = toUtf8(isolate, getProp(ctx, core, "uid"));
        if (f.uid.empty()) {
            f.uid = toUtf8(isolate, getProp(ctx, o, "uid"));
        }
        f.uin      = toInt64(ctx, getProp(ctx, core, "uin"), toInt64(ctx, getProp(ctx, o, "uin")));
        f.nickname = toUtf8(isolate, getProp(ctx, core, "nick"));
        if (f.nickname.empty()) {
            f.nickname = toUtf8(isolate, getProp(ctx, o, "nick"));
        }
        f.remark       = toUtf8(isolate, getProp(ctx, core, "remark"));
        f.categoryId   = toInt32(ctx, getProp(ctx, o, "categoryId"), catId);
        f.categoryName = catName;
        f.signature    = toUtf8(isolate, getProp(ctx, base, "longNick"));
        f.qid          = toUtf8(isolate, getProp(ctx, base, "qid"));
        f.sex          = toInt32(ctx, getProp(ctx, base, "sex"));
        f.age          = toInt32(ctx, getProp(ctx, base, "age"));
        f.level        = toInt32(ctx, getProp(ctx, base, "qqLevel"));
        if (f.uin > 0) {
            f.avatarUrl = formatUserAvatarUrl(f.uin);
            if (!f.uid.empty()) {
                NtStore::instance().recordUidUin(f.uid, f.uin);
            }
        }
        return f;
    }

    [[nodiscard]] auto extractMembersFromResult(v8::Isolate*                 isolate,
                                                const v8::Local<v8::Context> ctx,
                                                const std::int64_t           groupId,
                                                v8::Local<v8::Value>         v) -> std::vector<Nt::GroupMemberInfo> {
        std::vector<Nt::GroupMemberInfo> out;
        if (!v->IsObject()) {
            return out;
        }
        const auto resObj = getProp(ctx, v.As<v8::Object>(), "result");
        const auto infos  = getProp(ctx, resObj->IsObject() ? resObj.As<v8::Object>() : v.As<v8::Object>(), "infos");
        std::vector<std::string> allUids;
        forEachV8MapOrObject(isolate, ctx, infos, [&](const std::string&, v8::Local<v8::Value> val) {
            if (val->IsObject()) {
                auto mem = parseGroupMemberObj(isolate, ctx, groupId, val.As<v8::Object>());
                if (!mem.uid.empty()) {
                    allUids.push_back(mem.uid);
                }
                out.push_back(std::move(mem));
            }
        });
        if (!out.empty()) {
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
                if (!profileMap.IsEmpty() && !m.uid.empty()) {
                    if (const auto pv = lookupV8MapOrObject(isolate, ctx, profileMap, m.uid);
                        !pv.IsEmpty() && pv->IsObject()) {
                        const auto pObj = pv.As<v8::Object>();
                        const auto base = getProp(ctx, pObj, "baseInfo")->IsObject()
                                                  ? getProp(ctx, pObj, "baseInfo").As<v8::Object>()
                                                  : pObj;
                        if (m.sex == 0)
                            m.sex = toInt32(ctx, getProp(ctx, base, "sex"), 0);
                        if (m.age == 0)
                            m.age = toInt32(ctx, getProp(ctx, base, "age"), 0);
                        if (m.area.empty()) {
                            m.area = formatProfileArea(toUtf8(isolate, getProp(ctx, base, "country")),
                                                       toUtf8(isolate, getProp(ctx, base, "province")),
                                                       toUtf8(isolate, getProp(ctx, base, "city")));
                        }
                    }
                }
                m.cardChangeable =
                        selfIsOwner || (selfIsAdmin && m.role == "member") || (self.uin > 0 && m.uin == self.uin);
            }
        }
        return out;
    }

    [[nodiscard]] auto parseEssenceResponseV8(v8::Isolate*                 iso,
                                              const v8::Local<v8::Context> c,
                                              const std::int64_t           groupId,
                                              const v8::Local<v8::Value>   v) -> std::vector<Nt::GroupEssenceMessage> {
        std::vector<Nt::GroupEssenceMessage> out;
        if (!v->IsObject()) {
            return out;
        }
        const auto resVal  = getProp(c, v.As<v8::Object>(), "result");
        const auto root    = resVal->IsObject() ? resVal.As<v8::Object>() : v.As<v8::Object>();
        const auto grpCode = std::to_string(groupId);
        auto       list    = getProp(c, root, "list");
        if (!list->IsArray()) {
            list = getProp(c, root, "msgList");
        }
        if (list->IsArray()) {
            const auto arr = list.As<v8::Array>();
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> item;
                if (!arr->Get(c, i).ToLocal(&item) || !item->IsObject())
                    continue;
                const auto  io     = item.As<v8::Object>();
                const auto  msgSeq = toInt64(c, getProp(c, io, "msgSeq"));
                std::string summary;
                if (const auto cList = getProp(c, io, "contentList"); cList->IsArray()) {
                    const auto cArr = cList.As<v8::Array>();
                    for (std::uint32_t ci = 0; ci < cArr->Length(); ++ci) {
                        v8::Local<v8::Value> cv;
                        if (cArr->Get(c, ci).ToLocal(&cv) && cv->IsObject()) {
                            summary += toUtf8(iso, getProp(c, cv.As<v8::Object>(), "msgText"));
                        }
                    }
                }
                std::int32_t shortId = 0;
                std::string  msgId   = toUtf8(iso, getProp(c, io, "msgId"));
                if (msgSeq > 0) {
                    if (const auto stored = NtStore::instance().lookupMessageBySeq(2, grpCode, msgSeq)) {
                        shortId = stored->messageId;
                        if (msgId.empty())
                            msgId = stored->msgId;
                    }
                }
                out.push_back(Nt::GroupEssenceMessage{
                        .groupId        = groupId,
                        .messageId      = shortId,
                        .msgId          = std::move(msgId),
                        .msgSeq         = msgSeq,
                        .msgRandom      = toInt64(c, getProp(c, io, "msgRandom")),
                        .senderUin      = toInt64(c, getProp(c, io, "senderUin")),
                        .senderName     = toUtf8(iso, getProp(c, io, "senderNick")),
                        .operatorUin    = toInt64(c, getProp(c, io, "addDigestUin")),
                        .operatorName   = toUtf8(iso, getProp(c, io, "addDigestNick")),
                        .addTime        = toInt64(c, getProp(c, io, "addDigestTime")),
                        .contentSummary = std::move(summary),
                });
            }
        }
        return out;
    }

    [[nodiscard]] auto containsKeywordCaseInsensitive(const std::string_view haystack,
                                                      const std::string_view needle) noexcept -> bool {
        if (needle.empty()) {
            return true;
        }
        auto it = std::ranges::search(haystack, needle, [](char a, char b) {
                      return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
                  }).begin();
        return it != haystack.end();
    }

} // namespace

auto NtEngineServiceBackend::getGroupList(const bool forceRefresh) -> Async::Future<std::vector<Nt::GroupInfo>> {
    if (!forceRefresh) {
        if (auto cached = NtStore::instance().listGroups(); !cached.empty()) {
            return Async::Future<std::vector<Nt::GroupInfo>>::resolved(cached);
        }
    }
    return NtSessionBridge::instance().runAsync<std::vector<Nt::GroupInfo>>(
            [forceRefresh](v8::Isolate*                                      iso,
                           const v8::Local<v8::Context>                      ctx,
                           const Async::Promise<std::vector<Nt::GroupInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.resolve(NtStore::instance().listGroups());
                    return;
                }
                v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, forceRefresh)};
                auto                 res     = callMethod(ctx, grpSvc, "getGroupList", args);
                if (!res) {
                    p.resolve(NtStore::instance().listGroups());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (v->IsObject() && !v->IsArray()) {
                                if (const auto arrVal = getProp(c, v.As<v8::Object>(), "groupList");
                                    arrVal->IsArray()) {
                                    const auto arr = arrVal.As<v8::Array>();
                                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                        v8::Local<v8::Value> item;
                                        if (arr->Get(c, i).ToLocal(&item) && item->IsObject()) {
                                            NtStore::instance().upsertGroup(
                                                    parseGroupObject(iso, c, item.As<v8::Object>()));
                                        }
                                    }
                                }
                            }
                            if (auto cur = NtStore::instance().listGroups(); !cur.empty()) {
                                p.resolve(std::move(cur));
                                return;
                            }
                            const auto setTimeoutVal = getProp(c, c->Global(), "setTimeout");
                            if (!setTimeoutVal.IsEmpty() && setTimeoutVal->IsFunction()) {
                                auto*                   pPtr = new Async::Promise(p);
                                v8::Local<v8::Function> cb;
                                if (v8::Function::New(
                                            c,
                                            +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                                                const auto* const holder =
                                                        static_cast<Async::Promise<std::vector<Nt::GroupInfo>>*>(
                                                                info.Data().As<v8::External>()->Value());
                                                if (holder != nullptr) {
                                                    holder->resolve(NtStore::instance().listGroups());
                                                    delete holder;
                                                }
                                            },
                                            v8::External::New(iso, pPtr))
                                            .ToLocal(&cb)) {
                                    v8::Local<v8::Value> tArgs[2] = {cb, v8::Integer::New(iso, 250)};
                                    v8::Local<v8::Value> handle;
                                    if (setTimeoutVal.As<v8::Function>()
                                                ->Call(c, c->Global(), 2, tArgs)
                                                .ToLocal(&handle) &&
                                        handle->IsObject()) {
                                        (void) callMethod(c, handle.As<v8::Object>(), "unref");
                                        return;
                                    }
                                } else {
                                    delete pPtr;
                                }
                            }
                            p.resolve(NtStore::instance().listGroups());
                        },
                        [p](const std::string&) mutable { p.resolve(NtStore::instance().listGroups()); });
            });
}

auto NtEngineServiceBackend::getGroupInfo(const std::int64_t groupId, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::GroupInfo>> {
    if (groupId <= 0) {
        return Async::Future<std::optional<Nt::GroupInfo>>::resolved(std::nullopt);
    }
    if (!forceRefresh) {
        if (auto cached = NtStore::instance().getGroup(groupId)) {
            return Async::Future<std::optional<Nt::GroupInfo>>::resolved(cached);
        }
    }
    return NtSessionBridge::instance().runAsync<std::optional<Nt::GroupInfo>>(
            [groupId, forceRefresh](v8::Isolate*                                        iso,
                                    const v8::Local<v8::Context>                        ctx,
                                    const Async::Promise<std::optional<Nt::GroupInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.resolve(NtStore::instance().getGroup(groupId));
                    return;
                }
                const auto grpCode = std::to_string(groupId);

                auto queryCachedBatch = [iso, groupId, grpCode, p](v8::Local<v8::Context> c) mutable {
                    const auto gs = NtSessionBridge::instance().getService(iso, c, "getGroupService");
                    if (gs.IsEmpty()) {
                        p.resolve(NtStore::instance().getGroup(groupId));
                        return;
                    }
                    const std::array codes = {grpCode};
                    const auto       req   = v8::Object::New(iso);
                    setProp(c, req, "groupCodes", makeV8StringArray(iso, c, codes));
                    v8::Local<v8::Value> bArgs[1] = {req};
                    const auto           bRes     = callMethod(c, gs, "batchQueryCachedGroupDetailInfo", bArgs);
                    if (!bRes) {
                        p.resolve(NtStore::instance().getGroup(groupId));
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            c,
                            *bRes,
                            [iso, groupId, p](const v8::Local<v8::Context> c2, const v8::Local<v8::Value> bv) mutable {
                                if (bv->IsObject()) {
                                    if (const auto items = getProp(c2, bv.As<v8::Object>(), "items");
                                        items->IsArray() && items.As<v8::Array>()->Length() > 0) {
                                        v8::Local<v8::Value> first;
                                        if (items.As<v8::Array>()->Get(c2, 0).ToLocal(&first) && first->IsObject()) {
                                            if (auto parsed = parseGroupObject(iso, c2, first.As<v8::Object>());
                                                parsed.groupId > 0) {
                                                NtStore::instance().upsertGroup(parsed);
                                                p.resolve(std::move(parsed));
                                                return;
                                            }
                                        }
                                    }
                                }
                                p.resolve(NtStore::instance().getGroup(groupId));
                            },
                            [groupId, p](const std::string&) mutable {
                                p.resolve(NtStore::instance().getGroup(groupId));
                            });
                };

                if (!forceRefresh) {
                    queryCachedBatch(ctx);
                    return;
                }

                v8::Local<v8::Value> args[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, 1)};
                const auto           res     = callMethod(ctx, grpSvc, "getGroupDetailInfo", args);
                if (!res) {
                    queryCachedBatch(ctx);
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [queryCachedBatch](v8::Local<v8::Context> c, v8::Local<v8::Value>) mutable {
                            queryCachedBatch(c);
                        },
                        [queryCachedBatch, ctx](const std::string&) mutable { queryCachedBatch(ctx); });
            });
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
    if (auto uid = co_await resolveUid(userUin); uid && !uid->empty()) {
        auto singleRes = co_await callKernel<std::optional<Nt::GroupMemberInfo>>(
                "GroupService",
                "getMemberInfoForMqq",
                [groupId, targetUid = *uid, forceRefresh](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array uids = {targetUid};
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(makeV8StringArray(iso, ctx, uids));
                    args.emplace_back(v8::Boolean::New(iso, forceRefresh));
                },
                [groupId, userUin](v8::Isolate*                 iso,
                                   const v8::Local<v8::Context> c,
                                   const v8::Local<v8::Value>   v) -> std::optional<Nt::GroupMemberInfo> {
                    if (auto list = extractMembersFromResult(iso, c, groupId, v); !list.empty()) {
                        if (list[0].uin == 0) {
                            list[0].uin       = userUin;
                            list[0].avatarUrl = formatUserAvatarUrl(userUin);
                        }
                        return std::move(list[0]);
                    }
                    return std::nullopt;
                },
                false);
        if (singleRes && *singleRes) {
            co_return std::move(*singleRes);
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

auto NtEngineServiceBackend::searchGroupMembers(const std::int64_t groupId, std::string keyword)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    (void) co_await NtSessionBridge::instance().runAsync<void>(
            [groupId, keyword](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<void>& p) {
                const auto grpSvc = resolveKernelService(iso, ctx, "GroupService");
                if (grpSvc.IsEmpty()) {
                    p.resolve();
                    return;
                }
                v8::Local<v8::Value> createArgs[2] = {v8Str(iso, std::to_string(groupId)), v8Str(iso, "CloverSearch")};
                auto                 sceneRes      = callMethod(ctx, grpSvc, "createMemberListScene", createArgs);
                if (!sceneRes || !(*sceneRes)->IsString()) {
                    p.resolve();
                    return;
                }
                const auto           sceneId       = toUtf8(iso, *sceneRes);
                v8::Local<v8::Value> searchArgs[2] = {v8Str(iso, sceneId), v8Str(iso, keyword)};
                const auto           sRes          = callMethod(ctx, grpSvc, "searchMember", searchArgs);
                if (!sRes) {
                    v8::Local<v8::Value> dArgs[1] = {v8Str(iso, sceneId)};
                    (void) callMethod(ctx, grpSvc, "destroyMemberListScene", dArgs);
                    p.resolve();
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *sRes,
                        [iso, sceneId, p](v8::Local<v8::Context> c, v8::Local<v8::Value>) mutable {
                            if (const auto gs = resolveKernelService(iso, c, "GroupService"); !gs.IsEmpty()) {
                                v8::Local<v8::Value> dArgs[1] = {v8Str(iso, sceneId)};
                                (void) callMethod(c, gs, "destroyMemberListScene", dArgs);
                            }
                            p.resolve();
                        },
                        [iso, sceneId, p](const std::string&) mutable {
                            if (const auto c = iso->GetCurrentContext(); !c.IsEmpty()) {
                                if (const auto gs = resolveKernelService(iso, c, "GroupService"); !gs.IsEmpty()) {
                                    v8::Local<v8::Value> dArgs[1] = {v8Str(iso, sceneId)};
                                    (void) callMethod(c, gs, "destroyMemberListScene", dArgs);
                                }
                            }
                            p.resolve();
                        });
            });

    auto all = co_await getGroupMemberList(groupId, false);
    if (!all) {
        co_return unexpected(all.error());
    }
    if (keyword.empty()) {
        co_return std::move(*all);
    }
    std::vector<Nt::GroupMemberInfo> matched;
    for (auto& m: *all) {
        if (containsKeywordCaseInsensitive(m.card, keyword) || containsKeywordCaseInsensitive(m.nickname, keyword) ||
            containsKeywordCaseInsensitive(std::to_string(m.uin), keyword)) {
            matched.push_back(std::move(m));
        }
    }
    co_return matched;
}

auto NtEngineServiceBackend::getGroupShutUpMemberList(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    (void) co_await callKernelVoid(
            "GroupService",
            "getGroupShutUpMemberList",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
            },
            false);

    auto members = co_await getGroupMemberList(groupId, true);
    if (!members) {
        co_return unexpected(members.error());
    }
    const auto                       now = nowUnixSeconds();
    std::vector<Nt::GroupMemberInfo> muted;
    for (auto& m: *members) {
        if (m.shutUpTimestamp > now) {
            muted.push_back(std::move(m));
        }
    }
    co_return muted;
}

auto NtEngineServiceBackend::getGroupRemainAtAllCount(const std::int64_t groupId)
        -> Async::Future<Nt::GroupAtAllRemainInfo> {
    auto res = co_await callKernel<Nt::GroupAtAllRemainInfo>(
            "GroupService",
            "getGroupRemainAtTimes",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> val) {
                Nt::GroupAtAllRemainInfo info{};
                if (!val->IsObject()) {
                    return info;
                }
                const auto atVal            = getProp(ctx, val.As<v8::Object>(), "atInfo");
                const auto atObj            = atVal->IsObject() ? atVal.As<v8::Object>() : val.As<v8::Object>();
                info.canAtAll               = toBool(iso, getProp(ctx, atObj, "canAtAll"), false);
                info.remainAtAllCountForUin = toInt32(ctx,
                                                      getProp(ctx, atObj, "RemainAtAllCountForUin"),
                                                      toInt32(ctx, getProp(ctx, atObj, "remainAtAllCountForUin"), 0));
                info.remainAtAllCountForGroup =
                        toInt32(ctx,
                                getProp(ctx, atObj, "RemainAtAllCountForGroup"),
                                toInt32(ctx, getProp(ctx, atObj, "remainAtAllCountForGroup"), 0));
                if (!info.canAtAll && info.remainAtAllCountForUin > 0) {
                    info.canAtAll = true;
                }
                return info;
            });
    co_return res.value_or(Nt::GroupAtAllRemainInfo{});
}

auto NtEngineServiceBackend::kickGroupMember(const std::int64_t groupId,
                                             const std::int64_t userUin,
                                             const bool         rejectAddAgain,
                                             std::string        reason) -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return;
    }
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "kickMember",
                [groupId, targetUid = *uid, rejectAddAgain, reason = std::move(reason)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array uids = {targetUid};
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(makeV8StringArray(iso, ctx, uids));
                    args.emplace_back(v8::Boolean::New(iso, rejectAddAgain));
                    args.emplace_back(v8Str(iso, reason));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::muteGroupMember(const std::int64_t groupId,
                                             const std::int64_t userUin,
                                             const std::int32_t durationSeconds) -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return;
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
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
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
    auto newOwnerUid = co_await resolveUid(targetUin);
    if (!newOwnerUid || newOwnerUid->empty()) {
        throw std::runtime_error("target owner uid not found");
    }
    const auto self = NtStore::instance().getSelfAccount();
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "transferGroup",
                [groupId, oldUid = self.uid, newUid = *newOwnerUid](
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
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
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
    const auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await PacketFallback::setGroupSpecialTitle0x8fc_2(
                groupId, *uid, std::move(specialTitle), durationSeconds);
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setGroupIdentityTitleInfo(const std::int64_t groupId,
                                                       const std::int64_t userUin,
                                                       const std::int32_t titleId,
                                                       std::string        titleText) -> Async::Future<void> {
    return callKernelVoid(
            "GroupService",
            "setIdentityTitleInfo",
            [groupId, userUin, titleId, titleText = std::move(titleText)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "groupCode", std::to_string(groupId));
                setPropStr(ctx, req, "memberUin", std::to_string(userUin));
                setPropInt(ctx, req, "titleId", titleId);
                setPropStr(ctx, req, "identityTitle", titleText);
                args.emplace_back(req);
            });
}

auto NtEngineServiceBackend::setGroupName(const std::int64_t groupId, std::string groupName) -> Async::Future<void> {
    return callKernelVoid("GroupService",
                          "modifyGroupName",
                          [groupId, name = std::move(groupName)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8Str(iso, name));
                              args.emplace_back(v8::Boolean::New(iso, false));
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
        return Async::Future<void>::rejected(resolved.error());
    }
    const std::string localPath = resolved->localPath.string();
    return callKernelVoid(
            "GroupService",
            "setHeader",
            [groupId, localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8Str(iso, localPath));
            });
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

auto NtEngineServiceBackend::getGroupAnnouncements(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> {
    const auto psKey = (co_await getPskey("qun.qq.com")).value_or("");
    co_return co_await NtSessionBridge::instance().runAsync<std::vector<Nt::GroupAnnouncementInfo>>(
            [groupId, psKey](v8::Isolate*                                                  iso,
                             v8::Local<v8::Context>                                        ctx,
                             const Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.resolve(NtStore::instance().getGroupAnnouncements(groupId).value_or(
                            std::vector<Nt::GroupAnnouncementInfo>{}));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitGroupAnnouncements(iso, ctx, groupId, 5000);

                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "startIndex", 0);
                setPropInt(ctx, req, "num", 20);
                setPropInt(ctx, req, "needInstructionsForJoinGroup", 1);
                setPropInt(ctx, req, "needPublisherInfo", 1);
                v8::Local<v8::Value> listArgs[4] = {
                        v8Str(iso, std::to_string(groupId)),
                        v8Str(iso, psKey),
                        v8Str(iso, ""),
                        req,
                };
                if (!psKey.empty()) {
                    (void) callMethod(ctx, grpSvc, "getGroupBulletinList", listArgs);
                } else {
                    v8::Local<v8::Value> simpleArgs[1] = {v8Str(iso, std::to_string(groupId))};
                    (void) callMethod(ctx, grpSvc, "getGroupBulletin", simpleArgs);
                }
                waitFut.then([p](const Expected<std::vector<Nt::GroupAnnouncementInfo>>& res) mutable {
                    p.resolve(res.value_or(std::vector<Nt::GroupAnnouncementInfo>{}));
                });
            });
}

auto NtEngineServiceBackend::sendGroupAnnouncement(const std::int64_t groupId,
                                                   std::string        content,
                                                   std::string        imageFile,
                                                   const bool         pinned) -> Async::Future<std::string> {
    const auto psKey = (co_await getPskey("qun.qq.com")).value_or("");

    std::string  picId;
    std::int32_t picW = 0;
    std::int32_t picH = 0;
    if (!imageFile.empty()) {
        auto resolved = resolveMediaResource(imageFile, "jpg");
        if (!resolved) {
            co_return unexpected(resolved.error());
        }
        const auto localPath = resolved->localPath.string();
        auto       uploaded  = co_await callKernel<std::tuple<std::string, std::int32_t, std::int32_t>>(
                "GroupService",
                "uploadGroupBulletinPic",
                [groupId, psKey, localPath](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8Str(iso, psKey));
                    args.emplace_back(v8Str(iso, localPath));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        if (const auto pi = getProp(c, v.As<v8::Object>(), "picInfo"); pi->IsObject()) {
                            const auto pObj = pi.As<v8::Object>();
                            return std::make_tuple(toUtf8(iso, getProp(c, pObj, "id")),
                                                   toInt32(c, getProp(c, pObj, "width")),
                                                   toInt32(c, getProp(c, pObj, "height")));
                        }
                    }
                    return std::make_tuple(std::string{}, 0, 0);
                });
        if (!uploaded) {
            co_return unexpected(uploaded.error());
        }
        std::tie(picId, picW, picH) = *uploaded;
    }

    co_return co_await callKernel<std::string>(
            "GroupService",
            "publishGroupBulletin",
            [groupId, psKey, content = std::move(content), pinned, picId = std::move(picId), picW, picH](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto info = v8::Object::New(iso);
                setPropStr(ctx, info, "text", content);
                setPropInt(ctx, info, "pinned", pinned ? 1 : 0);
                setPropInt(ctx, info, "confirmRequired", 0);
                if (!picId.empty()) {
                    const auto picObj = v8::Object::New(iso);
                    setPropStr(ctx, picObj, "id", picId);
                    setPropInt(ctx, picObj, "width", picW);
                    setPropInt(ctx, picObj, "height", picH);
                    setProp(ctx, info, "picInfo", picObj);
                }
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8Str(iso, psKey));
                args.emplace_back(info);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? toUtf8(iso, getProp(c, v.As<v8::Object>(), "feedId")) : std::string{};
            });
}

auto NtEngineServiceBackend::deleteGroupAnnouncement(const std::int64_t groupId, std::string noticeId)
        -> Async::Future<void> {
    const auto psKey = (co_await getPskey("qun.qq.com")).value_or("");
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "deleteGroupBulletin",
                [groupId, psKey, noticeId = std::move(noticeId)](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8Str(iso, psKey));
                    args.emplace_back(v8Str(iso, noticeId));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::getGroupEssenceMessages(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupEssenceMessage>> {
    auto listRes = co_await callKernel<std::vector<Nt::GroupEssenceMessage>>(
            "GroupService",
            "fetchGroupEssenceListV2",
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "groupCode", std::to_string(groupId));
                setPropInt(ctx, req, "pageStart", 0);
                setPropInt(ctx, req, "pageLimit", 50);
                args.emplace_back(req);
            },
            [groupId](v8::Isolate* iso, v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return parseEssenceResponseV8(iso, c, groupId, v);
            },
            false);

    std::vector<Nt::GroupEssenceMessage> items = listRes ? std::move(*listRes) : std::vector<Nt::GroupEssenceMessage>{};

    if (items.empty()) {
        const auto credsRes = co_await getWebCredentials("qun.qq.com");
        if (credsRes && !credsRes->pskey.empty()) {
            auto v1Res = co_await callKernel<std::vector<Nt::GroupEssenceMessage>>(
                    "GroupService",
                    "fetchGroupEssenceList",
                    [groupId, psKey = credsRes->pskey](v8::Isolate*                       iso,
                                                       const v8::Local<v8::Context>       ctx,
                                                       std::vector<v8::Local<v8::Value>>& args) {
                        const auto req = v8::Object::New(iso);
                        setPropStr(ctx, req, "groupCode", std::to_string(groupId));
                        setPropInt(ctx, req, "pageStart", 0);
                        setPropInt(ctx, req, "pageLimit", 50);
                        args.emplace_back(req);
                        args.emplace_back(v8Str(iso, psKey));
                    },
                    [groupId](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                        return parseEssenceResponseV8(iso, c, groupId, v);
                    },
                    false);
            if (v1Res && !v1Res->empty()) {
                items = std::move(*v1Res);
            }
        }
        if (items.empty() && credsRes && !credsRes->cookies.empty() && credsRes->bkn != 0) {
            const auto url = std::format("https://qun.qq.com/cgi-bin/group_digest/"
                                         "digest_list?bkn={}&bkn_ck={}&group_code={}&page_start=0&page_limit=50",
                                         credsRes->bkn,
                                         credsRes->bkn,
                                         groupId);
            const std::array<std::pair<std::string, std::string>, 1> hdrs = {{{"Cookie", credsRes->cookies}}};
            if (auto httpBody = httpRequestUtf8(url, "GET", hdrs); httpBody && !httpBody->empty()) {
                if (const auto parsed = nlohmann::json::parse(*httpBody, nullptr, false);
                    parsed.is_object() && parsed.contains("data") && parsed["data"].is_object()) {
                    if (const auto& data = parsed["data"]; data.contains("msg_list") && data["msg_list"].is_array()) {
                        const auto grpCode = std::to_string(groupId);
                        for (const auto& m: data["msg_list"]) {
                            if (!m.is_object())
                                continue;
                            const auto   msgSeq  = m.value("msg_seq", std::int64_t{0});
                            const auto   msgRand = m.value("msg_random", std::int64_t{0});
                            std::int32_t shortId = 0;
                            std::string  msgId;
                            if (msgSeq > 0) {
                                if (const auto stored = NtStore::instance().lookupMessageBySeq(2, grpCode, msgSeq)) {
                                    shortId = stored->messageId;
                                    msgId   = stored->msgId;
                                }
                            }
                            std::string summary;
                            if (m.contains("msg_content") && m["msg_content"].is_array()) {
                                for (const auto& cItem: m["msg_content"]) {
                                    if (cItem.is_object()) {
                                        summary += cItem.value("text", std::string{});
                                    }
                                }
                            }
                            auto parseUinStr = [](const nlohmann::json& j, const char* key) -> std::int64_t {
                                if (!j.contains(key))
                                    return 0;
                                if (j[key].is_number_integer())
                                    return j[key].get<std::int64_t>();
                                if (j[key].is_string()) {
                                    try {
                                        return std::stoll(j[key].get<std::string>());
                                    } catch (...) {}
                                }
                                return 0;
                            };
                            items.push_back(Nt::GroupEssenceMessage{
                                    .groupId        = groupId,
                                    .messageId      = shortId,
                                    .msgId          = std::move(msgId),
                                    .msgSeq         = msgSeq,
                                    .msgRandom      = msgRand,
                                    .senderUin      = parseUinStr(m, "sender_uin"),
                                    .senderName     = m.value("sender_nick", std::string{}),
                                    .operatorUin    = parseUinStr(m, "add_digest_uin"),
                                    .operatorName   = m.value("add_digest_nick", std::string{}),
                                    .addTime        = m.value("add_digest_time", std::int64_t{0}),
                                    .contentSummary = std::move(summary),
                            });
                        }
                    }
                }
            }
        }
    }

    for (auto& e: items) {
        if (e.messageId == 0 && e.msgSeq > 0) {
            if (auto hist = co_await getGroupHistoryMessages(groupId, e.msgSeq, 1); hist && !hist->empty()) {
                for (const auto& rec: *hist) {
                    if (rec.msgSeq == e.msgSeq) {
                        e.messageId = rec.messageId;
                        e.msgId     = rec.msgId;
                        break;
                    }
                }
            }
        }
    }
    co_return items;
}

auto NtEngineServiceBackend::setGroupEssenceMessage(const std::int64_t groupId,
                                                    const std::int32_t messageId,
                                                    const bool         add) -> Async::Future<void> {
    std::int64_t msgSeq    = 0;
    std::int64_t msgRandom = 0;

    if (const auto stored = NtStore::instance().lookupMessageById(messageId)) {
        msgSeq    = stored->msgSeq;
        msgRandom = stored->msgRandom;
        if ((msgSeq == 0 || msgRandom == 0) && !stored->msgId.empty()) {
            if (auto rec = co_await getMessage(Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid},
                                               stored->msgId);
                rec && *rec) {
                msgSeq    = (*rec)->msgSeq;
                msgRandom = (*rec)->msgRandom;
            }
        }
    }
    if (msgSeq == 0 && messageId > 0) {
        const auto grpCode = std::to_string(groupId);
        if (const auto bySeq = NtStore::instance().lookupMessageBySeq(2, grpCode, messageId)) {
            msgSeq    = bySeq->msgSeq;
            msgRandom = bySeq->msgRandom;
        }
    }
    if (msgSeq == 0 && !add) {
        if (auto essList = co_await getGroupEssenceMessages(groupId); essList) {
            for (const auto& e: *essList) {
                if (e.messageId == messageId || e.msgSeq == messageId) {
                    msgSeq    = e.msgSeq;
                    msgRandom = e.msgRandom;
                    break;
                }
            }
        }
    }
    if (msgSeq == 0 && messageId > 0) {
        if (auto hist = co_await getGroupHistoryMessages(groupId, messageId, 1); hist && !hist->empty()) {
            msgSeq    = (*hist)[0].msgSeq;
            msgRandom = (*hist)[0].msgRandom;
        }
    }
    if (msgSeq == 0) {
        throw std::runtime_error(std::format("messageId {} not found for group {}", messageId, groupId));
    }

    auto callRes = co_await callKernelVoid("GroupService",
                                           add ? "addGroupEssence" : "removeGroupEssence",
                                           [groupId, msgSeq, msgRandom](v8::Isolate*                       iso,
                                                                        const v8::Local<v8::Context>       ctx,
                                                                        std::vector<v8::Local<v8::Value>>& args) {
                                               const auto param = v8::Object::New(iso);
                                               setPropStr(ctx, param, "groupCode", std::to_string(groupId));
                                               setPropInt(ctx, param, "msgSeq", msgSeq);
                                               setPropInt(ctx, param, "msgRandom", msgRandom);
                                               args.emplace_back(param);
                                           });
    if (!callRes) {
        throw std::runtime_error(callRes.error().message);
    }
}

auto NtEngineServiceBackend::getGroupHonorInfo(const std::int64_t groupId, std::string type)
        -> Async::Future<Nt::GroupHonorInfo> {
    (void) type;
    return callKernel<Nt::GroupHonorInfo>(
            "GroupService",
            "getGroupHonorList",
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "groupCode", std::to_string(groupId));
                args.emplace_back(req);
            },
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                Nt::GroupHonorInfo info{};
                info.groupId = groupId;
                if (!v->IsObject()) {
                    return info;
                }
                const auto hlVal = getProp(c, v.As<v8::Object>(), "groupMemberHonorList");
                if (!hlVal->IsObject()) {
                    return info;
                }
                const auto hlObj = hlVal.As<v8::Object>();
                if (const auto honorInfos = getProp(c, hlObj, "honorInfos"); honorInfos->IsArray()) {
                    const auto arr = honorInfos.As<v8::Array>();
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(c, i).ToLocal(&item) || !item->IsObject())
                            continue;
                        const auto io        = item.As<v8::Object>();
                        const int  honorType = toInt32(c, getProp(c, io, "id"));
                        const auto uin       = toInt64(c, getProp(c, io, "uin"));
                        const auto dayCount  = toInt32(c, getProp(c, io, "dayCount"));
                        auto       avatar    = toUtf8(iso, getProp(c, io, "avatar"));
                        if (avatar.empty() && uin > 0) {
                            avatar = formatUserAvatarUrl(uin);
                        }
                        auto desc = toUtf8(iso, getProp(c, io, "desc"));
                        if (desc.empty() && dayCount > 0) {
                            desc = std::format("连续{}天", dayCount);
                        }
                        Nt::GroupHonorMember mem{
                                .uin         = uin,
                                .nickname    = toUtf8(iso, getProp(c, io, "nick")),
                                .avatarUrl   = std::move(avatar),
                                .description = std::move(desc),
                                .dayCount    = dayCount,
                        };
                        switch (honorType) {
                        case 1:
                            if (!info.currentTalkative) {
                                info.currentTalkative = mem;
                            }
                            info.talkativeList.push_back(std::move(mem));
                            break;
                        case 2:
                            info.performerList.push_back(std::move(mem));
                            break;
                        case 3:
                            info.legendList.push_back(std::move(mem));
                            break;
                        case 6:
                            info.strongNewbieList.push_back(std::move(mem));
                            break;
                        case 7:
                            info.emotionList.push_back(std::move(mem));
                            break;
                        default:
                            break;
                        }
                    }
                }
                return info;
            });
}

auto NtEngineServiceBackend::groupSignIn(const std::int64_t groupId) -> Async::Future<void> {
    const auto self = NtStore::instance().getSelfAccount();
    const auto env  = Host::environment();
    return PacketFallback::groupSignIn0xeb7_1(self.uin, groupId, env.qqVersion);
}

auto NtEngineServiceBackend::requestJoinGroup(const std::int64_t groupId, std::string comment) -> Async::Future<void> {
    return callKernelVoid("GroupService",
                          "reqToJoinGroup",
                          [groupId, comment = std::move(comment)](v8::Isolate*                       iso,
                                                                  v8::Local<v8::Context>             ctx,
                                                                  std::vector<v8::Local<v8::Value>>& args) {
                              const auto reqInfo = v8::Object::New(iso);
                              setPropStr(ctx, reqInfo, "groupCode", std::to_string(groupId));
                              setPropStr(ctx, reqInfo, "applyMsg", comment);
                              setPropStr(ctx, reqInfo, "auth", "");
                              setPropInt(ctx, reqInfo, "sourceId", 30010);
                              setPropInt(ctx, reqInfo, "sourceSubId", 3);
                              setProp(ctx, reqInfo, "richMsg", makeV8Uint8Array(iso, {}));
                              setPropStr(ctx, reqInfo, "token", "");
                              setPropStr(ctx, reqInfo, "noVerifyAuth", "");
                              setProp(ctx, reqInfo, "transInfo", makeV8Uint8Array(iso, {}));
                              args.emplace_back(reqInfo);
                          });
}

auto NtEngineServiceBackend::getGroupShareCardArkJson(const std::int64_t groupId) -> Async::Future<std::string> {
    auto ark = co_await callKernel<std::string>(
            "GroupService",
            "getGroupRecommendContactArkJson",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? toUtf8(iso, getProp(c, v.As<v8::Object>(), "arkJson")) : std::string{};
            });
    co_return ark.value_or("");
}

auto NtEngineServiceBackend::getGroupPendingRequests() -> Async::Future<std::vector<Nt::GroupRequestInfo>> {
    auto fetched = co_await NtSessionBridge::instance().runAsync<std::vector<Nt::GroupRequestInfo>>(
            [](v8::Isolate*                                             iso,
               const v8::Local<v8::Context>                             ctx,
               const Async::Promise<std::vector<Nt::GroupRequestInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.resolve(NtStore::instance().listGroupRequests());
                    return;
                }
                v8::Local<v8::Value> args[4] = {
                        v8::Boolean::New(iso, false),
                        v8Str(iso, ""),
                        v8::Integer::New(iso, 50),
                        v8::Integer::New(iso, 0),
                };
                auto res = callMethod(ctx, grpSvc, "getSingleScreenNotifiesV2", args);
                if (!res) {
                    p.resolve(NtStore::instance().listGroupRequests());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (v->IsObject()) {
                                const auto notifies = getProp(c, v.As<v8::Object>(), "notifies");
                                if (notifies->IsArray()) {
                                    const auto arr = notifies.As<v8::Array>();
                                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                        v8::Local<v8::Value> nv;
                                        if (!arr->Get(c, i).ToLocal(&nv) || !nv->IsObject())
                                            continue;
                                        const auto n      = nv.As<v8::Object>();
                                        const auto seq    = toUtf8(iso, getProp(c, n, "seq"));
                                        const int  type   = toInt32(c, getProp(c, n, "type"));
                                        const int  status = toInt32(c, getProp(c, n, "status"));
                                        if (type != 1 && type != 2 && type != 4 && type != 5)
                                            continue;
                                        std::int64_t groupId = 0;
                                        std::string  groupName;
                                        if (const auto grp = getProp(c, n, "group"); grp->IsObject()) {
                                            const auto gObj = grp.As<v8::Object>();
                                            try {
                                                groupId = std::stoll(toUtf8(iso, getProp(c, gObj, "groupCode")));
                                            } catch (...) {}
                                            groupName = toUtf8(iso, getProp(c, gObj, "groupName"));
                                        }
                                        std::string u1Uid, u1Nick, u2Uid, u2Nick, u3Uid;
                                        if (const auto u1 = getProp(c, n, "user1"); u1->IsObject()) {
                                            u1Uid  = toUtf8(iso, getProp(c, u1.As<v8::Object>(), "uid"));
                                            u1Nick = toUtf8(iso, getProp(c, u1.As<v8::Object>(), "nickName"));
                                        }
                                        if (const auto u2 = getProp(c, n, "user2"); u2->IsObject()) {
                                            u2Uid  = toUtf8(iso, getProp(c, u2.As<v8::Object>(), "uid"));
                                            u2Nick = toUtf8(iso, getProp(c, u2.As<v8::Object>(), "nickName"));
                                        }
                                        if (const auto u3 = getProp(c, n, "user3"); u3->IsObject()) {
                                            u3Uid = toUtf8(iso, getProp(c, u3.As<v8::Object>(), "uid"));
                                        }
                                        NtStore::instance().upsertGroupRequest(Nt::GroupRequestInfo{
                                                .flag          = std::format("group:{}:{}:{}", groupId, seq, type),
                                                .seq           = seq,
                                                .groupId       = groupId,
                                                .groupName     = std::move(groupName),
                                                .subType       = (type == 1) ? "add" : "invite",
                                                .initiatorUid  = u1Uid,
                                                .initiatorUin  = resolveUinFromKernelSync(iso, c, u1Uid),
                                                .initiatorName = std::move(u1Nick),
                                                .invitorUid    = u2Uid,
                                                .invitorUin    = resolveUinFromKernelSync(iso, c, u2Uid),
                                                .invitorName   = std::move(u2Nick),
                                                .actorUin      = resolveUinFromKernelSync(iso, c, u3Uid),
                                                .comment       = toUtf8(iso, getProp(c, n, "postscript")),
                                                .timestamp = toInt64(c, getProp(c, n, "actionTime"), nowUnixSeconds()),
                                                .state     = status,
                                        });
                                    }
                                }
                            }
                            p.resolve(NtStore::instance().listGroupRequests());
                        },
                        [p](const std::string&) mutable { p.resolve(NtStore::instance().listGroupRequests()); });
            });
    if (!fetched) {
        co_return unexpected(fetched.error());
    }
    auto list = std::move(*fetched);
    for (auto& r: list) {
        bool changed = false;
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            if (auto u = co_await resolveUin(r.initiatorUid); u && *u > 0) {
                r.initiatorUin = *u;
                changed        = true;
            }
        }
        if (r.invitorUin == 0 && !r.invitorUid.empty()) {
            if (auto u = co_await resolveUin(r.invitorUid); u && *u > 0) {
                r.invitorUin = *u;
                changed      = true;
            }
        }
        if (changed) {
            NtStore::instance().upsertGroupRequest(r);
        }
    }
    co_return list;
}

auto NtEngineServiceBackend::handleGroupRequest(const std::string flag, const bool approve, std::string reason)
        -> Async::Future<void> {
    const auto stored = NtStore::instance().getGroupRequest(flag);
    if (!stored) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::General, CommonErrorCode::NotFound, "group request flag not found: " + flag));
    }
    const auto& req = *stored;
    return callKernelVoid("GroupService",
                          "operateSysNotify",
                          [req, approve, reason = std::move(reason)](v8::Isolate*                       iso,
                                                                     v8::Local<v8::Context>             ctx,
                                                                     std::vector<v8::Local<v8::Value>>& args) {
                              const auto msg = v8::Object::New(iso);
                              setPropInt(ctx, msg, "operateType", approve ? 1 : 2);
                              const auto targetMsg = v8::Object::New(iso);
                              setPropStr(ctx, targetMsg, "seq", req.seq);
                              setPropInt(ctx, targetMsg, "type", req.subType == "invite" ? 5 : 1);
                              setPropStr(ctx, targetMsg, "groupCode", std::to_string(req.groupId));
                              setPropStr(ctx, targetMsg, "postscript", reason);
                              setProp(ctx, msg, "targetMsg", targetMsg);
                              args.emplace_back(v8::Boolean::New(iso, false));
                              args.emplace_back(msg);
                          });
}

auto NtEngineServiceBackend::getFriendList(const bool forceRefresh) -> Async::Future<std::vector<Nt::FriendInfo>> {
    return NtSessionBridge::instance().runAsync<std::vector<Nt::FriendInfo>>(
            [forceRefresh](v8::Isolate*                                       iso,
                           const v8::Local<v8::Context>                       ctx,
                           const Async::Promise<std::vector<Nt::FriendInfo>>& p) {
                const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                if (buddySvc.IsEmpty()) {
                    p.resolve({});
                    return;
                }
                v8::Local<v8::Value> v2Args[3] = {
                        v8Str(iso, "CloverCore"),
                        v8::Boolean::New(iso, forceRefresh),
                        v8::Integer::New(iso, 0),
                };
                auto res = callMethod(ctx, buddySvc, "getBuddyListV2", v2Args);
                if (!res) {
                    p.resolve({});
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            std::vector<Nt::FriendInfo> out;
                            const auto                  catsVal =
                                    (v->IsObject() && !v->IsArray()) ? getProp(c, v.As<v8::Object>(), "data") : v;
                            if (!catsVal->IsArray()) {
                                p.resolve({});
                                return;
                            }
                            const auto cats = catsVal.As<v8::Array>();

                            struct PendingUidEntry {
                                std::string  uid;
                                std::int32_t catId{};
                                std::string  catName;
                            };
                            std::vector<PendingUidEntry> uidEntries;
                            std::vector<std::string>     allUids;

                            for (std::uint32_t ci = 0; ci < cats->Length(); ++ci) {
                                v8::Local<v8::Value> cv;
                                if (!cats->Get(c, ci).ToLocal(&cv) || !cv->IsObject())
                                    continue;
                                const auto co      = cv.As<v8::Object>();
                                const auto catId   = toInt32(c, getProp(c, co, "categoryId"));
                                const auto catName = toUtf8(iso, getProp(c, co, "categroyName"));
                                if (const auto buddyUids = getProp(c, co, "buddyUids"); buddyUids->IsArray()) {
                                    const auto uArr = buddyUids.As<v8::Array>();
                                    for (std::uint32_t ui = 0; ui < uArr->Length(); ++ui) {
                                        v8::Local<v8::Value> uv;
                                        if (uArr->Get(c, ui).ToLocal(&uv) && uv->IsString()) {
                                            auto u = toUtf8(iso, uv);
                                            if (!u.empty()) {
                                                allUids.push_back(u);
                                                uidEntries.push_back(PendingUidEntry{
                                                        .uid = std::move(u), .catId = catId, .catName = catName});
                                            }
                                        }
                                    }
                                } else if (const auto buddies = getProp(c, co, "buddyList"); buddies->IsArray()) {
                                    const auto barr = buddies.As<v8::Array>();
                                    for (std::uint32_t bi = 0; bi < barr->Length(); ++bi) {
                                        v8::Local<v8::Value> bv;
                                        if (barr->Get(c, bi).ToLocal(&bv) && bv->IsObject()) {
                                            out.push_back(parseFriendObj(iso, c, bv.As<v8::Object>(), catId, catName));
                                        }
                                    }
                                }
                            }

                            if (!allUids.empty()) {
                                v8::Local<v8::Value> profileMap;
                                if (const auto profSvc =
                                            NtSessionBridge::instance().getService(iso, c, "getProfileService");
                                    !profSvc.IsEmpty()) {
                                    v8::Local<v8::Value> pArgs[2] = {
                                            v8Str(iso, "CloverCore"),
                                            makeV8StringArray(iso, c, allUids),
                                    };
                                    if (auto pm = callMethod(c, profSvc, "getCoreAndBaseInfo", pArgs);
                                        pm && !pm->IsEmpty()) {
                                        profileMap = *pm;
                                    }
                                }
                                out.reserve(out.size() + uidEntries.size());
                                for (const auto& entry: uidEntries) {
                                    if (!profileMap.IsEmpty()) {
                                        if (const auto profVal = lookupV8MapOrObject(iso, c, profileMap, entry.uid);
                                            !profVal.IsEmpty() && profVal->IsObject()) {
                                            out.push_back(parseFriendObj(
                                                    iso, c, profVal.As<v8::Object>(), entry.catId, entry.catName));
                                            continue;
                                        }
                                    }
                                    const auto uin = NtStore::instance().getUin(entry.uid);
                                    out.push_back(Nt::FriendInfo{
                                            .uin          = uin,
                                            .uid          = entry.uid,
                                            .categoryId   = entry.catId,
                                            .categoryName = entry.catName,
                                            .avatarUrl    = uin > 0 ? formatUserAvatarUrl(uin) : std::string{},
                                    });
                                }
                            }
                            p.resolve(std::move(out));
                        },
                        [p](const std::string&) mutable { p.resolve({}); });
            });
}

auto NtEngineServiceBackend::getFriendCategories() -> Async::Future<std::vector<Nt::FriendCategoryInfo>> {
    return callKernel<std::vector<Nt::FriendCategoryInfo>>(
            "BuddyService",
            "getBuddyListV2",
            [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, "CloverCore"));
                args.emplace_back(v8::Boolean::New(iso, false));
                args.emplace_back(v8::Integer::New(iso, 0));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::FriendCategoryInfo> out;
                const auto catsVal = (v->IsObject() && !v->IsArray()) ? getProp(c, v.As<v8::Object>(), "data") : v;
                if (catsVal->IsArray()) {
                    const auto cats = catsVal.As<v8::Array>();
                    out.reserve(cats->Length());
                    for (std::uint32_t i = 0; i < cats->Length(); ++i) {
                        v8::Local<v8::Value> cv;
                        if (!cats->Get(c, i).ToLocal(&cv) || !cv->IsObject())
                            continue;
                        const auto co      = cv.As<v8::Object>();
                        const auto uidsVal = getProp(c, co, "buddyUids");
                        const auto count   = toInt32(
                                c,
                                getProp(c, co, "categroyMbCount"),
                                uidsVal->IsArray() ? static_cast<std::int32_t>(uidsVal.As<v8::Array>()->Length()) : 0);
                        out.push_back(Nt::FriendCategoryInfo{
                                .categoryId   = toInt32(c, getProp(c, co, "categoryId")),
                                .categoryName = toUtf8(iso, getProp(c, co, "categroyName")),
                                .friendCount  = count,
                                .sortId       = toInt32(c, getProp(c, co, "categorySortId")),
                        });
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::isBuddy(const std::int64_t userUin) -> Async::Future<bool> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return false;
    }
    auto res = co_await callKernel<bool>(
            "BuddyService",
            "isBuddy",
            [targetUid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, targetUid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, v8::Local<v8::Value> val) { return toBool(iso, val, false); },
            false);
    co_return res.value_or(false);
}

auto NtEngineServiceBackend::setFriendRemark(const std::int64_t userUin, std::string remark) -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid(
                "BuddyService",
                "setBuddyRemark",
                [targetUid = *uid, remark = std::move(remark)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto param = v8::Object::New(iso);
                    setPropStr(ctx, param, "uid", targetUid);
                    setPropStr(ctx, param, "remark", remark);
                    args.emplace_back(param);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setFriendCategory(const std::int64_t userUin, const std::int32_t categoryId)
        -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setBuddyCategory",
                                         [targetUid = *uid, categoryId](v8::Isolate* iso,
                                                                        v8::Local<v8::Context>,
                                                                        std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Integer::New(iso, categoryId));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::addFriendCategory(std::string name) -> Async::Future<void> {
    return callKernelVoid("BuddyService",
                          "addCategory",
                          [name = std::move(name)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, name));
                          });
}

auto NtEngineServiceBackend::renameFriendCategory(const std::int32_t categoryId, std::string newName)
        -> Async::Future<void> {
    return callKernelVoid("BuddyService",
                          "renameCategory",
                          [categoryId, newName = std::move(newName)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Integer::New(iso, categoryId));
                              args.emplace_back(v8Str(iso, newName));
                          });
}

auto NtEngineServiceBackend::deleteFriendCategory(const std::int32_t categoryId) -> Async::Future<void> {
    return callKernelVoid(
            "BuddyService",
            "delCategory",
            [categoryId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Integer::New(iso, categoryId));
            });
}

auto NtEngineServiceBackend::setFriendTop(const std::int64_t userUin, const bool isTop) -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setTop",
                                         [targetUid = *uid, isTop](v8::Isolate* iso,
                                                                   v8::Local<v8::Context>,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, isTop));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setFriendSpecialCare(const std::int64_t userUin, const bool enable)
        -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "SetSpecialCare",
                                         [targetUid = *uid, enable](v8::Isolate* iso,
                                                                    v8::Local<v8::Context>,
                                                                    std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, enable));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setFriendMsgNotify(const std::int64_t userUin, const bool enable) -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setMsgNotify",
                                         [targetUid = *uid, enable](v8::Isolate* iso,
                                                                    v8::Local<v8::Context>,
                                                                    std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, !enable));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::deleteFriend(const std::int64_t userUin, const bool block) -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "delBuddy",
                                         [targetUid = *uid, block](v8::Isolate*                       iso,
                                                                   v8::Local<v8::Context>             ctx,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             const auto param = v8::Object::New(iso);
                                             setPropStr(ctx, param, "friendUid", targetUid);
                                             setPropBool(ctx, param, "tempBlock", block);
                                             setPropBool(ctx, param, "tempBothDel", true);
                                             args.emplace_back(param);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::sendProfileLike(const std::int64_t userUin, const std::int32_t times)
        -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid("ProfileLikeService",
                                         "setBuddyProfileLike",
                                         [targetUid = *uid, times](v8::Isolate*                       iso,
                                                                   v8::Local<v8::Context>             ctx,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             const auto info = v8::Object::New(iso);
                                             setPropStr(ctx, info, "friendUid", targetUid);
                                             setPropInt(ctx, info, "sourceId", 71);
                                             setPropInt(ctx, info, "doLikeCount", times > 0 ? times : 1);
                                             setPropInt(ctx, info, "doLikeTollCount", 0);
                                             args.emplace_back(info);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::isFriendBlacklisted(const std::int64_t userUin) -> Async::Future<bool> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return false;
    const auto res = co_await callKernel<bool>(
            "BuddyService",
            "isBlocked",
            [uid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, uid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, v8::Local<v8::Value> val) { return toBool(iso, val, false); },
            false);
    co_return res.value_or(false);
}

auto NtEngineServiceBackend::setFriendBlock(const std::int64_t userUin, const bool block) -> Async::Future<void> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty())
        co_return;
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setBlock",
                                         [targetUid = *uid, block](v8::Isolate* iso,
                                                                   v8::Local<v8::Context>,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, block));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::requestAddFriend(const std::int64_t userUin,
                                              std::string        message,
                                              std::string        remark,
                                              const std::int32_t categoryId) -> Async::Future<void> {
    std::string uid;
    if (auto resolved = co_await resolveUid(userUin); resolved && !resolved->empty()) {
        uid = std::move(*resolved);
    }
    if (auto r = co_await callKernelVoid(
                "BuddyService",
                "reqToAddFriends",
                [userUin, uid = std::move(uid), message = std::move(message), remark = std::move(remark), categoryId](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto reqInfo = v8::Object::New(iso);
                    setPropStr(ctx, reqInfo, "buddyUin", std::to_string(userUin));
                    setPropStr(ctx, reqInfo, "buddyUid", uid);
                    setPropStr(ctx, reqInfo, "phoneNumber", "");
                    setPropStr(ctx, reqInfo, "msg", message);
                    setPropStr(ctx, reqInfo, "remark", remark);
                    setPropInt(ctx, reqInfo, "buddyCategory", categoryId);
                    setPropInt(ctx, reqInfo, "sourceID", 3004);
                    setPropInt(ctx, reqInfo, "sourceSubID", 0);
                    args.emplace_back(reqInfo);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::getFriendPendingRequests() -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    auto fetched = co_await NtSessionBridge::instance().runAsync<std::vector<Nt::FriendRequestInfo>>(
            [](v8::Isolate*                                              iso,
               const v8::Local<v8::Context>                              ctx,
               const Async::Promise<std::vector<Nt::FriendRequestInfo>>& p) {
                if (const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                    !buddySvc.IsEmpty()) {
                    if (const auto res = callMethod(ctx, buddySvc, "getBuddyReq"); res) {
                        attachV8PromiseContinuation(
                                iso,
                                ctx,
                                *res,
                                [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                    if (v->IsObject()) {
                                        const auto reqsVal = getProp(c, v.As<v8::Object>(), "buddyReqs");
                                        if (reqsVal->IsArray()) {
                                            const auto reqs = reqsVal.As<v8::Array>();
                                            for (std::uint32_t i = 0; i < reqs->Length(); ++i) {
                                                v8::Local<v8::Value> rv;
                                                if (!reqs->Get(c, i).ToLocal(&rv) || !rv->IsObject())
                                                    continue;
                                                const auto r         = rv.As<v8::Object>();
                                                const auto friendUid = toUtf8(iso, getProp(c, r, "friendUid"));
                                                const auto reqTime =
                                                        toInt64(c, getProp(c, r, "reqTime"), nowUnixSeconds());
                                                const int reqType = toInt32(c, getProp(c, r, "reqType"));
                                                if (!friendUid.empty()) {
                                                    NtStore::instance().upsertFriendRequest(Nt::FriendRequestInfo{
                                                            .flag = std::format("friend:{}:{}", friendUid, reqTime),
                                                            .initiatorUid = friendUid,
                                                            .initiatorUin = resolveUinFromKernelSync(iso, c, friendUid),
                                                            .initiatorName = toUtf8(iso, getProp(c, r, "friendNick")),
                                                            .comment       = toUtf8(iso, getProp(c, r, "extWords")),
                                                            .source        = toUtf8(iso, getProp(c, r, "nameMore")),
                                                            .timestamp     = reqTime,
                                                            .state         = reqType,
                                                    });
                                                }
                                            }
                                        }
                                    }
                                    p.resolve(NtStore::instance().listFriendRequests());
                                },
                                [p](const std::string&) mutable {
                                    p.resolve(NtStore::instance().listFriendRequests());
                                });
                        return;
                    }
                }
                p.resolve(NtStore::instance().listFriendRequests());
            });
    if (!fetched) {
        co_return unexpected(fetched.error());
    }
    auto list = std::move(*fetched);
    for (auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            if (auto u = co_await resolveUin(r.initiatorUid); u && *u > 0) {
                r.initiatorUin = *u;
                NtStore::instance().upsertFriendRequest(r);
            }
        }
    }
    co_return list;
}

auto NtEngineServiceBackend::handleFriendRequest(std::string flag, const bool approve, std::string remark)
        -> Async::Future<void> {
    const auto stored = NtStore::instance().getFriendRequest(flag);
    if (!stored) {
        throw std::runtime_error("friend request flag not found: " + flag);
    }
    const auto& req = *stored;
    auto        ok  = co_await callKernelVoid("BuddyService",
                                              "approvalFriendRequest",
                                              [req, approve](v8::Isolate*                       iso,
                                                             const v8::Local<v8::Context>       ctx,
                                                             std::vector<v8::Local<v8::Value>>& args) {
                                          const auto arg = v8::Object::New(iso);
                                          setPropStr(ctx, arg, "friendUid", req.initiatorUid);
                                          setPropStr(ctx, arg, "reqTime", std::to_string(req.timestamp));
                                          setPropBool(ctx, arg, "accept", approve);
                                          args.emplace_back(arg);
                                              });
    if (!ok) {
        throw std::runtime_error(ok.error().message);
    }
    if (approve && !remark.empty() && !req.initiatorUid.empty()) {
        (void) co_await callKernelVoid(
                "BuddyService",
                "setBuddyRemark",
                [targetUid = req.initiatorUid, remark = std::move(remark)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto rp = v8::Object::New(iso);
                    setPropStr(ctx, rp, "uid", targetUid);
                    setPropStr(ctx, rp, "remark", remark);
                    args.emplace_back(rp);
                });
    }
    co_return;
}

auto NtEngineServiceBackend::getDoubtFriendRequests(const std::int32_t count)
        -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    const auto reqId = std::to_string(nowEpochMillis());
    (void) co_await callKernel<int>(
            "BuddyService",
            "getDoubtBuddyReq",
            [reqId, count](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, reqId));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8Str(iso, ""));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (v->IsObject()) {
                    if (const auto arrVal = getProp(c, v.As<v8::Object>(), "doubtList"); arrVal->IsArray()) {
                        const auto arr = arrVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> item;
                            if (!arr->Get(c, i).ToLocal(&item) || !item->IsObject())
                                continue;
                            const auto io  = item.As<v8::Object>();
                            const auto uid = toUtf8(iso, getProp(c, io, "uid"));
                            const auto ts  = toInt64(c, getProp(c, io, "reqTime"), nowUnixSeconds());
                            if (!uid.empty()) {
                                NtStore::instance().upsertDoubtFriendRequest(Nt::FriendRequestInfo{
                                        .flag          = std::format("doubt:{}:{}", uid, ts),
                                        .initiatorUid  = uid,
                                        .initiatorUin  = resolveUinFromKernelSync(iso, c, uid),
                                        .initiatorName = toUtf8(iso, getProp(c, io, "nick")),
                                        .comment       = toUtf8(iso, getProp(c, io, "msg")),
                                        .source        = toUtf8(iso, getProp(c, io, "source")),
                                        .timestamp     = ts,
                                        .state         = 0,
                                });
                            }
                        }
                    }
                }
                return 0;
            },
            false);

    auto list = NtStore::instance().listDoubtFriendRequests();
    for (auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            if (auto u = co_await resolveUin(r.initiatorUid); u && *u > 0) {
                r.initiatorUin = *u;
                NtStore::instance().upsertDoubtFriendRequest(r);
            }
        }
    }
    co_return list;
}

auto NtEngineServiceBackend::approveDoubtFriendRequest(std::string flagOrUid, std::string remark)
        -> Async::Future<void> {
    std::string uid = std::move(flagOrUid);
    if (uid.starts_with("doubt:")) {
        const auto p1 = uid.find(':', 6);
        uid           = p1 != std::string::npos ? uid.substr(6, p1 - 6) : uid.substr(6);
    }
    if (uid.empty()) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty doubt request uid"));
    }
    return callKernelVoid("BuddyService",
                          "approvalDoubtBuddyReq",
                          [uid = std::move(uid), remark = std::move(remark)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, uid));
                              args.emplace_back(v8Str(iso, "0"));
                              args.emplace_back(v8Str(iso, remark));
                          });
}

auto NtEngineServiceBackend::deleteDoubtFriendRequest(std::string flagOrUid) -> Async::Future<void> {
    std::string uid = std::move(flagOrUid);
    if (uid.starts_with("doubt:")) {
        const auto p1 = uid.find(':', 6);
        uid           = p1 != std::string::npos ? uid.substr(6, p1 - 6) : uid.substr(6);
    }
    return callKernelVoid(
            "BuddyService",
            "delDoubtBuddyReq",
            [uid = std::move(uid)](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, uid));
            });
}

auto NtEngineServiceBackend::getFriendShareCardArkJson(const std::int64_t userUin) -> Async::Future<std::string> {
    auto       uidRes = co_await resolveUid(userUin);
    const auto uid    = uidRes.value_or("");
    auto       ark    = co_await callKernel<std::string>(
            "BuddyService",
            "getBuddyRecommendContactArkJson",
            [userUin, uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(userUin)));
                args.emplace_back(v8Str(iso, uid));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? toUtf8(iso, getProp(c, v.As<v8::Object>(), "arkMsg")) : std::string{};
            });
    co_return ark.value_or("");
}

} // namespace CloverNT::Core::NtEngine
