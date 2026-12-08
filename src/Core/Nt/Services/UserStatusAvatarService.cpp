#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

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

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto computeQqLevel(const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> qqLevelObj)
            -> std::int32_t {
        const auto star    = toInt32(ctx, getProp(ctx, qqLevelObj, "starNum"));
        const auto moon    = toInt32(ctx, getProp(ctx, qqLevelObj, "moonNum"));
        const auto sun     = toInt32(ctx, getProp(ctx, qqLevelObj, "sunNum"));
        const auto crown   = toInt32(ctx, getProp(ctx, qqLevelObj, "crownNum"));
        const auto penguin = toInt32(ctx, getProp(ctx, qqLevelObj, "penguinNum"));
        return star + moon * 4 + sun * 16 + crown * 64 + penguin * 256;
    }

    [[nodiscard]] bool
    queryIsBuddySync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string& uid) {
        if (uid.empty()) {
            return false;
        }
        const auto buddySvc = NtSessionBridge::instance().getService(isolate, ctx, "getBuddyService");
        if (buddySvc.IsEmpty()) {
            return false;
        }
        v8::Local<v8::Value> args[1] = {v8Str(isolate, uid)};
        if (const auto res = callMethod(ctx, buddySvc, "isBuddy", args); res && (*res)->IsBoolean()) {
            return (*res)->BooleanValue(isolate);
        }
        return false;
    }

    [[nodiscard]] auto parseUserSimpleInfo(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Object>  simpleObj) -> Nt::UserProfile {
        Nt::UserProfile prof{};
        prof.uid = toUtf8(isolate, getProp(ctx, simpleObj, "uid"));
        prof.uin = toInt64(ctx, getProp(ctx, simpleObj, "uin"));

        if (const auto coreVal = getProp(ctx, simpleObj, "coreInfo"); !coreVal.IsEmpty() && coreVal->IsObject()) {
            const auto core = coreVal.As<v8::Object>();
            if (prof.uid.empty()) {
                prof.uid = toUtf8(isolate, getProp(ctx, core, "uid"));
            }
            if (prof.uin <= 0) {
                prof.uin = toInt64(ctx, getProp(ctx, core, "uin"));
            }
            prof.nickname = toUtf8(isolate, getProp(ctx, core, "nick"));
            prof.remark   = toUtf8(isolate, getProp(ctx, core, "remark"));
        }

        if (const auto baseVal = getProp(ctx, simpleObj, "baseInfo"); !baseVal.IsEmpty() && baseVal->IsObject()) {
            const auto base    = baseVal.As<v8::Object>();
            prof.qid           = toUtf8(isolate, getProp(ctx, base, "qid"));
            prof.signature     = toUtf8(isolate, getProp(ctx, base, "longNick"));
            prof.sex           = toInt32(ctx, getProp(ctx, base, "sex"));
            prof.age           = toInt32(ctx, getProp(ctx, base, "age"));
            prof.birthdayYear  = toInt32(ctx, getProp(ctx, base, "birthday_year"));
            prof.birthdayMonth = toInt32(ctx, getProp(ctx, base, "birthday_month"));
            prof.birthdayDay   = toInt32(ctx, getProp(ctx, base, "birthday_day"));
        }

        if (const auto vasVal = getProp(ctx, simpleObj, "vasInfo"); !vasVal.IsEmpty() && vasVal->IsObject()) {
            const auto vObj = vasVal.As<v8::Object>();
            prof.isVip      = toBool(isolate, getProp(ctx, vObj, "vipFlag"), false) ||
                              toBool(isolate, getProp(ctx, vObj, "yearVipFlag"), false) ||
                              toBool(isolate, getProp(ctx, vObj, "svipFlag"), false);
        }

        return prof;
    }

    void enrichVasAndBuddySync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, Nt::UserProfile& prof) {
        if (!prof.uid.empty()) {
            prof.isBuddy = queryIsBuddySync(isolate, ctx, prof.uid);
            if (!prof.isVip) {
                if (const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
                    !profSvc.IsEmpty()) {
                    const std::array     uids     = {prof.uid};
                    v8::Local<v8::Value> vArgs[2] = {v8Str(isolate, "CloverCore"),
                                                     makeV8StringArray(isolate, ctx, uids)};
                    if (const auto vasMap = callMethod(ctx, profSvc, "getVasInfo", vArgs); vasMap) {
                        if (const auto got = lookupV8MapOrObject(isolate, ctx, *vasMap, prof.uid);
                            !got.IsEmpty() && got->IsObject()) {
                            const auto vObj = got.As<v8::Object>();
                            prof.isVip      = toBool(isolate, getProp(ctx, vObj, "vipFlag"), false) ||
                                              toBool(isolate, getProp(ctx, vObj, "yearVipFlag"), false) ||
                                              toBool(isolate, getProp(ctx, vObj, "svipFlag"), false);
                        }
                    }
                }
            }
        }
        if (prof.uin <= 0 && !prof.uid.empty()) {
            prof.uin = resolveUinFromKernelSync(isolate, ctx, prof.uid);
        }
        if (prof.uin > 0) {
            prof.avatarUrl = formatUserAvatarUrl(prof.uin);
            if (!prof.uid.empty()) {
                NtStore::instance().recordUidUin(prof.uid, prof.uin);
            }
        }
    }

    [[nodiscard]] auto parseUserDetailInfo(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Object>  detailObj) -> std::optional<Nt::UserProfile> {
        const auto simpleVal = getProp(ctx, detailObj, "simpleInfo");
        if (simpleVal.IsEmpty() || !simpleVal->IsObject()) {
            return std::nullopt;
        }
        auto prof = parseUserSimpleInfo(isolate, ctx, simpleVal.As<v8::Object>());
        if (prof.uid.empty()) {
            prof.uid = toUtf8(isolate, getProp(ctx, detailObj, "uid"));
        }
        if (prof.uin <= 0) {
            prof.uin = toInt64(ctx, getProp(ctx, detailObj, "uin"));
        }

        if (const auto extVal = getProp(ctx, detailObj, "commonExt"); !extVal.IsEmpty() && extVal->IsObject()) {
            const auto ext    = extVal.As<v8::Object>();
            prof.country      = toUtf8(isolate, getProp(ctx, ext, "country"));
            prof.province     = toUtf8(isolate, getProp(ctx, ext, "province"));
            prof.city         = toUtf8(isolate, getProp(ctx, ext, "city"));
            prof.registerTime = toInt64(ctx, getProp(ctx, ext, "regTime"));
            if (const auto lvlVal = getProp(ctx, ext, "qqLevel"); !lvlVal.IsEmpty() && lvlVal->IsObject()) {
                prof.level = computeQqLevel(ctx, lvlVal.As<v8::Object>());
            }
        }

        enrichVasAndBuddySync(isolate, ctx, prof);
        if (prof.uid.empty() && prof.uin <= 0) {
            return std::nullopt;
        }
        return prof;
    }

    [[nodiscard]] auto readUserFromDetailEnvelope(v8::Isolate*                 isolate,
                                                  const v8::Local<v8::Context> ctx,
                                                  const v8::Local<v8::Value>   envelopeVal,
                                                  const std::string&           uid) -> std::optional<Nt::UserProfile> {
        if (envelopeVal.IsEmpty() || !envelopeVal->IsObject()) {
            return std::nullopt;
        }
        const auto o = envelopeVal.As<v8::Object>();
        if (const auto detailMap = getProp(ctx, o, "detail"); !detailMap.IsEmpty()) {
            if (const auto got = lookupV8MapOrObject(isolate, ctx, detailMap, uid); !got.IsEmpty() && got->IsObject()) {
                return parseUserDetailInfo(isolate, ctx, got.As<v8::Object>());
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] bool fileExistsUtf8(const std::string_view utf8Path) {
        if (utf8Path.empty()) {
            return false;
        }
        std::error_code ec;
        const auto      fsPath = utf8ToPath(utf8Path);
        return std::filesystem::exists(fsPath, ec) && std::filesystem::file_size(fsPath, ec) > 0;
    }

    [[nodiscard]] constexpr auto mapAvatarSizeEnum(const std::int32_t size) noexcept -> int {
        return size == 1 || size > 140 ? 1 : 0;
    }

} // namespace

auto NtEngineServiceBackend::getProfileByUin(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserProfile>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    if (auto uid = co_await resolveUid(userUin); uid && !uid->empty()) {
        auto prof = co_await getProfileByUid(*uid, forceRefresh);
        if (prof && *prof) {
            if ((*prof)->uin <= 0) {
                (*prof)->uin       = userUin;
                (*prof)->avatarUrl = formatUserAvatarUrl(userUin);
            }
            co_return std::move(*prof);
        }
        if (!prof && !forceRefresh) {
            co_return unexpected(prof.error());
        }
    }

    auto detailByUin = co_await callKernel<std::optional<Nt::UserProfile>>(
            "ProfileService",
            "getUserDetailInfoByUin",
            [userUin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(userUin)));
            },
            [userUin](v8::Isolate*                 iso,
                      const v8::Local<v8::Context> c,
                      const v8::Local<v8::Value>   v) -> std::optional<Nt::UserProfile> {
                if (!v->IsObject()) {
                    return std::nullopt;
                }
                const auto detailVal = getProp(c, v.As<v8::Object>(), "detail");
                if (detailVal.IsEmpty() || !detailVal->IsObject()) {
                    return std::nullopt;
                }
                auto parsed = parseUserDetailInfo(iso, c, detailVal.As<v8::Object>());
                if (parsed) {
                    if (parsed->uin <= 0) {
                        parsed->uin       = userUin;
                        parsed->avatarUrl = formatUserAvatarUrl(userUin);
                    }
                    if (!parsed->uid.empty()) {
                        NtStore::instance().recordUidUin(parsed->uid, userUin);
                    }
                }
                return parsed;
            });
    if (!detailByUin) {
        co_return unexpected(detailByUin.error());
    }
    co_return std::move(*detailByUin);
}

auto NtEngineServiceBackend::getProfileByUid(std::string uid, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserProfile>> {
    if (uid.empty()) {
        co_return std::nullopt;
    }

    auto fetchFromSource = [&](const int source) -> Async::Future<std::optional<Nt::UserProfile>> {
        return callKernel<std::optional<Nt::UserProfile>>(
                "ProfileService",
                "fetchUserDetailInfo",
                [uid,
                 source](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array uidItems = {uid};
                    const auto       bizArr   = v8::Array::New(iso, 1);
                    (void) bizArr->Set(ctx, 0, v8::Integer::New(iso, 0));
                    args.emplace_back(v8Str(iso, "CloverCore"));
                    args.emplace_back(makeV8StringArray(iso, ctx, uidItems));
                    args.emplace_back(v8::Integer::New(iso, source));
                    args.emplace_back(bizArr);
                },
                [uid](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    return readUserFromDetailEnvelope(iso, c, v, uid);
                });
    };

    if (!forceRefresh) {
        if (auto dbRes = co_await fetchFromSource(0 /* Source.kDB */); dbRes && *dbRes && !(*dbRes)->nickname.empty()) {
            co_return std::move(*dbRes);
        }
    }

    auto srvRes = co_await fetchFromSource(1 /* Source.kServer */);
    if (!srvRes) {
        co_return unexpected(srvRes.error());
    }
    co_return std::move(*srvRes);
}

auto NtEngineServiceBackend::resolveUid(const std::int64_t userUin) -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return std::string{};
    }
    if (auto cached = NtStore::instance().getUid(userUin); !cached.empty()) {
        co_return cached;
    }
    auto batch = co_await resolveUids({userUin});
    if (!batch) {
        co_return unexpected(batch.error());
    }
    if (const auto it = batch->find(std::to_string(userUin)); it != batch->end()) {
        co_return it->second;
    }
    co_return std::string{};
}

auto NtEngineServiceBackend::resolveUin(std::string uid) -> Async::Future<std::int64_t> {
    if (uid.empty()) {
        co_return 0;
    }
    if (const auto cached = NtStore::instance().getUin(uid); cached > 0) {
        co_return cached;
    }
    auto batch = co_await resolveUins({uid});
    if (!batch) {
        co_return unexpected(batch.error());
    }
    if (const auto it = batch->find(uid); it != batch->end()) {
        co_return it->second;
    }
    co_return 0;
}

auto NtEngineServiceBackend::resolveUids(const std::vector<std::int64_t> uins)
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
                                v8Str(iso, "CloverCore"),
                                makeV8StringArray(iso, ctx, missing),
                        };
                        if (const auto syncMap = callMethod(ctx, profSvc, "getUidByUin", pArgs); syncMap) {
                            forEachV8MapOrObject(
                                    iso, ctx, *syncMap, [&](std::string k, const v8::Local<v8::Value> val) {
                                        auto uid = toUtf8(iso, val);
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

    if (auto uixHits = co_await callKernel<std::map<std::string, std::string>>(
                "UixConvertService",
                "getUid",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringSet(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::string> out;
                    if (v->IsObject()) {
                        forEachV8MapOrObject(iso,
                                             c,
                                             getProp(c, v.As<v8::Object>(), "uidInfo"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 auto uid = toUtf8(iso, val);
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

    if (auto grpHits = co_await callKernel<std::map<std::string, std::string>>(
                "GroupService",
                "getUidByUins",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringArray(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::string> out;
                    if (v->IsObject()) {
                        forEachV8MapOrObject(iso,
                                             c,
                                             getProp(c, v.As<v8::Object>(), "uids"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 auto uid = toUtf8(iso, val);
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

auto NtEngineServiceBackend::resolveUins(const std::vector<std::string> uids)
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
                                v8Str(iso, "CloverCore"),
                                makeV8StringArray(iso, ctx, missing),
                        };
                        if (const auto syncMap = callMethod(ctx, profSvc, "getUinByUid", pArgs); syncMap) {
                            forEachV8MapOrObject(
                                    iso, ctx, *syncMap, [&](std::string k, const v8::Local<v8::Value> val) {
                                        if (const auto uin = toInt64(ctx, val); !k.empty() && uin > 0) {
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

    if (auto uixHits = co_await callKernel<std::map<std::string, std::int64_t>>(
                "UixConvertService",
                "getUin",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringSet(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::int64_t> out;
                    if (v->IsObject()) {
                        forEachV8MapOrObject(iso,
                                             c,
                                             getProp(c, v.As<v8::Object>(), "uinInfo"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 if (const auto uin = toInt64(c, val); !k.empty() && uin > 0) {
                                                     NtStore::instance().recordUidUin(k, uin);
                                                     out[std::move(k)] = uin;
                                                 }
                                             });
                    }
                    return out;
                });
        uixHits) {
        for (const auto& [k, v]: *uixHits) {
            resolved[k] = v;
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto grpHits = co_await callKernel<std::map<std::string, std::int64_t>>(
                "GroupService",
                "getUinByUids",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringArray(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::int64_t> out;
                    if (v->IsObject()) {
                        forEachV8MapOrObject(iso,
                                             c,
                                             getProp(c, v.As<v8::Object>(), "uins"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 if (const auto uin = toInt64(c, val); !k.empty() && uin > 0) {
                                                     NtStore::instance().recordUidUin(k, uin);
                                                     out[std::move(k)] = uin;
                                                 }
                                             });
                    }
                    return out;
                });
        grpHits) {
        for (const auto& [k, v]: *grpHits) {
            resolved[k] = v;
        }
    }

    co_return resolved;
}

auto NtEngineServiceBackend::getCachedUin(const std::string_view uid) const noexcept -> std::int64_t {
    return NtStore::instance().getUin(uid);
}

auto NtEngineServiceBackend::getCachedUid(const std::int64_t userUin) const -> std::string {
    return NtStore::instance().getUid(userUin);
}

auto NtEngineServiceBackend::setSelfProfile(Nt::ProfilePatch patch) -> Async::Future<void> {
    const bool hasAnyBday =
            patch.birthdayYear.has_value() || patch.birthdayMonth.has_value() || patch.birthdayDay.has_value();
    if (hasAnyBday &&
        (!patch.birthdayYear.has_value() || !patch.birthdayMonth.has_value() || !patch.birthdayDay.has_value())) {
        if (auto selfRes = co_await getSelfInfo(); selfRes && !selfRes->uid.empty()) {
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

    if (auto res = co_await callKernelVoid("ProfileService",
                                           "modifyDesktopMiniProfile",
                                           [patch = std::move(patch)](v8::Isolate*                       iso,
                                                                      const v8::Local<v8::Context>       ctx,
                                                                      std::vector<v8::Local<v8::Value>>& args) {
                                               const auto obj = v8::Object::New(iso);
                                               if (patch.nickname) {
                                                   setPropStr(ctx, obj, "nick", *patch.nickname);
                                               }
                                               if (patch.signature) {
                                                   setPropStr(ctx, obj, "longNick", *patch.signature);
                                               }
                                               if (patch.sex) {
                                                   setPropInt(ctx, obj, "sex", *patch.sex);
                                               }
                                               if (patch.birthdayYear && patch.birthdayMonth && patch.birthdayDay) {
                                                   const auto bday = v8::Object::New(iso);
                                                   setPropInt(ctx, bday, "birthday_year", *patch.birthdayYear);
                                                   setPropInt(ctx, bday, "birthday_month", *patch.birthdayMonth);
                                                   setPropInt(ctx, bday, "birthday_day", *patch.birthdayDay);
                                                   setProp(ctx, obj, "birthday", bday);
                                               }
                                               args.emplace_back(obj);
                                           });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::setSelfAvatar(const std::string imageFile) -> Async::Future<void> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        throw std::runtime_error(resolved.error().message);
    }
    const auto localPath = pathToUtf8(resolved->localPath);
    if (auto res = co_await callKernelVoid(
                "ProfileService",
                "setHeader",
                [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, localPath));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::setOnlineStatus(Nt::OnlineStatusInfo status) -> Async::Future<void> {
    const bool hasCustom = !status.customText.empty();
    if (hasCustom) {
        if (status.status == 0) {
            status.status = 10;
        }
        if (status.extStatus == 0) {
            status.extStatus = 2000;
        }
    }
    const auto appliedStatus = status.status;
    auto       res           = co_await callKernelVoid(
            "MsgService",
            "setStatus",
            [status = std::move(status),
             hasCustom](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "status", status.status);
                setPropInt(ctx, req, "extStatus", status.extStatus);
                setPropInt(ctx, req, "batteryStatus", status.batteryStatus);
                if (hasCustom) {
                    const auto cust = v8::Object::New(iso);
                    setPropStr(ctx, cust, "faceId", std::to_string(status.customFaceId));
                    setPropStr(ctx, cust, "faceType", "1");
                    setPropStr(ctx, cust, "wording", status.customText);
                    setProp(ctx, req, "customStatus", cust);
                }
                args.emplace_back(req);
            });
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().setSelfStatus(appliedStatus);
    co_return;
}

auto NtEngineServiceBackend::getSelfOnlineStatus() -> Async::Future<Nt::UserStatusDetail> {
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0 && self.uid.empty()) {
        if (auto selfRes = co_await getSelfInfo(); selfRes) {
            self = *selfRes;
        }
    }
    co_return co_await NtSessionBridge::instance().runAsync<Nt::UserStatusDetail>(
            [self](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Nt::UserStatusDetail>& p) {
                NtEventRouter::instance().ensureServiceListenersAttached(iso, ctx);
                const auto profSvc = resolveKernelService(iso, ctx, "ProfileService");
                if (profSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "ProfileService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitSelfStatus(iso, ctx, 2000);
                auto res     = callMethod(ctx, profSvc, "getSelfStatus");
                if (!res) {
                    NtEventRouter::instance().cancelSelfStatus(res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, self, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                     const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getSelfStatus"); !ok) {
                                NtEventRouter::instance().cancelSelfStatus(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([self, p](Expected<Nt::UserStatusDetail> evRes) mutable {
                                if (evRes) {
                                    auto st = std::move(*evRes);
                                    if (st.uin <= 0) {
                                        st.uin = self.uin;
                                    }
                                    if (st.uid.empty()) {
                                        st.uid = self.uid;
                                    }
                                    if (st.status > 0) {
                                        NtStore::instance().setSelfStatus(st.status);
                                    }
                                    p.resolve(std::move(st));
                                    return;
                                }
                                if (self.uid.empty()) {
                                    p.reject(evRes.error());
                                    return;
                                }
                                if (!NtSessionBridge::instance().executeOnJsThread(
                                            [self, err = evRes.error(), p](v8::Isolate*                 jsIso,
                                                                           const v8::Local<v8::Context> jsCtx) mutable {
                                                if (const auto ps =
                                                            resolveKernelService(jsIso, jsCtx, "ProfileService");
                                                    !ps.IsEmpty()) {
                                                    const std::array     uids     = {self.uid};
                                                    v8::Local<v8::Value> sArgs[2] = {
                                                            v8Str(jsIso, "CloverCore"),
                                                            makeV8StringArray(jsIso, jsCtx, uids),
                                                    };
                                                    if (const auto syncMap =
                                                                callMethod(jsCtx, ps, "getStatusInfo", sArgs);
                                                        syncMap) {
                                                        if (const auto got = lookupV8MapOrObject(
                                                                    jsIso, jsCtx, *syncMap, self.uid);
                                                            !got.IsEmpty() && got->IsObject()) {
                                                            auto st = parseUserStatusV8(
                                                                    jsIso, jsCtx, got.As<v8::Object>());
                                                            if (st.uin <= 0) {
                                                                st.uin = self.uin;
                                                            }
                                                            if (st.uid.empty()) {
                                                                st.uid = self.uid;
                                                            }
                                                            if (st.status > 0) {
                                                                NtStore::instance().setSelfStatus(st.status);
                                                            }
                                                            p.resolve(std::move(st));
                                                            return;
                                                        }
                                                    }
                                                }
                                                p.reject(err);
                                            })) {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelSelfStatus(err);
                            p.reject(err);
                        });
            });
}

auto NtEngineServiceBackend::getUserOnlineStatus(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<Nt::UserStatusDetail> {
    if (userUin <= 0) {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    auto uidRes = co_await resolveUid(userUin);
    if (!uidRes) {
        co_return unexpected(uidRes.error());
    }
    if (uidRes->empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::NotFound, "Unable to resolve UID for userUin"));
    }
    co_return co_await NtSessionBridge::instance().runAsync<Nt::UserStatusDetail>(
            [userUin, uid = std::move(*uidRes), forceRefresh](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Nt::UserStatusDetail>& p) {
                NtEventRouter::instance().ensureServiceListenersAttached(iso, ctx);
                const auto profSvc = resolveKernelService(iso, ctx, "ProfileService");
                if (profSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "ProfileService unavailable"));
                    return;
                }
                if (!forceRefresh) {
                    const std::array     uids     = {uid};
                    v8::Local<v8::Value> sArgs[2] = {v8Str(iso, "CloverCore"), makeV8StringArray(iso, ctx, uids)};
                    if (const auto syncMap = callMethod(ctx, profSvc, "getStatusInfo", sArgs); syncMap) {
                        if (const auto got = lookupV8MapOrObject(iso, ctx, *syncMap, uid);
                            !got.IsEmpty() && got->IsObject()) {
                            auto parsed = parseUserStatusV8(iso, ctx, got.As<v8::Object>());
                            if (parsed.uin <= 0) {
                                parsed.uin = userUin;
                            }
                            if (parsed.uid.empty()) {
                                parsed.uid = uid;
                            }
                            p.resolve(std::move(parsed));
                            return;
                        }
                    }
                }
                auto                 waitFut = NtEventRouter::instance().awaitUserStatus(iso, ctx, uid, 2500);
                v8::Local<v8::Value> args[2] = {v8Str(iso, uid), v8::Boolean::New(iso, forceRefresh)};
                const auto           res     = callMethod(ctx, profSvc, "getStatus", args);
                if (!res) {
                    NtEventRouter::instance().cancelUserStatus(uid, res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, uid, userUin, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                             const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getStatus"); !ok) {
                                NtEventRouter::instance().cancelUserStatus(uid, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([uid, userUin, p](Expected<Nt::UserStatusDetail> evRes) mutable {
                                if (evRes) {
                                    auto st = std::move(*evRes);
                                    if (st.uin <= 0) {
                                        st.uin = userUin;
                                    }
                                    if (st.uid.empty()) {
                                        st.uid = uid;
                                    }
                                    p.resolve(std::move(st));
                                    return;
                                }
                                if (!NtSessionBridge::instance().executeOnJsThread(
                                            [uid, userUin, err = evRes.error(), p](
                                                    v8::Isolate* jsIso, const v8::Local<v8::Context> jsCtx) mutable {
                                                if (const auto ps =
                                                            resolveKernelService(jsIso, jsCtx, "ProfileService");
                                                    !ps.IsEmpty()) {
                                                    const std::array     uids     = {uid};
                                                    v8::Local<v8::Value> sArgs[2] = {
                                                            v8Str(jsIso, "CloverCore"),
                                                            makeV8StringArray(jsIso, jsCtx, uids),
                                                    };
                                                    if (const auto syncMap =
                                                                callMethod(jsCtx, ps, "getStatusInfo", sArgs);
                                                        syncMap) {
                                                        if (const auto got =
                                                                    lookupV8MapOrObject(jsIso, jsCtx, *syncMap, uid);
                                                            !got.IsEmpty() && got->IsObject()) {
                                                            auto st = parseUserStatusV8(
                                                                    jsIso, jsCtx, got.As<v8::Object>());
                                                            if (st.uin <= 0) {
                                                                st.uin = userUin;
                                                            }
                                                            if (st.uid.empty()) {
                                                                st.uid = uid;
                                                            }
                                                            p.resolve(std::move(st));
                                                            return;
                                                        }
                                                    }
                                                }
                                                p.reject(err);
                                            })) {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [uid, p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelUserStatus(uid, err);
                            p.reject(err);
                        });
            });
}

auto NtEngineServiceBackend::getOnlineFriendStatuses() -> Async::Future<std::vector<Nt::UserStatusDetail>> {
    return callKernel<std::vector<Nt::UserStatusDetail>>(
            "OnlineStatusService",
            "getOnlineFrdStatusInfos",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::UserStatusDetail> out;
                if (v->IsObject()) {
                    if (const auto list = getProp(c, v.As<v8::Object>(), "statusInfos"); list->IsArray()) {
                        const auto arr = list.As<v8::Array>();
                        out.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (arr->Get(c, i).ToLocal(&elem) && elem->IsObject()) {
                                out.push_back(parseUserStatusV8(iso, c, elem.As<v8::Object>()));
                            }
                        }
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::setLikeStatus(const std::int64_t userUin, const std::int32_t businessType, const bool like)
        -> Async::Future<void> {
    if (userUin <= 0) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    return callKernelVoid("OnlineStatusService",
                          "setLikeStatus",
                          [userUin, businessType, like](v8::Isolate*                       iso,
                                                        const v8::Local<v8::Context>       ctx,
                                                        std::vector<v8::Local<v8::Value>>& args) {
                              const auto req   = v8::Object::New(iso);
                              const auto items = v8::Array::New(iso, like ? 1 : 0);
                              if (like) {
                                  const auto item = v8::Object::New(iso);
                                  setPropInt(ctx, item, "likeType", 1);
                                  (void) items->Set(ctx, 0, item);
                              }
                              setPropInt(ctx, req, "businessType", businessType > 0 ? businessType : 1);
                              setPropStr(ctx, req, "uin", std::to_string(userUin));
                              setProp(ctx, req, "likeItems", items);
                              setPropStr(ctx, req, "isCancel", like ? "0" : "1");
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::getUserAvatarPath(const std::int64_t userUin,
                                               const std::int32_t size,
                                               const bool         forceDownload) -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    auto              uidRes = co_await resolveUid(userUin);
    const std::string uid    = uidRes ? std::move(*uidRes) : std::string{};

    co_return co_await NtSessionBridge::instance().runAsync<std::string>([userUin, uid, size, forceDownload](
                                                                                 v8::Isolate*                       iso,
                                                                                 const v8::Local<v8::Context>       ctx,
                                                                                 const Async::Promise<std::string>& p) {
        const auto avSvc = resolveKernelService(iso, ctx, "AvatarService");
        if (avSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "AvatarService unavailable"));
            return;
        }
        const int  szEnum = mapAvatarSizeEnum(size);
        const auto uinStr = std::to_string(userUin);

        auto queryAvatarPath = [&](const v8::Local<v8::Context> c, const v8::Local<v8::Object> svc) -> std::string {
            if (!uid.empty()) {
                v8::Local<v8::Value> gArgs[2] = {v8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                if (const auto r = callMethod(c, svc, "getAvatarPath", gArgs); r && (*r)->IsString()) {
                    if (auto s = toUtf8(iso, *r); !s.empty()) {
                        return s;
                    }
                }
            }
            v8::Local<v8::Value> uArgs[2] = {v8Str(iso, uinStr), v8::Integer::New(iso, szEnum)};
            if (const auto r = callMethod(c, svc, "getAvatarPathByUin", uArgs); r && (*r)->IsString()) {
                return toUtf8(iso, *r);
            }
            return {};
        };

        auto curPath = queryAvatarPath(ctx, avSvc);
        if (!forceDownload && fileExistsUtf8(curPath)) {
            p.resolve(std::move(curPath));
            return;
        }

        v8::Local<v8::Value> fArgs[2] = {
                v8Str(iso, !uid.empty() ? uid : uinStr),
                v8::Integer::New(iso, szEnum),
        };
        const auto dlMethod = !uid.empty() ? "forceDownloadAvatar" : "forceDownloadAvatarByUin";
        const auto dlRes    = callMethod(ctx, avSvc, dlMethod, fArgs);
        if (!dlRes) {
            if (!curPath.empty() && fileExistsUtf8(curPath)) {
                p.resolve(std::move(curPath));
            } else {
                p.reject(dlRes.error());
            }
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *dlRes,
                [iso, uid, uinStr, szEnum, dlMethod, curPath = std::move(curPath), p](
                        const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (const auto resCode =
                                v->IsObject() ? toInt32(c, getProp(c, v.As<v8::Object>(), "result"), 0) : 0;
                        resCode != 2008000) {
                        if (auto ok = checkNtCallResult(iso, c, v, dlMethod); !ok) {
                            p.reject(ok.error());
                            return;
                        }
                    }
                    if (const auto svc = resolveKernelService(iso, c, "AvatarService"); !svc.IsEmpty()) {
                        if (!uid.empty()) {
                            v8::Local<v8::Value> gArgs[2] = {v8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                            if (const auto r = callMethod(c, svc, "getAvatarPath", gArgs); r && (*r)->IsString()) {
                                if (auto s = toUtf8(iso, *r); !s.empty()) {
                                    curPath = std::move(s);
                                }
                            }
                        }
                        if (curPath.empty()) {
                            v8::Local<v8::Value> uArgs[2] = {v8Str(iso, uinStr), v8::Integer::New(iso, szEnum)};
                            if (const auto r = callMethod(c, svc, "getAvatarPathByUin", uArgs); r && (*r)->IsString()) {
                                curPath = toUtf8(iso, *r);
                            }
                        }
                    }
                    p.resolve(std::move(curPath));
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto NtEngineServiceBackend::getGroupAvatarPath(const std::int64_t groupId,
                                                const std::int32_t size,
                                                const bool         forceDownload) -> Async::Future<std::string> {
    if (groupId <= 0) {
        return Async::Future<std::string>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    return NtSessionBridge::instance().runAsync<std::string>([groupId, size, forceDownload](
                                                                     v8::Isolate*                       iso,
                                                                     const v8::Local<v8::Context>       ctx,
                                                                     const Async::Promise<std::string>& p) {
        const auto avSvc = resolveKernelService(iso, ctx, "AvatarService");
        if (avSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "AvatarService unavailable"));
            return;
        }
        const auto grpCode = std::to_string(groupId);
        const int  szEnum  = mapAvatarSizeEnum(size);

        v8::Local<v8::Value> gArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
        std::string          curPath;
        if (const auto r = callMethod(ctx, avSvc, "getGroupAvatarPath", gArgs); r && (*r)->IsString()) {
            curPath = toUtf8(iso, *r);
        }
        if (!forceDownload && fileExistsUtf8(curPath)) {
            p.resolve(std::move(curPath));
            return;
        }

        v8::Local<v8::Value> fArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
        const auto           dlRes    = callMethod(ctx, avSvc, "forceDownloadGroupAvatar", fArgs);
        if (!dlRes) {
            if (!curPath.empty() && fileExistsUtf8(curPath)) {
                p.resolve(std::move(curPath));
            } else {
                p.reject(dlRes.error());
            }
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *dlRes,
                [iso, grpCode, szEnum, curPath = std::move(curPath), p](const v8::Local<v8::Context> c,
                                                                        const v8::Local<v8::Value>   v) mutable {
                    if (const auto resCode =
                                v->IsObject() ? toInt32(c, getProp(c, v.As<v8::Object>(), "result"), 0) : 0;
                        resCode != 2008000) {
                        if (auto ok = checkNtCallResult(iso, c, v, "forceDownloadGroupAvatar"); !ok) {
                            p.reject(ok.error());
                            return;
                        }
                    }
                    if (const auto svc = resolveKernelService(iso, c, "AvatarService"); !svc.IsEmpty()) {
                        v8::Local<v8::Value> qArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
                        if (const auto r = callMethod(c, svc, "getGroupAvatarPath", qArgs); r && (*r)->IsString()) {
                            if (auto s = toUtf8(iso, *r); !s.empty()) {
                                curPath = std::move(s);
                            }
                        }
                    }
                    p.resolve(std::move(curPath));
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

} // namespace CloverNT::Core::NtEngine
