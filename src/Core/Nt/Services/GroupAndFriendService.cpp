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

    [[nodiscard]] bool isDeletedMemberObj(v8::Isolate*                 isolate,
                                          const v8::Local<v8::Context> ctx,
                                          const v8::Local<v8::Object>  o) {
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

    [[nodiscard]] auto parseFriendSimpleInfo(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  o,
                                             const std::int32_t           catId,
                                             const std::string&           catName) -> Nt::FriendInfo {
        Nt::FriendInfo f{};
        f.uid          = toUtf8(isolate, getProp(ctx, o, "uid"));
        f.uin          = toInt64(ctx, getProp(ctx, o, "uin"));
        f.categoryId   = catId;
        f.categoryName = catName;

        if (const auto coreVal = getProp(ctx, o, "coreInfo"); !coreVal.IsEmpty() && coreVal->IsObject()) {
            const auto core = coreVal.As<v8::Object>();
            if (f.uid.empty()) {
                f.uid = toUtf8(isolate, getProp(ctx, core, "uid"));
            }
            if (f.uin <= 0) {
                f.uin = toInt64(ctx, getProp(ctx, core, "uin"));
            }
            f.nickname = toUtf8(isolate, getProp(ctx, core, "nick"));
            f.remark   = toUtf8(isolate, getProp(ctx, core, "remark"));
        }

        if (const auto baseVal = getProp(ctx, o, "baseInfo"); !baseVal.IsEmpty() && baseVal->IsObject()) {
            const auto base = baseVal.As<v8::Object>();
            f.signature     = toUtf8(isolate, getProp(ctx, base, "longNick"));
            f.qid           = toUtf8(isolate, getProp(ctx, base, "qid"));
            f.sex           = toInt32(ctx, getProp(ctx, base, "sex"));
            f.age           = toInt32(ctx, getProp(ctx, base, "age"));
            if (f.categoryId == 0) {
                f.categoryId = toInt32(ctx, getProp(ctx, base, "categoryId"), 0);
            }
        }

        if (f.uin <= 0 && !f.uid.empty()) {
            f.uin = resolveUinFromKernelSync(isolate, ctx, f.uid);
        }
        if (f.uin > 0) {
            f.avatarUrl = formatUserAvatarUrl(f.uin);
            if (!f.uid.empty()) {
                NtStore::instance().recordUidUin(f.uid, f.uin);
            }
        }
        return f;
    }

    void enrichMembersFromCachedProfilesSync(v8::Isolate*                       isolate,
                                             const v8::Local<v8::Context>       ctx,
                                             const std::int64_t                 groupId,
                                             std::vector<Nt::GroupMemberInfo>&  out) {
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
                    if (const auto baseVal = getProp(ctx, pObj, "baseInfo"); !baseVal.IsEmpty() && baseVal->IsObject()) {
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
                                                bool*                        outSawDeleted = nullptr)
            -> std::vector<Nt::GroupMemberInfo> {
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

    [[nodiscard]] auto uriEncodeComponent(const std::string_view input) -> std::string {
        static constexpr char kHex[] = "0123456789ABCDEF";
        std::string           out;
        out.reserve(input.size() * 3 / 2 + 8);
        for (const unsigned char c: input) {
            const bool unescaped = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                   c == '-' || c == '_' || c == '.' || c == '!' || c == '~' || c == '*' ||
                                   c == '\'' || c == '(' || c == ')';
            if (unescaped) {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('%');
                out.push_back(kHex[(c >> 4) & 0x0F]);
                out.push_back(kHex[c & 0x0F]);
            }
        }
        return out;
    }

    [[nodiscard]] auto requireUserUid(NtEngineServiceBackend& backend, const std::int64_t userUin)
            -> Async::Future<std::string> {
        if (userUin <= 0) {
            co_return unexpected(
                    makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
        }
        auto uid = co_await backend.resolveUid(userUin);
        if (!uid) {
            co_return unexpected(uid.error());
        }
        if (uid->empty()) {
            co_return unexpected(makeError(ErrorCategory::General,
                                           CommonErrorCode::NotFound,
                                           std::format("UID not found for user {}", userUin)));
        }
        co_return std::move(*uid);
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

    [[nodiscard]] auto stringBytesSpan(const std::string_view sv) noexcept -> std::span<const std::uint8_t> {
        return {reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size()};
    }

    struct ParsedGroupFlag {
        std::int64_t groupId{};
        std::string  seq;
        int          type{};
        bool         doubt{false};
        bool         valid{false};
    };

    [[nodiscard]] auto parseGroupRequestFlag(const std::string_view flag) -> ParsedGroupFlag {
        ParsedGroupFlag out{};
        if (!flag.starts_with("group:")) {
            return out;
        }
        const auto rest = flag.substr(6);
        const auto p1   = rest.find(':');
        if (p1 == std::string_view::npos) {
            return out;
        }
        const auto p2 = rest.find(':', p1 + 1);
        if (p2 == std::string_view::npos) {
            return out;
        }
        const auto gidSv = rest.substr(0, p1);
        if (std::from_chars(gidSv.data(), gidSv.data() + gidSv.size(), out.groupId).ec != std::errc{} ||
            out.groupId <= 0) {
            return out;
        }
        out.seq       = std::string{rest.substr(p1 + 1, p2 - (p1 + 1))};
        const auto p3 = rest.find(':', p2 + 1);
        const auto typeSv = p3 == std::string_view::npos ? rest.substr(p2 + 1) : rest.substr(p2 + 1, p3 - (p2 + 1));
        if (std::from_chars(typeSv.data(), typeSv.data() + typeSv.size(), out.type).ec != std::errc{} ||
            out.type <= 0 || out.seq.empty()) {
            return out;
        }
        if (p3 != std::string_view::npos) {
            const auto doubtSv = rest.substr(p3 + 1);
            out.doubt          = (doubtSv == "1" || doubtSv == "true");
        }
        out.valid = true;
        return out;
    }

    [[nodiscard]] auto parseJsonInt64(const nlohmann::json& j, const char* key) -> std::int64_t {
        if (!j.is_object() || !j.contains(key)) {
            return 0;
        }
        const auto& v = j[key];
        if (v.is_number_integer()) {
            return v.get<std::int64_t>();
        }
        if (v.is_string()) {
            const auto   s       = v.get<std::string>();
            std::int64_t parsed  = 0;
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
            if (ec == std::errc{} && ptr == s.data() + s.size()) {
                return parsed;
            }
        }
        return 0;
    }

    [[nodiscard]] auto parseHonorMemberJson(const nlohmann::json& item) -> std::optional<Nt::GroupHonorMember> {
        if (!item.is_object()) {
            return std::nullopt;
        }
        const auto uin = parseJsonInt64(item, "uin");
        if (uin <= 0) {
            return std::nullopt;
        }
        auto nick = item.value("nick", std::string{});
        if (nick.empty()) {
            nick = item.value("name", std::string{});
        }
        auto avatar = item.value("avatar", std::string{});
        if (avatar.empty()) {
            avatar = formatUserAvatarUrl(uin);
        }
        auto desc = item.value("desc", std::string{});
        if (desc.empty()) {
            desc = item.value("description", std::string{});
        }
        const auto dayCount = static_cast<std::int32_t>(
                parseJsonInt64(item, "day_count") != 0 ? parseJsonInt64(item, "day_count")
                                                       : parseJsonInt64(item, "dayCount"));
        return Nt::GroupHonorMember{
                .uin         = uin,
                .nickname    = std::move(nick),
                .avatarUrl   = std::move(avatar),
                .description = std::move(desc),
                .dayCount    = dayCount,
        };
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
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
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
                            const auto err = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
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

    const auto grpCode = std::to_string(groupId);
    auto       queryBatchCached = [&]() -> Async::Future<std::optional<Nt::GroupInfo>> {
        return callKernel<std::optional<Nt::GroupInfo>>(
                "GroupService",
                "batchQueryCachedGroupDetailInfo",
                [grpCode](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array codes = {grpCode};
                    const auto       req   = v8::Object::New(iso);
                    setProp(ctx, req, "groupCodes", makeV8StringArray(iso, ctx, codes));
                    args.emplace_back(req);
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> bv)
                        -> std::optional<Nt::GroupInfo> {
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
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto                 waitFut = NtEventRouter::instance().awaitGroupDetailChange(iso, ctx, groupId, 3000);
                v8::Local<v8::Value> args[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, 2 /* GroupInfoSource.kDataCard */)};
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
                            const auto err = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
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

auto NtEngineServiceBackend::searchGroupMembers(const std::int64_t groupId, std::string keyword)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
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
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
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
            [targetUid = *uid](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v)
                    -> Expected<int> {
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
                                                       const std::string        titleText) -> Async::Future<void> {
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
    return callKernelVoid(
            "GroupService",
            "setIdentityTitleInfo",
            [groupId, titleId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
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
    if (auto res = co_await callKernelVoid(
                "GroupService",
                "setHeader",
                [groupId, localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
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

auto NtEngineServiceBackend::getGroupAnnouncements(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto psKeyRes = co_await getPskey("qun.qq.com");
    if (!psKeyRes) {
        co_return unexpected(psKeyRes.error());
    }
    if (psKeyRes->empty()) {
        co_return unexpected(makeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "Empty qun.qq.com p_skey for group bulletin"));
    }

    co_return co_await NtSessionBridge::instance().runAsync<std::vector<Nt::GroupAnnouncementInfo>>(
            [groupId, psKey = std::move(*psKeyRes)](
                    v8::Isolate*                                                  iso,
                    const v8::Local<v8::Context>                                  ctx,
                    const Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitGroupAnnouncements(iso, ctx, groupId, 8000);

                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "startIndex", -1);
                setPropInt(ctx, req, "num", 20);
                setPropInt(ctx, req, "needInstructionsForJoinGroup", 1);
                setPropInt(ctx, req, "needPublisherInfo", 1);
                v8::Local<v8::Value> listArgs[4] = {
                        v8Str(iso, std::to_string(groupId)),
                        v8Str(iso, psKey),
                        v8Str(iso, ""),
                        req,
                };
                const auto res = callMethod(ctx, grpSvc, "getGroupBulletinList", listArgs);
                if (!res) {
                    NtEventRouter::instance().cancelGroupAnnouncements(groupId, res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, groupId, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                        const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getGroupBulletinList"); !ok) {
                                NtEventRouter::instance().cancelGroupAnnouncements(groupId, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<Nt::GroupAnnouncementInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [groupId, p](const std::string& errStr) mutable {
                            const auto err = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelGroupAnnouncements(groupId, err);
                            p.reject(err);
                        });
            });
}

auto NtEngineServiceBackend::sendGroupAnnouncement(const std::int64_t groupId,
                                                   std::string        content,
                                                   std::string        imageFile,
                                                   const bool         pinned) -> Async::Future<std::string> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto psKeyRes = co_await getPskey("qun.qq.com");
    if (!psKeyRes) {
        co_return unexpected(psKeyRes.error());
    }
    if (psKeyRes->empty()) {
        co_return unexpected(makeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "Empty qun.qq.com p_skey for group bulletin"));
    }
    const auto& psKey = *psKeyRes;

    std::string  picId;
    std::int32_t picW = 0;
    std::int32_t picH = 0;
    if (!imageFile.empty()) {
        auto resolved = resolveMediaResource(imageFile, "jpg");
        if (!resolved) {
            co_return unexpected(resolved.error());
        }
        const auto localPath = pathToUtf8(resolved->localPath);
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
        if (picId.empty()) {
            co_return unexpected(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "uploadGroupBulletinPic returned empty picInfo.id"));
        }
    }

    const auto encodedText = uriEncodeComponent(content);
    auto       pubRes      = co_await callKernelVoid(
            "GroupService",
            "publishGroupBulletin",
            [groupId, psKey, encodedText, pinned, picId = std::move(picId), picW, picH](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto info = v8::Object::New(iso);
                setPropStr(ctx, info, "text", encodedText);
                setPropStr(ctx, info, "oldFeedsId", "");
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
            });
    if (!pubRes) {
        co_return unexpected(pubRes.error());
    }

    if (auto feeds = co_await getGroupAnnouncements(groupId); feeds && !feeds->empty()) {
        const auto               selfUin = NtStore::instance().getSelfAccount().uin;
        const Nt::GroupAnnouncementInfo* best    = nullptr;
        for (const auto& f: *feeds) {
            if (selfUin > 0 && f.senderUin != 0 && f.senderUin != selfUin) {
                continue;
            }
            if (best == nullptr || f.publishTime > best->publishTime) {
                best = &f;
            }
        }
        if (best != nullptr && !best->noticeId.empty()) {
            co_return best->noticeId;
        }
        co_return (*feeds)[0].noticeId;
    }
    co_return std::string{};
}

auto NtEngineServiceBackend::deleteGroupAnnouncement(const std::int64_t groupId, std::string noticeId)
        -> Async::Future<void> {
    if (groupId <= 0 || noticeId.empty()) {
        throw std::runtime_error("Invalid groupId or noticeId for deleteGroupAnnouncement");
    }
    auto psKeyRes = co_await getPskey("qun.qq.com");
    if (!psKeyRes) {
        throw std::runtime_error(psKeyRes.error().message);
    }
    if (psKeyRes->empty()) {
        throw std::runtime_error("Empty qun.qq.com p_skey for deleteGroupAnnouncement");
    }
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "deleteGroupBulletin",
                [groupId, psKey = std::move(*psKeyRes), noticeId = std::move(noticeId)](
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
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }

    auto credsRes = co_await getWebCredentials("qun.qq.com");
    if (!credsRes) {
        co_return unexpected(credsRes.error());
    }

    const auto parseJsonInt64 = [](const nlohmann::json& obj, const char* key) -> std::int64_t {
        if (!obj.contains(key)) {
            return 0;
        }
        const auto& v = obj[key];
        if (v.is_number_integer()) {
            return v.get<std::int64_t>();
        }
        if (v.is_string()) {
            const auto&  s       = v.get_ref<const std::string&>();
            std::int64_t parsed  = 0;
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
            if (ec == std::errc{} && ptr == s.data() + s.size()) {
                return parsed;
            }
        }
        return 0;
    };

    std::vector<Nt::GroupEssenceMessage> items;
    const auto                           grpCode = std::to_string(groupId);

    for (std::int32_t pageStart = 0; pageStart < 20; ++pageStart) {
        const auto url = std::format(
                "https://qun.qq.com/cgi-bin/group_digest/digest_list?bkn={}&group_code={}&page_start={}&page_limit=50",
                credsRes->bkn,
                groupId,
                pageStart);
        auto jsonTextRes = co_await NtSessionBridge::instance().runAsync<std::string>(
                [url, cookies = credsRes->cookies](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                    static constexpr auto kFetchDigestSrc =
                            "(async function(url, cookies) {\n"
                            "  if (typeof globalThis.fetch !== 'function') throw new Error('globalThis.fetch unavailable');\n"
                            "  const res = await globalThis.fetch(url, { headers: { Cookie: cookies, 'X-CROSS-ORIGIN': 'fetch' } });\n"
                            "  if (!res.ok) throw new Error('HTTP ' + res.status);\n"
                            "  return await res.text();\n"
                            "})";
                    v8::Local<v8::Script> script;
                    v8::Local<v8::Value>  fnVal;
                    if (!v8::Script::Compile(ctx, v8Str(iso, kFetchDigestSrc)).ToLocal(&script) ||
                        !script->Run(ctx).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "Failed to compile digest_list helper"));
                        return;
                    }
                    v8::Local<v8::Value> args[2] = {v8Str(iso, url), v8Str(iso, cookies)};
                    v8::Local<v8::Value> promVal;
                    if (!fnVal.As<v8::Function>()->Call(ctx, ctx->Global(), 2, args).ToLocal(&promVal)) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to fetch digest_list"));
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            promVal,
                            [iso, p](const v8::Local<v8::Context>, const v8::Local<v8::Value> v) mutable {
                                p.resolve(toUtf8(iso, v));
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                });
        if (!jsonTextRes) {
            if (pageStart == 0) {
                co_return unexpected(jsonTextRes.error());
            }
            break;
        }
        const auto parsed = nlohmann::json::parse(*jsonTextRes, nullptr, false);
        if (!parsed.is_object()) {
            if (pageStart == 0) {
                co_return unexpected(makeError(
                        ErrorCategory::General, CommonErrorCode::ParseFailed, "Invalid JSON from digest_list"));
            }
            break;
        }
        if (const auto retcode = parsed.value("retcode", -1); retcode != 0) {
            if (pageStart == 0) {
                const auto msg = parsed.value("retmsg", std::string{});
                co_return unexpected(makeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               std::format("digest_list failed (retcode={}): {}", retcode, msg)));
            }
            break;
        }
        if (!parsed.contains("data") || !parsed["data"].is_object()) {
            break;
        }
        const auto& data  = parsed["data"];
        const bool  isEnd = data.value("is_end", true);
        if (!data.contains("msg_list") || !data["msg_list"].is_array() || data["msg_list"].empty()) {
            break;
        }
        for (const auto& item: data["msg_list"]) {
            if (!item.is_object()) {
                continue;
            }
            const auto  msgSeq = parseJsonInt64(item, "msg_seq");
            std::string summary;
            if (item.contains("msg_content") && item["msg_content"].is_array()) {
                for (const auto& segObj: item["msg_content"]) {
                    if (!segObj.is_object()) {
                        continue;
                    }
                    auto seg = segObj.value("text", std::string{});
                    if (seg.empty()) {
                        seg = segObj.value("face_text", std::string{});
                    }
                    if (seg.empty()) {
                        if (!segObj.value("image_url", std::string{}).empty()) {
                            seg = "[图片]";
                        } else if (const auto fn = segObj.value("file_name", std::string{}); !fn.empty()) {
                            seg = "[文件]" + fn;
                        } else {
                            seg = segObj.value("title", std::string{});
                        }
                    }
                    summary += seg;
                }
            }
            std::int32_t shortId = 0;
            std::string  msgId;
            if (msgSeq > 0) {
                if (const auto stored = NtStore::instance().lookupMessageBySeq(2, grpCode, msgSeq)) {
                    shortId = stored->messageId;
                    msgId   = stored->msgId;
                }
            }
            items.push_back(Nt::GroupEssenceMessage{
                    .groupId        = groupId,
                    .messageId      = shortId,
                    .msgId          = std::move(msgId),
                    .msgSeq         = msgSeq,
                    .msgRandom      = parseJsonInt64(item, "msg_random"),
                    .senderUin      = parseJsonInt64(item, "sender_uin"),
                    .senderName     = item.value("sender_nick", std::string{}),
                    .operatorUin    = parseJsonInt64(item, "add_digest_uin"),
                    .operatorName   = item.value("add_digest_nick", std::string{}),
                    .addTime        = parseJsonInt64(item, "add_digest_time"),
                    .contentSummary = std::move(summary),
            });
        }
        if (isEnd) {
            break;
        }
    }
    co_return items;
}

auto NtEngineServiceBackend::setGroupEssenceMessage(const std::int64_t groupId,
                                                    const std::int32_t messageId,
                                                    const bool         add) -> Async::Future<void> {
    if (groupId <= 0 || messageId <= 0) {
        throw std::runtime_error("Invalid groupId or messageId for setGroupEssenceMessage");
    }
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
    if (msgSeq == 0 && !add) {
        if (auto essList = co_await getGroupEssenceMessages(groupId); essList) {
            for (const auto& e: *essList) {
                if (e.messageId == messageId) {
                    msgSeq    = e.msgSeq;
                    msgRandom = e.msgRandom;
                    break;
                }
            }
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
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }

    std::vector<int> honorTypes;
    if (type.empty() || type == "all") {
        honorTypes = {1, 2, 3, 6, 7};
    } else if (type == "talkative") {
        honorTypes = {1};
    } else if (type == "performer") {
        honorTypes = {2};
    } else if (type == "legend") {
        honorTypes = {3};
    } else if (type == "strong_newbie") {
        honorTypes = {6};
    } else if (type == "emotion") {
        honorTypes = {7};
    } else {
        co_return unexpected(makeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Unknown group honor type: " + type));
    }

    auto credsRes = co_await getWebCredentials("qun.qq.com");
    if (!credsRes) {
        co_return unexpected(credsRes.error());
    }

    Nt::GroupHonorInfo info{};
    info.groupId = groupId;

    for (const int t: honorTypes) {
        const auto url = std::format("https://qun.qq.com/interactive/honorlist?gc={}&type={}", groupId, t);
        auto       jsonTextRes = co_await NtSessionBridge::instance().runAsync<std::string>(
                [url, cookies = credsRes->cookies](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                    static constexpr auto kFetchHonorSrc =
                            "(async function(url, cookies) {\n"
                            "  if (typeof globalThis.fetch !== 'function') throw new Error('globalThis.fetch unavailable');\n"
                            "  const res = await globalThis.fetch(url, { headers: { Cookie: cookies } });\n"
                            "  if (!res.ok) throw new Error('HTTP ' + res.status);\n"
                            "  const html = await res.text();\n"
                            "  const m = /window\\.__INITIAL_STATE__\\s*=\\s*(\\{[\\s\\S]*?\\});\\s*<\\/script>/.exec(html)\n"
                            "         || /__SSR_DATA__\\s*=\\s*(\\{[\\s\\S]*?\\});\\s*<\\/script>/.exec(html);\n"
                            "  return m ? m[1] : html;\n"
                            "})";
                    v8::Local<v8::Script> script;
                    v8::Local<v8::Value>  fnVal;
                    if (!v8::Script::Compile(ctx, v8Str(iso, kFetchHonorSrc)).ToLocal(&script) ||
                        !script->Run(ctx).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to compile honor helper"));
                        return;
                    }
                    v8::Local<v8::Value> args[2] = {v8Str(iso, url), v8Str(iso, cookies)};
                    v8::Local<v8::Value> promVal;
                    if (!fnVal.As<v8::Function>()->Call(ctx, ctx->Global(), 2, args).ToLocal(&promVal)) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to fetch honor list"));
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            promVal,
                            [iso, p](const v8::Local<v8::Context>, const v8::Local<v8::Value> v) mutable {
                                p.resolve(toUtf8(iso, v));
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                });
        if (!jsonTextRes) {
            co_return unexpected(jsonTextRes.error());
        }
        const auto parsed = nlohmann::json::parse(*jsonTextRes, nullptr, false);
        if (!parsed.is_object()) {
            continue;
        }
        const auto& data = (parsed.contains("data") && parsed["data"].is_object()) ? parsed["data"] : parsed;

        auto appendArray = [](const nlohmann::json& obj, const char* key, std::vector<Nt::GroupHonorMember>& dst) {
            if (!obj.contains(key) || !obj[key].is_array()) {
                return;
            }
            for (const auto& entry: obj[key]) {
                if (auto mem = parseHonorMemberJson(entry)) {
                    dst.push_back(std::move(*mem));
                }
            }
        };

        if (t == 1) {
            if (data.contains("current_talkative")) {
                if (auto cur = parseHonorMemberJson(data["current_talkative"])) {
                    info.currentTalkative = std::move(*cur);
                }
            }
            appendArray(data, "talkative_list", info.talkativeList);
        } else if (t == 2) {
            appendArray(data, "actor_list", info.performerList);
            if (info.performerList.empty()) {
                appendArray(data, "performer_list", info.performerList);
            }
        } else if (t == 3) {
            appendArray(data, "legend_list", info.legendList);
        } else if (t == 6) {
            appendArray(data, "strong_newbie_list", info.strongNewbieList);
        } else if (t == 7) {
            appendArray(data, "emotion_list", info.emotionList);
        }
    }

    co_return info;
}

auto NtEngineServiceBackend::groupSignIn(const std::int64_t groupId) -> Async::Future<void> {
    if (groupId <= 0) {
        throw std::runtime_error("Invalid groupId for groupSignIn");
    }
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await getSelfInfo();
        if (!selfRes || selfRes->uin <= 0) {
            throw std::runtime_error("Self UIN unavailable for groupSignIn");
        }
        self = *selfRes;
    }
    const auto env = Host::environment();
    if (auto res = co_await PacketFallback::groupSignIn0xeb7_1(self.uin, groupId, env.qqVersion); !res) {
        throw std::runtime_error(res.error().message);
    }
}

auto NtEngineServiceBackend::requestJoinGroup(const std::int64_t groupId, std::string comment) -> Async::Future<void> {
    if (groupId <= 0) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    return callKernelVoid("GroupService",
                          "reqToJoinGroup",
                          [groupId, comment = std::move(comment)](v8::Isolate*                       iso,
                                                                  const v8::Local<v8::Context>       ctx,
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
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto ark = co_await callKernel<std::string>(
            "GroupService",
            "getGroupRecommendContactArkJson",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? toUtf8(iso, getProp(c, v.As<v8::Object>(), "arkJson")) : std::string{};
            });
    if (!ark) {
        co_return unexpected(ark.error());
    }
    co_return std::move(*ark);
}

auto NtEngineServiceBackend::getGroupPendingRequests() -> Async::Future<std::vector<Nt::GroupRequestInfo>> {
    auto fetchScreen = [](const bool doubt) -> Async::Future<int> {
        return callKernel<int>(
                "GroupService",
                "getSingleScreenNotifiesV2",
                [doubt](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, doubt));
                    args.emplace_back(v8Str(iso, ""));
                    args.emplace_back(v8::Integer::New(iso, 50));
                    args.emplace_back(v8::Integer::New(iso, 0));
                },
                [doubt](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        const auto notifies = getProp(c, v.As<v8::Object>(), "notifies");
                        if (notifies->IsArray()) {
                            const auto arr = notifies.As<v8::Array>();
                            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                v8::Local<v8::Value> nv;
                                if (!arr->Get(c, i).ToLocal(&nv) || !nv->IsObject()) {
                                    continue;
                                }
                                const auto n      = nv.As<v8::Object>();
                                const auto seq    = toUtf8(iso, getProp(c, n, "seq"));
                                const int  type   = toInt32(c, getProp(c, n, "type"));
                                const int  status = toInt32(c, getProp(c, n, "status"));
                                if (type != 1 && type != 5 && type != 7 && type != 17) {
                                    continue;
                                }
                                std::int64_t groupId = 0;
                                std::string  groupName;
                                if (const auto grp = getProp(c, n, "group"); grp->IsObject()) {
                                    const auto gObj    = grp.As<v8::Object>();
                                    const auto grpCode = toUtf8(iso, getProp(c, gObj, "groupCode"));
                                    (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), groupId);
                                    groupName = toUtf8(iso, getProp(c, gObj, "groupName"));
                                }
                                std::string u1Uid, u1Nick, u2Uid, u2Nick, actUid;
                                if (const auto u1 = getProp(c, n, "user1"); u1->IsObject()) {
                                    u1Uid  = toUtf8(iso, getProp(c, u1.As<v8::Object>(), "uid"));
                                    u1Nick = toUtf8(iso, getProp(c, u1.As<v8::Object>(), "nickName"));
                                }
                                if (const auto u2 = getProp(c, n, "user2"); u2->IsObject()) {
                                    u2Uid  = toUtf8(iso, getProp(c, u2.As<v8::Object>(), "uid"));
                                    u2Nick = toUtf8(iso, getProp(c, u2.As<v8::Object>(), "nickName"));
                                }
                                if (const auto act = getProp(c, n, "actionUser"); act->IsObject()) {
                                    actUid = toUtf8(iso, getProp(c, act.As<v8::Object>(), "uid"));
                                }
                                auto ts = toInt64(c, getProp(c, n, "actionTime"), 0);
                                if (ts <= 0 && !seq.empty()) {
                                    if (std::int64_t seqVal = 0;
                                        std::from_chars(seq.data(), seq.data() + seq.size(), seqVal).ec == std::errc{} &&
                                        seqVal > 0) {
                                        ts = seqVal > 10'000'000'000'000LL ? (seqVal / 1'000'000LL)
                                           : seqVal > 10'000'000'000LL     ? (seqVal / 1'000LL)
                                                                           : seqVal;
                                    }
                                }
                                NtStore::instance().upsertGroupRequest(Nt::GroupRequestInfo{
                                        .flag          = std::format("group:{}:{}:{}:{}", groupId, seq, type, doubt ? 1 : 0),
                                        .seq           = seq,
                                        .groupId       = groupId,
                                        .groupName     = std::move(groupName),
                                        .subType       = type == 7 || type == 17 ? "add" : "invite",
                                        .initiatorUid  = u1Uid,
                                        .initiatorUin  = resolveUinFromKernelSync(iso, c, u1Uid),
                                        .initiatorName = std::move(u1Nick),
                                        .invitorUid    = u2Uid,
                                        .invitorUin    = resolveUinFromKernelSync(iso, c, u2Uid),
                                        .invitorName   = std::move(u2Nick),
                                        .actorUin      = resolveUinFromKernelSync(iso, c, actUid),
                                        .comment       = toUtf8(iso, getProp(c, n, "postscript")),
                                        .timestamp     = ts,
                                        .state         = status,
                                });
                            }
                        }
                    }
                    return 0;
                });
    };

    auto normalRes = co_await fetchScreen(false);
    if (!normalRes) {
        co_return unexpected(normalRes.error());
    }
    (void) co_await fetchScreen(true);

    std::vector<Nt::GroupRequestInfo> pending;
    std::vector<std::string>          missingUids;
    for (auto& r: NtStore::instance().listGroupRequests()) {
        if (r.state != 1) { // GroupNotifyMsgStatus.kUnhandle == 1
            continue;
        }
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
        if (r.invitorUin == 0 && !r.invitorUid.empty()) {
            missingUids.push_back(r.invitorUid);
        }
        pending.push_back(std::move(r));
    }

    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
            for (auto& r: pending) {
                bool changed = false;
                if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
                    if (const auto it = uinMap->find(r.initiatorUid); it != uinMap->end() && it->second > 0) {
                        r.initiatorUin = it->second;
                        changed        = true;
                    }
                }
                if (r.invitorUin == 0 && !r.invitorUid.empty()) {
                    if (const auto it = uinMap->find(r.invitorUid); it != uinMap->end() && it->second > 0) {
                        r.invitorUin = it->second;
                        changed      = true;
                    }
                }
                if (changed) {
                    NtStore::instance().upsertGroupRequest(r);
                }
            }
        }
    }
    co_return pending;
}

auto NtEngineServiceBackend::handleGroupRequest(const std::string flag, const bool approve, std::string reason)
        -> Async::Future<void> {
    const auto stored     = NtStore::instance().getGroupRequest(flag);
    const auto parsedFlag = parseGroupRequestFlag(flag);
    if (!stored && !parsedFlag.valid) {
        throw std::runtime_error("group request flag not found: " + flag);
    }

    const std::int64_t groupId    = stored ? stored->groupId : parsedFlag.groupId;
    const std::string  seq        = stored ? stored->seq : parsedFlag.seq;
    const int          notifyType = parsedFlag.valid ? parsedFlag.type
                                                     : (stored && stored->subType == "add" ? 7 : 5);
    const bool         doubt      = parsedFlag.valid ? parsedFlag.doubt : false;

    auto ok = co_await callKernelVoid("GroupService",
                                      "operateSysNotify",
                                      [groupId, seq, notifyType, doubt, approve, reason = std::move(reason)](
                                              v8::Isolate*                       iso,
                                              const v8::Local<v8::Context>       ctx,
                                              std::vector<v8::Local<v8::Value>>& args) {
                                          const auto targetMsg = v8::Object::New(iso);
                                          setPropStr(ctx, targetMsg, "seq", seq);
                                          setPropInt(ctx, targetMsg, "type", notifyType);
                                          setPropStr(ctx, targetMsg, "groupCode", std::to_string(groupId));
                                          setPropStr(ctx, targetMsg, "postscript", reason);
                                          setPropBool(ctx, targetMsg, "setBlackList", false);
                                          setPropStr(ctx, targetMsg, "operateData", "");
                                          setProp(ctx, targetMsg, "operateTransInfo", makeV8Uint8Array(iso, {}));

                                          const auto msg = v8::Object::New(iso);
                                          setPropInt(ctx, msg, "operateType", approve ? 1 : 2);
                                          setProp(ctx, msg, "targetMsg", targetMsg);
                                          setPropInt(ctx, msg, "operateSource", 2);

                                          args.emplace_back(v8::Boolean::New(iso, doubt));
                                          args.emplace_back(msg);
                                      });
    if (!ok) {
        throw std::runtime_error(ok.error().message);
    }
    if (stored) {
        auto updated  = *stored;
        updated.state = approve ? 2 : 3;
        NtStore::instance().upsertGroupRequest(std::move(updated));
    }
    co_return;
}

auto NtEngineServiceBackend::getFriendList(const bool forceRefresh) -> Async::Future<std::vector<Nt::FriendInfo>> {
    auto listRes = co_await callKernel<std::vector<Nt::FriendInfo>>(
            "BuddyService",
            "getBuddyListV2",
            [forceRefresh](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, "CloverCore"));
                args.emplace_back(v8::Boolean::New(iso, forceRefresh));
                args.emplace_back(v8::Integer::New(iso, 0));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::FriendInfo> out;
                if (!v->IsObject()) {
                    return out;
                }
                const auto catsVal = getProp(c, v.As<v8::Object>(), "data");
                if (!catsVal->IsArray()) {
                    return out;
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
                    if (!cats->Get(c, ci).ToLocal(&cv) || !cv->IsObject()) {
                        continue;
                    }
                    const auto co      = cv.As<v8::Object>();
                    const auto catId   = toInt32(c, getProp(c, co, "categoryId"));
                    const auto catName = toUtf8(iso, getProp(c, co, "categroyName"));
                    if (const auto buddyUids = getProp(c, co, "buddyUids"); buddyUids->IsArray()) {
                        const auto uArr = buddyUids.As<v8::Array>();
                        for (std::uint32_t ui = 0; ui < uArr->Length(); ++ui) {
                            v8::Local<v8::Value> uv;
                            if (uArr->Get(c, ui).ToLocal(&uv) && uv->IsString()) {
                                if (auto u = toUtf8(iso, uv); !u.empty()) {
                                    allUids.push_back(u);
                                    uidEntries.push_back(
                                            PendingUidEntry{.uid = std::move(u), .catId = catId, .catName = catName});
                                }
                            }
                        }
                    }
                }

                if (!allUids.empty()) {
                    v8::Local<v8::Value> profileMap;
                    if (const auto profSvc = NtSessionBridge::instance().getService(iso, c, "getProfileService");
                        !profSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[2] = {
                                v8Str(iso, "CloverCore"),
                                makeV8StringArray(iso, c, allUids),
                        };
                        if (auto pm = callMethod(c, profSvc, "getCoreAndBaseInfo", pArgs); pm && !pm->IsEmpty()) {
                            profileMap = *pm;
                        }
                    }
                    out.reserve(uidEntries.size());
                    for (const auto& entry: uidEntries) {
                        if (!profileMap.IsEmpty()) {
                            if (const auto profVal = lookupV8MapOrObject(iso, c, profileMap, entry.uid);
                                !profVal.IsEmpty() && profVal->IsObject()) {
                                out.push_back(parseFriendSimpleInfo(
                                        iso, c, profVal.As<v8::Object>(), entry.catId, entry.catName));
                                continue;
                            }
                        }
                        const auto uin = resolveUinFromKernelSync(iso, c, entry.uid);
                        out.push_back(Nt::FriendInfo{
                                .uin          = uin,
                                .uid          = entry.uid,
                                .categoryId   = entry.catId,
                                .categoryName = entry.catName,
                                .avatarUrl    = uin > 0 ? formatUserAvatarUrl(uin) : std::string{},
                        });
                    }
                }
                return out;
            });
    if (!listRes) {
        co_return unexpected(listRes.error());
    }

    auto                     friends = std::move(*listRes);
    std::vector<std::string> missingUids;
    for (const auto& f: friends) {
        if (f.uin <= 0 && !f.uid.empty()) {
            missingUids.push_back(f.uid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
            for (auto& f: friends) {
                if (f.uin <= 0 && !f.uid.empty()) {
                    if (const auto it = uinMap->find(f.uid); it != uinMap->end() && it->second > 0) {
                        f.uin       = it->second;
                        f.avatarUrl = formatUserAvatarUrl(f.uin);
                    }
                }
            }
        }
    }
    co_return friends;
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
                if (!v->IsObject()) {
                    return out;
                }
                const auto catsVal = getProp(c, v.As<v8::Object>(), "data");
                if (catsVal->IsArray()) {
                    const auto cats = catsVal.As<v8::Array>();
                    out.reserve(cats->Length());
                    for (std::uint32_t i = 0; i < cats->Length(); ++i) {
                        v8::Local<v8::Value> cv;
                        if (!cats->Get(c, i).ToLocal(&cv) || !cv->IsObject()) {
                            continue;
                        }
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
    if (userUin <= 0) {
        co_return false;
    }
    auto uid = co_await resolveUid(userUin);
    if (!uid) {
        co_return unexpected(uid.error());
    }
    if (uid->empty()) {
        co_return false;
    }
    auto res = co_await callKernel<bool>(
            "BuddyService",
            "isBuddy",
            [targetUid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, targetUid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                return toBool(iso, val, false);
            },
            false);
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return *res;
}

auto NtEngineServiceBackend::setFriendRemark(const std::int64_t userUin, std::string remark) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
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
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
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
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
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
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid(
                "BuddyService",
                "SetSpecialCare",
                [targetUid = *uid, enable](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto setting = v8::Object::New(iso);
                    setPropBool(ctx, setting, "isOn", enable);
                    setPropBool(ctx, setting, "isRingOn", enable);
                    setPropBool(ctx, setting, "isZoneOn", enable);
                    args.emplace_back(v8Str(iso, targetUid));
                    args.emplace_back(setting);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setFriendMsgNotify(const std::int64_t userUin, const bool enable) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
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
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "delBuddy",
                                         [targetUid = *uid, block](v8::Isolate*                       iso,
                                                                   const v8::Local<v8::Context>       ctx,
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
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid(
                "ProfileLikeService",
                "setBuddyProfileLike",
                [targetUid = *uid, times](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    bool isFriend = false;
                    if (const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                        !buddySvc.IsEmpty()) {
                        v8::Local<v8::Value> bArgs[1] = {v8Str(iso, targetUid)};
                        if (const auto br = callMethod(ctx, buddySvc, "isBuddy", bArgs); br && (*br)->IsBoolean()) {
                            isFriend = (*br)->BooleanValue(iso);
                        }
                    }
                    const auto info = v8::Object::New(iso);
                    setPropStr(ctx, info, "friendUid", targetUid);
                    setPropInt(ctx, info, "sourceId", isFriend ? 71 : 20);
                    setPropInt(ctx, info, "doLikeCount", times > 0 ? times : 1);
                    setPropInt(ctx, info, "doLikeTollCount", 0);
                    args.emplace_back(info);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::isFriendBlacklisted(const std::int64_t userUin) -> Async::Future<bool> {
    if (userUin <= 0) {
        co_return false;
    }
    auto uid = co_await resolveUid(userUin);
    if (!uid) {
        co_return unexpected(uid.error());
    }
    if (uid->empty()) {
        co_return false;
    }
    const auto res = co_await callKernel<bool>(
            "BuddyService",
            "isBlocked",
            [uid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, uid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                return toBool(iso, val, false);
            },
            false);
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return *res;
}

auto NtEngineServiceBackend::setFriendBlock(const std::int64_t userUin, const bool block) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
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
    if (userUin <= 0) {
        throw std::runtime_error("Invalid userUin for requestAddFriend");
    }
    std::string uid;
    if (auto resolved = co_await resolveUid(userUin); resolved && !resolved->empty()) {
        uid = std::move(*resolved);
    }
    const auto uinStr = std::to_string(userUin);
    const int  catId  = categoryId >= 0 ? categoryId : 0;

    int addFriendSetting = 1; // 1 = NeedVerify default
    if (auto settingRes = co_await callKernel<int>(
                "AddBuddyService",
                "getBuddySetting",
                [uinStr, uid](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto targetInfo = v8::Object::New(iso);
                    setPropStr(ctx, targetInfo, "uin", uinStr);
                    if (!uid.empty()) {
                        setPropStr(ctx, targetInfo, "uid", uid);
                    }
                    const auto req = v8::Object::New(iso);
                    setProp(ctx, req, "targetInfo", targetInfo);
                    setPropInt(ctx, req, "sourceId", 1);
                    setPropInt(ctx, req, "sourceSubId", 3);
                    setPropInt(ctx, req, "version", 1);
                    args.emplace_back(v8Str(iso, "CloverCore"));
                    args.emplace_back(req);
                    args.emplace_back(makeV8Uint8Array(iso, {}));
                },
                [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        if (const auto rsp = getProp(c, v.As<v8::Object>(), "rsp"); rsp->IsObject()) {
                            return toInt32(c, getProp(c, rsp.As<v8::Object>(), "querySetting"), 1);
                        }
                    }
                    return 1;
                });
        settingRes) {
        addFriendSetting = *settingRes;
    }

    auto addRes = co_await callKernel<int>(
            "AddBuddyService",
            "addBuddy",
            [uinStr, uid, addFriendSetting, message, remark, catId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto targetInfo = v8::Object::New(iso);
                setPropStr(ctx, targetInfo, "uin", uinStr);
                if (!uid.empty()) {
                    setPropStr(ctx, targetInfo, "uid", uid);
                }
                const auto req = v8::Object::New(iso);
                setProp(ctx, req, "targetInfo", targetInfo);
                setPropInt(ctx, req, "addFriendSetting", addFriendSetting);
                setPropInt(ctx, req, "myAllowFlag", 1);
                setPropStr(ctx, req, "answer", message);
                setPropInt(ctx, req, "sourceId", 1);
                setPropInt(ctx, req, "sourceSubId", 3);
                setProp(ctx, req, "name", makeV8Uint8Array(iso, stringBytesSpan(uinStr)));
                setProp(ctx, req, "name1", makeV8Uint8Array(iso, stringBytesSpan(uinStr)));
                setPropBool(ctx, req, "isContactFriend", false);
                setProp(ctx, req, "remark", makeV8Uint8Array(iso, stringBytesSpan(remark)));
                setPropInt(ctx, req, "showMyCard", 1);
                setPropInt(ctx, req, "myFriendGroupId", catId);
                args.emplace_back(v8Str(iso, "1-3"));
                args.emplace_back(req);
                args.emplace_back(makeV8Uint8Array(iso, {}));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) -> Expected<int> {
                if (v->IsObject()) {
                    if (const auto rspVal = getProp(c, v.As<v8::Object>(), "rsp"); rspVal->IsObject()) {
                        const auto rspObj = rspVal.As<v8::Object>();
                        if (const auto r = toInt32(c, getProp(c, rspObj, "result"), 0); r != 0) {
                            const auto msg = toUtf8(iso, getProp(c, rspObj, "errorString"));
                            return unexpected(makeError(
                                    ErrorCategory::General,
                                    CommonErrorCode::OperationFailed,
                                    std::format("addBuddy failed (rsp.result={}): {}", r, msg)));
                        }
                    }
                }
                return 0;
            });
    if (addRes) {
        co_return;
    }

    if (addRes.error().code != static_cast<std::int32_t>(CommonErrorCode::InvalidState)) {
        throw std::runtime_error(addRes.error().message);
    }

    if (auto r = co_await callKernelVoid(
                "BuddyService",
                "reqToAddFriends",
                [uinStr,
                 uid = std::move(uid),
                 addFriendSetting,
                 message = std::move(message),
                 remark  = std::move(remark),
                 catId](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto reqInfo = v8::Object::New(iso);
                    setPropStr(ctx, reqInfo, "buddyUid", uid);
                    setPropStr(ctx, reqInfo, "buddyUin", uinStr);
                    setPropStr(ctx, reqInfo, "phoneNumber", "");
                    setPropInt(ctx, reqInfo, "addFriendSetting", addFriendSetting);
                    setPropStr(ctx, reqInfo, "answer", message);
                    setPropStr(ctx, reqInfo, "verifyInfo", message);
                    setPropStr(ctx, reqInfo, "remark", remark);
                    setPropInt(ctx, reqInfo, "defaultCatgory", catId);
                    setPropInt(ctx, reqInfo, "sourceID", 1);
                    setPropInt(ctx, reqInfo, "sourceSubID", 3);
                    setPropBool(ctx, reqInfo, "qzoneNotWatch", false);
                    setPropBool(ctx, reqInfo, "qzoneNotWatched", false);
                    setPropBool(ctx, reqInfo, "onlyChat", false);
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
                const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                if (buddySvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "BuddyService unavailable"));
                    return;
                }
                auto       waitFut = NtEventRouter::instance().awaitBuddyReqChange(iso, ctx, 3000);
                const auto res     = callMethod(ctx, buddySvc, "getBuddyReq");
                if (!res) {
                    NtEventRouter::instance().cancelBuddyReqChange(res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                               const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getBuddyReq"); !ok) {
                                NtEventRouter::instance().cancelBuddyReqChange(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<Nt::FriendRequestInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.resolve(NtStore::instance().listPendingFriendRequests());
                                }
                            });
                        },
                        [p](const std::string& errStr) mutable {
                            const auto err = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelBuddyReqChange(err);
                            p.reject(err);
                        });
            });
    if (!fetched) {
        co_return unexpected(fetched.error());
    }
    auto                     list = std::move(*fetched);
    std::vector<std::string> missingUids;
    for (const auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
            for (auto& r: list) {
                if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
                    if (const auto it = uinMap->find(r.initiatorUid); it != uinMap->end() && it->second > 0) {
                        r.initiatorUin = it->second;
                        NtStore::instance().upsertFriendRequest(r, true);
                    }
                }
            }
        }
    }
    co_return list;
}

auto NtEngineServiceBackend::handleFriendRequest(std::string flag, const bool approve, std::string remark)
        -> Async::Future<void> {
    if (flag.starts_with("doubt:")) {
        auto res = approve ? co_await approveDoubtFriendRequest(std::move(flag), std::move(remark))
                           : co_await deleteDoubtFriendRequest(std::move(flag));
        if (!res) {
            throw std::runtime_error(res.error().message);
        }
        co_return;
    }

    std::string  friendUid;
    std::int64_t reqTime = 0;
    if (const auto stored = NtStore::instance().getFriendRequest(flag)) {
        friendUid = stored->initiatorUid;
        reqTime   = stored->timestamp;
    } else if (flag.starts_with("friend:")) {
        const std::string_view rest = std::string_view{flag}.substr(7);
        if (const auto sep = rest.rfind(':'); sep != std::string_view::npos) {
            friendUid            = std::string{rest.substr(0, sep)};
            const auto reqTimeSv = rest.substr(sep + 1);
            (void) std::from_chars(reqTimeSv.data(), reqTimeSv.data() + reqTimeSv.size(), reqTime);
        }
    }
    if (friendUid.empty()) {
        throw std::runtime_error("friend request flag not found: " + flag);
    }

    auto ok = co_await callKernelVoid(
            "BuddyService",
            "approvalFriendRequest",
            [friendUid, reqTime, approve, remark](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto arg = v8::Object::New(iso);
                setPropStr(ctx, arg, "friendUid", friendUid);
                setPropStr(ctx, arg, "reqTime", std::to_string(reqTime));
                setPropBool(ctx, arg, "accept", approve);
                if (!approve && !remark.empty()) {
                    setPropStr(ctx, arg, "refuseMsg", remark);
                }
                args.emplace_back(arg);
            });
    if (!ok) {
        throw std::runtime_error(ok.error().message);
    }
    NtStore::instance().removeFriendRequest(flag);

    if (approve && !remark.empty()) {
        if (auto remRes = co_await callKernelVoid(
                    "BuddyService",
                    "setBuddyRemark",
                    [friendUid, remark = std::move(remark)](
                            v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                        const auto rp = v8::Object::New(iso);
                        setPropStr(ctx, rp, "uid", friendUid);
                        setPropStr(ctx, rp, "remark", remark);
                        args.emplace_back(rp);
                    });
            !remRes) {
            throw std::runtime_error(remRes.error().message);
        }
    }
    co_return;
}

auto NtEngineServiceBackend::getDoubtFriendRequests(const std::int32_t count)
        -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    const auto reqId  = std::to_string(nowEpochMillis());
    const int  reqNum = count > 0 ? count : 20;

    auto fetched = co_await NtSessionBridge::instance().runAsync<std::vector<Nt::FriendRequestInfo>>(
            [reqId, reqNum](v8::Isolate*                                              iso,
                            const v8::Local<v8::Context>                              ctx,
                            const Async::Promise<std::vector<Nt::FriendRequestInfo>>& p) {
                const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                if (buddySvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "BuddyService unavailable"));
                    return;
                }
                auto                 waitFut = NtEventRouter::instance().awaitDoubtBuddyReqChange(iso, ctx, reqId, 5000);
                v8::Local<v8::Value> args[3] = {
                        v8Str(iso, reqId),
                        v8::Integer::New(iso, reqNum),
                        v8Str(iso, ""),
                };
                const auto res = callMethod(ctx, buddySvc, "getDoubtBuddyReq", args);
                if (!res) {
                    NtEventRouter::instance().cancelDoubtBuddyReqChange(reqId, res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, reqId, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                      const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getDoubtBuddyReq"); !ok) {
                                NtEventRouter::instance().cancelDoubtBuddyReqChange(reqId, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<Nt::FriendRequestInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.resolve(NtStore::instance().listDoubtFriendRequests());
                                }
                            });
                        },
                        [reqId, p](const std::string& errStr) mutable {
                            const auto err = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelDoubtBuddyReqChange(reqId, err);
                            p.reject(err);
                        });
            });
    if (!fetched) {
        co_return unexpected(fetched.error());
    }

    auto                     list = std::move(*fetched);
    std::vector<std::string> missingUids;
    for (const auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
            for (auto& r: list) {
                if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
                    if (const auto it = uinMap->find(r.initiatorUid); it != uinMap->end() && it->second > 0) {
                        r.initiatorUin   = it->second;
                        const auto gCode = NtStore::instance().getDoubtFriendGroupCode(r.initiatorUid);
                        NtStore::instance().upsertDoubtFriendRequest(r, gCode);
                    }
                }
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
        throw std::runtime_error("empty doubt request uid");
    }
    auto groupCode = NtStore::instance().getDoubtFriendGroupCode(uid);
    if (groupCode == "0") {
        groupCode.clear();
    }
    if (auto res = co_await callKernelVoid(
                "BuddyService",
                "approvalDoubtBuddyReq",
                [uid, groupCode = std::move(groupCode), remark = std::move(remark)](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, uid));
                    args.emplace_back(v8Str(iso, groupCode));
                    args.emplace_back(v8Str(iso, remark));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().removeDoubtFriendRequest(uid);
    co_return;
}

auto NtEngineServiceBackend::deleteDoubtFriendRequest(std::string flagOrUid) -> Async::Future<void> {
    std::string uid = std::move(flagOrUid);
    if (uid.starts_with("doubt:")) {
        const auto p1 = uid.find(':', 6);
        uid           = p1 != std::string::npos ? uid.substr(6, p1 - 6) : uid.substr(6);
    }
    if (uid.empty()) {
        throw std::runtime_error("empty doubt request uid");
    }
    if (auto res = co_await callKernelVoid(
                "BuddyService",
                "delDoubtBuddyReq",
                [uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, uid));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().removeDoubtFriendRequest(uid);
    co_return;
}

auto NtEngineServiceBackend::getFriendShareCardArkJson(const std::int64_t userUin) -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    auto ark = co_await callKernel<std::string>(
            "BuddyService",
            "getBuddyRecommendContactArkJson",
            [userUin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(userUin)));
                args.emplace_back(v8Str(iso, ""));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? toUtf8(iso, getProp(c, v.As<v8::Object>(), "arkMsg")) : std::string{};
            });
    if (!ark) {
        co_return unexpected(ark.error());
    }
    co_return std::move(*ark);
}

} // namespace CloverNT::Core::NtEngine
