#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] auto ComputeQqLevel(const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> qqLevelObj)
            -> std::int32_t {
        const auto star    = ToInt32(ctx, GetProperty(ctx, qqLevelObj, "starNum"));
        const auto moon    = ToInt32(ctx, GetProperty(ctx, qqLevelObj, "moonNum"));
        const auto sun     = ToInt32(ctx, GetProperty(ctx, qqLevelObj, "sunNum"));
        const auto crown   = ToInt32(ctx, GetProperty(ctx, qqLevelObj, "crownNum"));
        const auto penguin = ToInt32(ctx, GetProperty(ctx, qqLevelObj, "penguinNum"));
        return star + moon * 4 + sun * 16 + crown * 64 + penguin * 256;
    }

    [[nodiscard]] bool
    QueryIsBuddySync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string& uid) {
        if (uid.empty()) {
            return false;
        }
        const auto buddySvc = NtSessionBridge::instance().getService(isolate, ctx, "getBuddyService");
        if (buddySvc.IsEmpty()) {
            return false;
        }
        v8::Local<v8::Value> args[1] = {V8Str(isolate, uid)};
        if (const auto res = CallMethod(ctx, buddySvc, "isBuddy", args); res && (*res)->IsBoolean()) {
            return (*res)->BooleanValue(isolate);
        }
        return false;
    }

    [[nodiscard]] auto ParseUserSimpleInfo(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Object>  simpleObj) -> UserProfile {
        UserProfile prof{};
        prof.uid = ToUtf8(isolate, GetProperty(ctx, simpleObj, "uid"));
        prof.uin = ToInt64(ctx, GetProperty(ctx, simpleObj, "uin"));

        if (const auto coreVal = GetProperty(ctx, simpleObj, "coreInfo"); !coreVal.IsEmpty() && coreVal->IsObject()) {
            const auto core = coreVal.As<v8::Object>();
            if (prof.uid.empty()) {
                prof.uid = ToUtf8(isolate, GetProperty(ctx, core, "uid"));
            }
            if (prof.uin <= 0) {
                prof.uin = ToInt64(ctx, GetProperty(ctx, core, "uin"));
            }
            prof.nickname = ToUtf8(isolate, GetProperty(ctx, core, "nick"));
            prof.remark   = ToUtf8(isolate, GetProperty(ctx, core, "remark"));
        }

        if (const auto baseVal = GetProperty(ctx, simpleObj, "baseInfo"); !baseVal.IsEmpty() && baseVal->IsObject()) {
            const auto base    = baseVal.As<v8::Object>();
            prof.qid           = ToUtf8(isolate, GetProperty(ctx, base, "qid"));
            prof.signature     = ToUtf8(isolate, GetProperty(ctx, base, "longNick"));
            prof.sex           = ToInt32(ctx, GetProperty(ctx, base, "sex"));
            prof.age           = ToInt32(ctx, GetProperty(ctx, base, "age"));
            prof.birthdayYear  = ToInt32(ctx, GetProperty(ctx, base, "birthday_year"));
            prof.birthdayMonth = ToInt32(ctx, GetProperty(ctx, base, "birthday_month"));
            prof.birthdayDay   = ToInt32(ctx, GetProperty(ctx, base, "birthday_day"));
        }

        if (const auto vasVal = GetProperty(ctx, simpleObj, "vasInfo"); !vasVal.IsEmpty() && vasVal->IsObject()) {
            const auto vObj = vasVal.As<v8::Object>();
            prof.isVip      = ToBool(isolate, GetProperty(ctx, vObj, "vipFlag"), false) ||
                              ToBool(isolate, GetProperty(ctx, vObj, "yearVipFlag"), false) ||
                              ToBool(isolate, GetProperty(ctx, vObj, "svipFlag"), false);
        }

        return prof;
    }

    void EnrichVasAndBuddySync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, UserProfile& prof) {
        if (!prof.uid.empty()) {
            prof.isBuddy = QueryIsBuddySync(isolate, ctx, prof.uid);
            if (!prof.isVip) {
                if (const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
                    !profSvc.IsEmpty()) {
                    const std::array     uids     = {prof.uid};
                    v8::Local<v8::Value> vArgs[2] = {V8Str(isolate, "CloverCore"),
                                                     MakeV8StringArray(isolate, ctx, uids)};
                    if (const auto vasMap = CallMethod(ctx, profSvc, "getVasInfo", vArgs); vasMap) {
                        if (const auto got = LookupV8MapOrObject(isolate, ctx, *vasMap, prof.uid);
                            !got.IsEmpty() && got->IsObject()) {
                            const auto vObj = got.As<v8::Object>();
                            prof.isVip      = ToBool(isolate, GetProperty(ctx, vObj, "vipFlag"), false) ||
                                              ToBool(isolate, GetProperty(ctx, vObj, "yearVipFlag"), false) ||
                                              ToBool(isolate, GetProperty(ctx, vObj, "svipFlag"), false);
                        }
                    }
                }
            }
        }
        if (prof.uin <= 0 && !prof.uid.empty()) {
            prof.uin = ResolveUinFromKernelSync(isolate, ctx, prof.uid);
        }
        if (prof.uin > 0) {
            prof.avatarUrl = FormatUserAvatarUrl(prof.uin);
            if (!prof.uid.empty()) {
                NtStore::instance().recordUidUin(prof.uid, prof.uin);
            }
        }
    }

    [[nodiscard]] auto ParseUserDetailInfo(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Object>  detailObj) -> std::optional<UserProfile> {
        const auto simpleVal = GetProperty(ctx, detailObj, "simpleInfo");
        if (simpleVal.IsEmpty() || !simpleVal->IsObject()) {
            return std::nullopt;
        }
        auto prof = ParseUserSimpleInfo(isolate, ctx, simpleVal.As<v8::Object>());
        if (prof.uid.empty()) {
            prof.uid = ToUtf8(isolate, GetProperty(ctx, detailObj, "uid"));
        }
        if (prof.uin <= 0) {
            prof.uin = ToInt64(ctx, GetProperty(ctx, detailObj, "uin"));
        }

        if (const auto extVal = GetProperty(ctx, detailObj, "commonExt"); !extVal.IsEmpty() && extVal->IsObject()) {
            const auto ext    = extVal.As<v8::Object>();
            prof.country      = ToUtf8(isolate, GetProperty(ctx, ext, "country"));
            prof.province     = ToUtf8(isolate, GetProperty(ctx, ext, "province"));
            prof.city         = ToUtf8(isolate, GetProperty(ctx, ext, "city"));
            prof.registerTime = ToInt64(ctx, GetProperty(ctx, ext, "regTime"));
            if (const auto lvlVal = GetProperty(ctx, ext, "qqLevel"); !lvlVal.IsEmpty() && lvlVal->IsObject()) {
                prof.level = ComputeQqLevel(ctx, lvlVal.As<v8::Object>());
            }
        }

        EnrichVasAndBuddySync(isolate, ctx, prof);
        if (prof.uid.empty() && prof.uin <= 0) {
            return std::nullopt;
        }
        return prof;
    }

    [[nodiscard]] auto ExtractUinFromUserDetailObj(const v8::Local<v8::Context> ctx,
                                                   const v8::Local<v8::Object>  detailObj) -> std::int64_t {
        auto uin = ToInt64(ctx, GetProperty(ctx, detailObj, "uin"), 0);
        if (uin > 0) {
            return uin;
        }
        if (const auto simpleVal = GetProperty(ctx, detailObj, "simpleInfo");
            !simpleVal.IsEmpty() && simpleVal->IsObject()) {
            const auto simpleObj = simpleVal.As<v8::Object>();
            uin                  = ToInt64(ctx, GetProperty(ctx, simpleObj, "uin"), 0);
            if (uin > 0) {
                return uin;
            }
            if (const auto coreVal = GetProperty(ctx, simpleObj, "coreInfo");
                !coreVal.IsEmpty() && coreVal->IsObject()) {
                uin = ToInt64(ctx, GetProperty(ctx, coreVal.As<v8::Object>(), "uin"), 0);
            }
        }
        return uin;
    }

    [[nodiscard]] auto ReadUserFromDetailEnvelope(v8::Isolate*                 isolate,
                                                  const v8::Local<v8::Context> ctx,
                                                  const v8::Local<v8::Value>   envelopeVal,
                                                  const std::string&           uid) -> std::optional<UserProfile> {
        if (envelopeVal.IsEmpty() || !envelopeVal->IsObject()) {
            return std::nullopt;
        }
        const auto o = envelopeVal.As<v8::Object>();
        if (const auto detailMap = GetProperty(ctx, o, "detail"); !detailMap.IsEmpty()) {
            if (const auto got = LookupV8MapOrObject(isolate, ctx, detailMap, uid); !got.IsEmpty() && got->IsObject()) {
                return ParseUserDetailInfo(isolate, ctx, got.As<v8::Object>());
            }
        }
        return std::nullopt;
    }
} // namespace

auto UserService::getProfile(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<UserProfile>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    if (auto uid = co_await resolveUid(userUin); uid && !uid->empty()) {
        auto prof = co_await getProfileByUid(*uid, forceRefresh);
        if (prof && *prof) {
            if ((*prof)->uin <= 0) {
                (*prof)->uin       = userUin;
                (*prof)->avatarUrl = FormatUserAvatarUrl(userUin);
            }
            co_return std::move(*prof);
        }
        if (!prof && !forceRefresh) {
            co_return Unexpected(prof.error());
        }
    }

    auto detailByUin = co_await CallKernel<std::optional<UserProfile>>(
            "ProfileService",
            "getUserDetailInfoByUin",
            [userUin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(userUin)));
            },
            [userUin](v8::Isolate*                 iso,
                      const v8::Local<v8::Context> c,
                      const v8::Local<v8::Value>   v) -> std::optional<UserProfile> {
                if (!v->IsObject()) {
                    return std::nullopt;
                }
                const auto detailVal = GetProperty(c, v.As<v8::Object>(), "detail");
                if (detailVal.IsEmpty() || !detailVal->IsObject()) {
                    return std::nullopt;
                }
                auto parsed = ParseUserDetailInfo(iso, c, detailVal.As<v8::Object>());
                if (parsed) {
                    if (parsed->uin <= 0) {
                        parsed->uin       = userUin;
                        parsed->avatarUrl = FormatUserAvatarUrl(userUin);
                    }
                    if (!parsed->uid.empty()) {
                        NtStore::instance().recordUidUin(parsed->uid, userUin);
                    }
                }
                return parsed;
            });
    if (!detailByUin) {
        co_return Unexpected(detailByUin.error());
    }
    co_return std::move(*detailByUin);
}

auto UserService::getProfileByUid(std::string uid, const bool forceRefresh) const
        -> Async::Future<std::optional<UserProfile>> {
    if (uid.empty()) {
        co_return std::nullopt;
    }

    auto fetchFromSource = [&](const int source) -> Async::Future<std::optional<UserProfile>> {
        return CallKernel<std::optional<UserProfile>>(
                "ProfileService",
                "fetchUserDetailInfo",
                [uid,
                 source](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array uidItems = {uid};
                    const auto       bizArr   = v8::Array::New(iso, 1);
                    (void) bizArr->Set(ctx, 0, v8::Integer::New(iso, 0));
                    args.emplace_back(V8Str(iso, "CloverCore"));
                    args.emplace_back(MakeV8StringArray(iso, ctx, uidItems));
                    args.emplace_back(v8::Integer::New(iso, source));
                    args.emplace_back(bizArr);
                },
                [uid](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    return ReadUserFromDetailEnvelope(iso, c, v, uid);
                });
    };

    if (!forceRefresh) {
        if (auto dbRes = co_await fetchFromSource(0 /* Source.kDB */); dbRes && *dbRes && !(*dbRes)->nickname.empty()) {
            co_return std::move(*dbRes);
        }
    }

    auto srvRes = co_await fetchFromSource(1 /* Source.kServer */);
    if (!srvRes) {
        co_return Unexpected(srvRes.error());
    }
    co_return std::move(*srvRes);
}

auto UserService::resolveUid(const std::int64_t userUin) const -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return std::string{};
    }
    if (auto cached = NtStore::instance().getUid(userUin); !cached.empty()) {
        co_return cached;
    }
    auto batch = co_await resolveUids({userUin});
    if (!batch) {
        co_return Unexpected(batch.error());
    }
    if (const auto it = batch->find(std::to_string(userUin)); it != batch->end()) {
        co_return it->second;
    }
    co_return std::string{};
}

auto UserService::resolveUin(std::string uid) const -> Async::Future<std::int64_t> {
    if (uid.empty()) {
        co_return 0;
    }
    if (const auto cached = NtStore::instance().getUin(uid); cached > 0) {
        co_return cached;
    }
    auto batch = co_await resolveUins({uid});
    if (!batch) {
        co_return Unexpected(batch.error());
    }
    if (const auto it = batch->find(uid); it != batch->end()) {
        co_return it->second;
    }
    co_return 0;
}

auto UserService::resolveUids(std::vector<std::int64_t> uins) const
        -> Async::Future<std::map<std::string, std::string>> {
    std::map<std::string, std::string> resolved;
    std::vector<std::string>           missing;
    for (const auto u: uins) {
        if (u <= 0) {
            continue;
        }
        const auto s = std::to_string(u);
        if (resolved.contains(s)) {
            continue;
        }
        if (auto cached = NtStore::instance().getUid(u); !cached.empty()) {
            resolved[s] = std::move(cached);
        } else {
            missing.push_back(s);
        }
    }
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto syncHits = co_await NtSessionBridge::instance().runAsync<std::map<std::string, std::string>>(
                [missing](v8::Isolate*                                              iso,
                          const v8::Local<v8::Context>                              ctx,
                          const Async::Promise<std::map<std::string, std::string>>& p) {
                    std::map<std::string, std::string> hits;
                    if (const auto profSvc = NtSessionBridge::instance().getService(iso, ctx, "getProfileService");
                        !profSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[2] = {
                                V8Str(iso, "CloverCore"),
                                MakeV8StringArray(iso, ctx, missing),
                        };
                        if (const auto syncMap = CallMethod(ctx, profSvc, "getUidByUin", pArgs); syncMap) {
                            ForEachV8MapOrObject(
                                    iso, ctx, *syncMap, [&](std::string k, const v8::Local<v8::Value> val) {
                                        auto uid = ToUtf8(iso, val);
                                        if (!k.empty() && !uid.empty()) {
                                            std::int64_t parsedUin = 0;
                                            const auto [ptr, ec] =
                                                    std::from_chars(k.data(), k.data() + k.size(), parsedUin);
                                            if (ec == std::errc{} && ptr == k.data() + k.size() && parsedUin > 0) {
                                                NtStore::instance().recordUidUin(uid, parsedUin);
                                            }
                                            hits[std::move(k)] = std::move(uid);
                                        }
                                    });
                        }
                    }
                    p.resolve(std::move(hits));
                });
        syncHits) {
        for (auto& [k, v]: *syncHits) {
            resolved[k] = std::move(v);
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto uixHits = co_await CallKernel<std::map<std::string, std::string>>(
                "UixConvertService",
                "getUid",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8StringSet(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::string> out;
                    if (v->IsObject()) {
                        ForEachV8MapOrObject(iso,
                                             c,
                                             GetProperty(c, v.As<v8::Object>(), "uidInfo"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 auto uid = ToUtf8(iso, val);
                                                 if (!k.empty() && !uid.empty()) {
                                                     std::int64_t parsedUin = 0;
                                                     const auto [ptr, ec] =
                                                             std::from_chars(k.data(), k.data() + k.size(), parsedUin);
                                                     if (ec == std::errc{} && ptr == k.data() + k.size() &&
                                                         parsedUin > 0) {
                                                         NtStore::instance().recordUidUin(uid, parsedUin);
                                                     }
                                                     out[std::move(k)] = std::move(uid);
                                                 }
                                             });
                    }
                    return out;
                });
        uixHits) {
        for (auto& [k, v]: *uixHits) {
            resolved[k] = std::move(v);
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto grpHits = co_await CallKernel<std::map<std::string, std::string>>(
                "GroupService",
                "getUidByUins",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8StringArray(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::string> out;
                    if (v->IsObject()) {
                        ForEachV8MapOrObject(iso,
                                             c,
                                             GetProperty(c, v.As<v8::Object>(), "uids"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 auto uid = ToUtf8(iso, val);
                                                 if (!k.empty() && !uid.empty()) {
                                                     std::int64_t parsedUin = 0;
                                                     const auto [ptr, ec] =
                                                             std::from_chars(k.data(), k.data() + k.size(), parsedUin);
                                                     if (ec == std::errc{} && ptr == k.data() + k.size() &&
                                                         parsedUin > 0) {
                                                         NtStore::instance().recordUidUin(uid, parsedUin);
                                                     }
                                                     out[std::move(k)] = std::move(uid);
                                                 }
                                             });
                    }
                    return out;
                });
        grpHits) {
        for (auto& [k, v]: *grpHits) {
            resolved[k] = std::move(v);
        }
    }

    co_return resolved;
}

auto UserService::resolveUins(std::vector<std::string> uids) const
        -> Async::Future<std::map<std::string, std::int64_t>> {
    std::map<std::string, std::int64_t> resolved;
    std::vector<std::string>            missing;
    for (const auto& uid: uids) {
        if (uid.empty() || resolved.contains(uid)) {
            continue;
        }
        if (const auto u = NtStore::instance().getUin(uid); u > 0) {
            resolved[uid] = u;
        } else {
            missing.push_back(uid);
        }
    }
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto syncHits = co_await NtSessionBridge::instance().runAsync<std::map<std::string, std::int64_t>>(
                [missing](v8::Isolate*                                               iso,
                          const v8::Local<v8::Context>                               ctx,
                          const Async::Promise<std::map<std::string, std::int64_t>>& p) {
                    std::map<std::string, std::int64_t> hits;
                    if (const auto profSvc = NtSessionBridge::instance().getService(iso, ctx, "getProfileService");
                        !profSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[2] = {
                                V8Str(iso, "CloverCore"),
                                MakeV8StringArray(iso, ctx, missing),
                        };
                        if (const auto syncMap = CallMethod(ctx, profSvc, "getUinByUid", pArgs); syncMap) {
                            ForEachV8MapOrObject(
                                    iso, ctx, *syncMap, [&](std::string k, const v8::Local<v8::Value> val) {
                                        if (const auto uin = ToInt64(ctx, val); !k.empty() && uin > 0) {
                                            NtStore::instance().recordUidUin(k, uin);
                                            hits[std::move(k)] = uin;
                                        }
                                    });
                        }
                    }
                    p.resolve(std::move(hits));
                });
        syncHits) {
        for (const auto& [k, v]: *syncHits) {
            resolved[k] = v;
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    auto queryUixGetUin = [&](const bool useArray) -> Async::Future<std::map<std::string, std::int64_t>> {
        return CallKernel<std::map<std::string, std::int64_t>>(
                "UixConvertService",
                "getUin",
                [missing, useArray](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    if (useArray) {
                        args.emplace_back(MakeV8StringArray(iso, ctx, missing));
                    } else {
                        args.emplace_back(MakeV8StringSet(iso, ctx, missing));
                    }
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::int64_t> out;
                    if (v->IsObject()) {
                        ForEachV8MapOrObject(iso,
                                             c,
                                             GetProperty(c, v.As<v8::Object>(), "uinInfo"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 if (const auto uin = ToInt64(c, val); !k.empty() && uin > 0) {
                                                     NtStore::instance().recordUidUin(k, uin);
                                                     out[std::move(k)] = uin;
                                                 }
                                             });
                    }
                    return out;
                },
                NtCallOptions{.policy = NtPolicy::ignore, .timeoutMs = 3000u});
    };

    auto uixHits = co_await queryUixGetUin(false);
    if (uixHits && !uixHits->empty()) {
        for (const auto& [k, v]: *uixHits) {
            resolved[k] = v;
        }
    } else if ((!uixHits && uixHits.error().code != static_cast<std::int32_t>(CommonErrorCode::Timeout)) ||
               (uixHits && uixHits->empty())) {
        if (auto arrHits = co_await queryUixGetUin(true); arrHits) {
            for (const auto& [k, v]: *arrHits) {
                resolved[k] = v;
            }
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto grpHits = co_await CallKernel<std::map<std::string, std::int64_t>>(
                "GroupService",
                "getUinByUids",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8StringArray(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::int64_t> out;
                    if (v->IsObject()) {
                        ForEachV8MapOrObject(iso,
                                             c,
                                             GetProperty(c, v.As<v8::Object>(), "uins"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 if (const auto uin = ToInt64(c, val); !k.empty() && uin > 0) {
                                                     NtStore::instance().recordUidUin(k, uin);
                                                     out[std::move(k)] = uin;
                                                 }
                                             });
                    }
                    return out;
                },
                NtCallOptions{.policy = NtPolicy::checkDefault, .timeoutMs = 3000u});
        grpHits) {
        for (const auto& [k, v]: *grpHits) {
            resolved[k] = v;
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    constexpr std::size_t kDetailBatchSize = 20;
    for (std::size_t offset = 0; offset < missing.size(); offset += kDetailBatchSize) {
        const auto               end = (std::min) (offset + kDetailBatchSize, missing.size());
        std::vector<std::string> chunk(missing.begin() + static_cast<std::ptrdiff_t>(offset),
                                       missing.begin() + static_cast<std::ptrdiff_t>(end));
        if (auto detailHits = co_await CallKernel<std::map<std::string, std::int64_t>>(
                    "ProfileService",
                    "fetchUserDetailInfo",
                    [chunk = std::move(chunk)](v8::Isolate*                       iso,
                                               const v8::Local<v8::Context>       ctx,
                                               std::vector<v8::Local<v8::Value>>& args) {
                        const auto bizArr = v8::Array::New(iso, 1);
                        (void) bizArr->Set(ctx, 0, v8::Integer::New(iso, 0));
                        args.emplace_back(V8Str(iso, "CloverCore"));
                        args.emplace_back(MakeV8StringArray(iso, ctx, chunk));
                        args.emplace_back(v8::Integer::New(iso, 1)); // Source.kServer
                        args.emplace_back(bizArr);
                    },
                    [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                        std::map<std::string, std::int64_t> out;
                        if (!v->IsObject()) {
                            return out;
                        }
                        ForEachV8MapOrObject(iso,
                                             c,
                                             GetProperty(c, v.As<v8::Object>(), "detail"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 if (!val->IsObject()) {
                                                     return;
                                                 }
                                                 const auto detailObj = val.As<v8::Object>();
                                                 const auto uin       = ExtractUinFromUserDetailObj(c, detailObj);
                                                 auto       uidKey    = std::move(k);
                                                 if (uidKey.empty()) {
                                                     uidKey = ToUtf8(iso, GetProperty(c, detailObj, "uid"));
                                                 }
                                                 if (!uidKey.empty() && uin > 0) {
                                                     NtStore::instance().recordUidUin(uidKey, uin);
                                                     out[std::move(uidKey)] = uin;
                                                 }
                                             });
                        return out;
                    },
                    NtCallOptions{.policy = NtPolicy::checkDefault, .timeoutMs = 5000u});
            detailHits) {
            for (const auto& [k, v]: *detailHits) {
                resolved[k] = v;
            }
        }
    }

    co_return resolved;
}

auto UserService::getCachedUin(const std::string_view uid) const noexcept -> std::int64_t {
    return NtStore::instance().getUin(uid);
}

auto UserService::getCachedUid(const std::int64_t userUin) const -> std::string {
    return NtStore::instance().getUid(userUin);
}

auto UserService::setSelfProfile(ProfilePatch patch) const -> Async::Future<void> {
    const bool hasAnyBday =
            patch.birthdayYear.has_value() || patch.birthdayMonth.has_value() || patch.birthdayDay.has_value();
    if (hasAnyBday &&
        (!patch.birthdayYear.has_value() || !patch.birthdayMonth.has_value() || !patch.birthdayDay.has_value())) {
        if (auto selfRes = co_await Client().auth().getSelfInfo(); selfRes && !selfRes->uid.empty()) {
            if (auto curProf = co_await getProfileByUid(selfRes->uid, false); curProf && *curProf) {
                if (!patch.birthdayYear && (*curProf)->birthdayYear > 0) {
                    patch.birthdayYear = (*curProf)->birthdayYear;
                }
                if (!patch.birthdayMonth && (*curProf)->birthdayMonth > 0) {
                    patch.birthdayMonth = (*curProf)->birthdayMonth;
                }
                if (!patch.birthdayDay && (*curProf)->birthdayDay > 0) {
                    patch.birthdayDay = (*curProf)->birthdayDay;
                }
            }
        }
        if (!patch.birthdayYear.has_value() || !patch.birthdayMonth.has_value() || !patch.birthdayDay.has_value()) {
            throw std::runtime_error(
                    "birthdayYear, birthdayMonth, and birthdayDay must all be specified when updating birthday");
        }
    }

    if (auto res = co_await CallKernelVoid("ProfileService",
                                           "modifyDesktopMiniProfile",
                                           [patch = std::move(patch)](v8::Isolate*                       iso,
                                                                      const v8::Local<v8::Context>       ctx,
                                                                      std::vector<v8::Local<v8::Value>>& args) {
                                               const auto obj = v8::Object::New(iso);
                                               if (patch.nickname) {
                                                   SetPropertyStr(ctx, obj, "nick", *patch.nickname);
                                               }
                                               if (patch.signature) {
                                                   SetPropertyStr(ctx, obj, "longNick", *patch.signature);
                                               }
                                               if (patch.sex) {
                                                   SetPropertyInt(ctx, obj, "sex", *patch.sex);
                                               }
                                               if (patch.birthdayYear && patch.birthdayMonth && patch.birthdayDay) {
                                                   const auto bday = v8::Object::New(iso);
                                                   SetPropertyInt(ctx, bday, "birthday_year", *patch.birthdayYear);
                                                   SetPropertyInt(ctx, bday, "birthday_month", *patch.birthdayMonth);
                                                   SetPropertyInt(ctx, bday, "birthday_day", *patch.birthdayDay);
                                                   SetProperty(ctx, obj, "birthday", bday);
                                               }
                                               args.emplace_back(obj);
                                           });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return {};
}

auto UserService::setSelfAvatar(std::string imageFile) const -> Async::Future<void> {
    auto resolved = co_await ResolveMediaResourceAsync(std::move(imageFile), "jpg");
    if (!resolved) {
        throw std::runtime_error(resolved.error().message);
    }
    const auto localPath = PathToUtf8(resolved->localPath);
    if (auto res = co_await CallKernelVoid(
                "ProfileService",
                "setHeader",
                [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, localPath));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return {};
}

auto UserService::setOnlineStatus(OnlineStatusInfo status) const -> Async::Future<void> {
    return Client().onlineStatus().setStatus(std::move(status));
}

auto UserService::getAvatarUrl(const std::int64_t userUin, const std::int32_t size) const -> std::string {
    return FormatUserAvatarUrl(userUin, size);
}

auto UserService::getGroupAvatarUrl(const std::int64_t groupId, const std::int32_t size) const -> std::string {
    return FormatGroupAvatarUrl(groupId, size);
}

} // namespace CloverNT::Nt
