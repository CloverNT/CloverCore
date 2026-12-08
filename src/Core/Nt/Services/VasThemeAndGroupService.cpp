#include <CloverNT/Core/Nt/Services/VasServiceInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace VasDetail;

auto NtEngineServiceBackend::getSelfVasSettings() -> Async::Future<Nt::SelfVasSettings> {
    if (NtSessionBridge::instance().isSessionReady()) {
        auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<void>>(
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Async::Future<void>>& p) {
                    const auto setSvc = resolveKernelService(iso, ctx, "SettingService");
                    if (setSvc.IsEmpty()) {
                        Async::Promise<> imm;
                        imm.resolve();
                        p.resolve(imm.getFuture());
                        return;
                    }
                    auto waiter = NtEventRouter::instance().awaitNumSettings(iso, ctx, 1500);

                    static constexpr std::array kKeys  = {kSettingKeyFont,
                                                          kSettingKeyUseMyFont,
                                                          kSettingKeyFontSize,
                                                          kSettingKeyVasBubble,
                                                          kSettingKeyPersonalizedBubble};
                    const auto                  keyArr = v8::Array::New(iso, kKeys.size());
                    for (std::uint32_t i = 0; i < kKeys.size(); ++i) {
                        (void) keyArr->Set(ctx, i, v8::Integer::New(iso, kKeys[i]));
                    }
                    v8::Local<v8::Value> args[1] = {keyArr};
                    if (const auto res = callMethod(ctx, setSvc, "getSettingForNum", args); res && !res->IsEmpty()) {
                        attachV8PromiseContinuation(
                                iso,
                                ctx,
                                *res,
                                [iso](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                                    auto src = v;
                                    if (src->IsObject() && !src->IsMap()) {
                                        if (const auto inner = getProp(c, src.As<v8::Object>(), "setting");
                                            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
                                            src = inner;
                                        }
                                    }
                                    std::unordered_map<std::int32_t, std::int32_t> patch;
                                    forEachV8MapOrObject(
                                            iso, c, src, [&](const std::string& k, const v8::Local<v8::Value> sv) {
                                                if (std::int32_t kn = 0;
                                                    std::from_chars(k.data(), k.data() + k.size(), kn).ec ==
                                                    std::errc{}) {
                                                    patch[kn] = toInt32(c, sv, 0);
                                                }
                                            });
                                    if (!patch.empty()) {
                                        NtEventRouter::instance().fulfillNumSettings(patch);
                                    }
                                },
                                [](const std::string&) {});
                    }
                    p.resolve(std::move(waiter));
                });
        if (waitFut) {
            (void) co_await std::move(*waitFut);
        }
    }

    const auto map      = NtEventRouter::instance().getCachedNumSettings();
    const auto lookupOr = [&](const std::int32_t key, const std::int32_t defVal) -> std::int32_t {
        const auto it = map.find(key);
        return it != map.end() ? it->second : defVal;
    };
    co_return Nt::SelfVasSettings{
            .bubbleId                  = lookupOr(kSettingKeyVasBubble, 0),
            .personalizedBubbleEnabled = lookupOr(kSettingKeyPersonalizedBubble, 1) != 2,
            .fontId                    = lookupOr(kSettingKeyFont, 0),
            .useMyFontEnabled          = lookupOr(kSettingKeyUseMyFont, 1) != 2,
            .fontSize                  = lookupOr(kSettingKeyFontSize, 2),
    };
}

auto NtEngineServiceBackend::getSelfBubbleId() -> Async::Future<std::int32_t> {
    auto s = co_await getSelfVasSettings();
    if (!s) {
        co_return unexpected(s.error());
    }
    co_return s->bubbleId;
}

auto NtEngineServiceBackend::setSelfBubbleId(const std::int32_t bubbleId) -> Async::Future<void> {
    return setSingleNumSetting(kSettingKeyVasBubble, (std::max) (bubbleId, 0));
}

auto NtEngineServiceBackend::setPersonalizedBubbleSwitch(const bool enable) -> Async::Future<void> {
    return setSingleNumSetting(kSettingKeyPersonalizedBubble, enable ? 1 : 2);
}

auto NtEngineServiceBackend::setSelfFontId(const std::int32_t fontId) -> Async::Future<void> {
    return setSingleNumSetting(kSettingKeyFont, (std::max) (fontId, 0));
}

auto NtEngineServiceBackend::setUseMyFontSwitch(const bool enable) -> Async::Future<void> {
    return setSingleNumSetting(kSettingKeyUseMyFont, enable ? 1 : 2);
}

auto NtEngineServiceBackend::getBatchZplanAvatarInfos(std::vector<std::int64_t> userUins)
        -> Async::Future<std::vector<Nt::ZplanAvatarInfo>> {
    std::vector<std::int64_t>        orderedUins;
    std::unordered_set<std::int64_t> seen;
    for (const auto u: userUins) {
        if (u > 0 && seen.insert(u).second) {
            orderedUins.push_back(u);
        }
    }
    if (orderedUins.empty()) {
        co_return std::vector<Nt::ZplanAvatarInfo>{};
    }

    auto                                          uidMapRes = co_await resolveUids(orderedUins);
    std::vector<std::string>                      uids;
    std::unordered_map<std::string, std::int64_t> uidToUin;
    if (uidMapRes) {
        for (const auto u: orderedUins) {
            const auto key = std::to_string(u);
            if (const auto it = uidMapRes->find(key); it != uidMapRes->end() && !it->second.empty()) {
                uidToUin.emplace(it->second, u);
                uids.push_back(it->second);
            }
        }
    }
    if (uids.empty()) {
        co_return std::vector<Nt::ZplanAvatarInfo>{};
    }

    if (NtSessionBridge::instance().isSessionReady()) {
        auto wrapperRes = co_await callKernel<std::vector<Nt::ZplanAvatarInfo>>(
                "ProfileService",
                "getZplanAvatarInfos",
                [uids](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringArray(iso, ctx, uids));
                },
                [uidToUin](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    std::vector<Nt::ZplanAvatarInfo> out;
                    auto                             src = val;
                    if (val->IsObject() && !val->IsMap()) {
                        if (const auto inner = getProp(ctx, val.As<v8::Object>(), "infos");
                            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject() || inner->IsArray())) {
                            src = inner;
                        }
                    }
                    if (src->IsArray()) {
                        const auto arr = src.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> ev;
                            if (!arr->Get(ctx, i).ToLocal(&ev) || !ev->IsObject()) {
                                continue;
                            }
                            const auto eo   = ev.As<v8::Object>();
                            auto       uid  = toUtf8(iso, getProp(ctx, eo, "uid"));
                            const auto info = getProp(ctx, eo, "info");
                            const auto raw  = info->IsString() ? toUtf8(iso, info) : v8ToJson(iso, ctx, eo).dump();
                            const auto it   = uidToUin.find(uid);
                            out.push_back(Nt::ZplanAvatarInfo{
                                    .uin         = it != uidToUin.end() ? it->second : 0,
                                    .uid         = std::move(uid),
                                    .rawInfoJson = raw,
                            });
                        }
                    } else {
                        forEachV8MapOrObject(iso, ctx, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
                            if (k == "result" || k == "errMsg") {
                                return;
                            }
                            const auto raw = v->IsString() ? toUtf8(iso, v) : v8ToJson(iso, ctx, v).dump();
                            const auto it  = uidToUin.find(k);
                            out.push_back(Nt::ZplanAvatarInfo{
                                    .uin         = it != uidToUin.end() ? it->second : 0,
                                    .uid         = k,
                                    .rawInfoJson = raw,
                            });
                        });
                    }
                    return out;
                },
                false);
        if (wrapperRes && !wrapperRes->empty()) {
            co_return std::move(*wrapperRes);
        }
    }

    auto pktRes = co_await PacketFallback::queryZplanAvatarInfos0x114b_0(std::move(uids));
    if (!pktRes) {
        co_return unexpected(pktRes.error());
    }
    for (auto& item: *pktRes) {
        if (item.uin <= 0) {
            if (const auto it = uidToUin.find(item.uid); it != uidToUin.end()) {
                item.uin = it->second;
            }
        }
    }
    co_return std::move(*pktRes);
}

auto NtEngineServiceBackend::getZplanAvatarInfo(const std::int64_t userUin)
        -> Async::Future<std::optional<Nt::ZplanAvatarInfo>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    auto list = co_await getBatchZplanAvatarInfos({userUin});
    if (!list) {
        co_return unexpected(list.error());
    }
    if (list->empty()) {
        co_return std::nullopt;
    }
    co_return std::move(list->front());
}

auto NtEngineServiceBackend::getAiAvatarCategories(const bool forceFetch) -> Async::Future<std::string> {
    return callKernel<std::string>(
            "ProfileService",
            "getAiAvatarCategoryInfos",
            [forceFetch](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Object::New(iso));
                args.emplace_back(v8::Boolean::New(iso, forceFetch));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return v8ToJson(iso, ctx, val).dump();
            },
            false);
}

auto NtEngineServiceBackend::getProfileLikeResources(std::vector<std::string> scids)
        -> Async::Future<std::vector<Nt::ProfileLikeResourceInfo>> {
    std::vector<std::string> normalized;
    normalized.reserve(scids.size());
    for (auto& s: scids) {
        if (s.empty()) {
            continue;
        }
        if (s.find('.') == std::string::npos) {
            normalized.push_back(std::format("praise.android.{}.config.zip", s));
        } else {
            normalized.push_back(std::move(s));
        }
    }
    if (normalized.empty()) {
        co_return std::vector<Nt::ProfileLikeResourceInfo>{};
    }
    co_return co_await PacketFallback::queryProfileLikeResources0xd14_1(std::move(normalized));
}

auto NtEngineServiceBackend::getCurrentTheme() -> Async::Future<Nt::SkinThemeInfo> {
    return callKernel<Nt::SkinThemeInfo>(
            "SkinService",
            "getThemeInfo",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return val->IsObject() ? parseSkinThemeInfoV8(iso, ctx, val.As<v8::Object>()) : Nt::SkinThemeInfo{};
            },
            false);
}

auto NtEngineServiceBackend::getThemeHistory() -> Async::Future<std::vector<Nt::SkinThemeInfo>> {
    return callKernel<std::vector<Nt::SkinThemeInfo>>(
            "SkinService",
            "getThemeHistory",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseThemeArrayV8(iso, ctx, val, {"themeHistory", "historyList", "themes", "list"});
            },
            false);
}

auto NtEngineServiceBackend::getSystemThemes() -> Async::Future<std::vector<Nt::SkinThemeInfo>> {
    return callKernel<std::vector<Nt::SkinThemeInfo>>(
            "SkinService",
            "getSystemThemeList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseThemeArrayV8(iso, ctx, val, {"systemThemeList", "themeList", "themes", "list"});
            },
            false);
}

auto NtEngineServiceBackend::getSystemThemePackages() -> Async::Future<std::vector<Nt::SkinPackageInfo>> {
    return callKernel<std::vector<Nt::SkinPackageInfo>>(
            "SkinService",
            "getSystemThemePackageList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::SkinPackageInfo> out;
                auto                             arrVal = val;
                if (val->IsObject() && !val->IsArray()) {
                    const auto obj = val.As<v8::Object>();
                    for (const std::string_view k: {"systemThemePackageList", "packageList", "list"}) {
                        if (const auto sub = getProp(ctx, obj, k); !sub.IsEmpty() && sub->IsArray()) {
                            arrVal = sub;
                            break;
                        }
                    }
                }
                if (arrVal.IsEmpty() || !arrVal->IsArray()) {
                    return out;
                }
                const auto arr = arrVal.As<v8::Array>();
                out.reserve(arr->Length());
                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                    v8::Local<v8::Value> pv;
                    if (!arr->Get(ctx, i).ToLocal(&pv) || !pv->IsObject()) {
                        continue;
                    }
                    const auto          po = pv.As<v8::Object>();
                    Nt::SkinPackageInfo pkg{};
                    pkg.packageId = toUtf8(iso, getProp(ctx, po, "packageId"));
                    if (pkg.packageId.empty()) {
                        pkg.packageId = toUtf8(iso, getProp(ctx, po, "id"));
                    }
                    pkg.name = toUtf8(iso, getProp(ctx, po, "packageName"));
                    if (pkg.name.empty()) {
                        pkg.name = toUtf8(iso, getProp(ctx, po, "name"));
                    }
                    pkg.previewUrl = toUtf8(iso, getProp(ctx, po, "previewUrl"));
                    pkg.themes     = parseThemeArrayV8(iso, ctx, po, {"systemThemeList", "themeList", "themes"});
                    pkg.rawJson    = v8ToJson(iso, ctx, po).dump();
                    out.push_back(std::move(pkg));
                }
                return out;
            },
            false);
}

auto NtEngineServiceBackend::getTemplateThemes() -> Async::Future<std::vector<Nt::SkinThemeInfo>> {
    return callKernel<std::vector<Nt::SkinThemeInfo>>(
            "SkinService",
            "getTemplateThemeList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseThemeArrayV8(iso, ctx, val, {"templateThemeList", "themeList", "themes", "list"});
            },
            false);
}

auto NtEngineServiceBackend::setTheme(std::string themeId) -> Async::Future<void> {
    if (themeId.empty()) {
        return rejectedFuture<void>(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "themeId cannot be empty"));
    }
    return callKernelVoid("SkinService",
                          "setThemeInfo",
                          [themeId = std::move(themeId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, themeId));
                              args.emplace_back(v8::Undefined(iso));
                              args.emplace_back(v8::Undefined(iso));
                          });
}

auto NtEngineServiceBackend::previewTheme(std::string themeId) -> Async::Future<void> {
    if (themeId.empty()) {
        return rejectedFuture<void>(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "themeId cannot be empty"));
    }
    return callKernelVoid("SkinService",
                          "previewTheme",
                          [themeId = std::move(themeId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, themeId));
                              args.emplace_back(v8::Undefined(iso));
                              args.emplace_back(v8::Undefined(iso));
                          });
}

auto NtEngineServiceBackend::setCustomPrimaryColor(std::string themeId, std::string primaryColor)
        -> Async::Future<void> {
    if (themeId.empty() || primaryColor.empty()) {
        return rejectedFuture<void>(makeError(
                ErrorCategory::General, CommonErrorCode::InvalidArgument, "themeId and primaryColor cannot be empty"));
    }
    return callKernelVoid("SkinService",
                          "setTemplateCustomPrimaryColor",
                          [themeId = std::move(themeId), primaryColor = std::move(primaryColor)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, themeId));
                              args.emplace_back(v8Str(iso, primaryColor));
                          });
}

auto NtEngineServiceBackend::getThemeFromImage(std::string imagePath) -> Async::Future<Nt::SkinThemeInfo> {
    if (imagePath.empty()) {
        return rejectedFuture<Nt::SkinThemeInfo>(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "imagePath cannot be empty"));
    }
    return callKernel<Nt::SkinThemeInfo>(
            "SkinService",
            "getThemeInfoFromImage",
            [imagePath = std::move(imagePath)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, imagePath));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return val->IsObject() ? parseSkinThemeInfoV8(iso, ctx, val.As<v8::Object>()) : Nt::SkinThemeInfo{};
            },
            false);
}

auto NtEngineServiceBackend::getRecommendAioColors(std::string baseColor, const std::int32_t count)
        -> Async::Future<std::vector<std::string>> {
    return callKernel<std::vector<std::string>>(
            "SkinService",
            "getRecommendAIOColor",
            [baseColor = std::move(baseColor),
             count](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, baseColor));
                args.emplace_back(v8::Integer::New(iso, (std::max) (count, 1)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseColorStringListV8(iso, ctx, val);
            },
            false);
}

auto NtEngineServiceBackend::getRecommendBubbleColors(std::string baseColor, const std::int32_t count)
        -> Async::Future<std::vector<std::string>> {
    return callKernel<std::vector<std::string>>(
            "SkinService",
            "getRecommendBubbleColor",
            [baseColor = std::move(baseColor),
             count](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, baseColor));
                args.emplace_back(v8::Integer::New(iso, (std::max) (count, 1)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseColorStringListV8(iso, ctx, val);
            },
            false);
}

auto NtEngineServiceBackend::getGroupUpgradeQuotas(const bool forceRefresh)
        -> Async::Future<Nt::GroupUpgradeQuotaInfo> {
    if (NtSessionBridge::instance().isSessionReady()) {
        auto wrapperRes = co_await callKernel<Nt::GroupUpgradeQuotaInfo>(
                "VasGroupService",
                forceRefresh ? "refreshUserQuotas" : "getUserQuotas",
                [forceRefresh](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    if (!forceRefresh) {
                        args.emplace_back(v8::Boolean::New(iso, false));
                    }
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    return val->IsObject() ? parseGroupUpgradeQuotasV8(iso, ctx, val.As<v8::Object>())
                                           : Nt::GroupUpgradeQuotaInfo{};
                });
        if (wrapperRes && (!wrapperRes->quotas.empty() || !wrapperRes->lhQuotas.empty())) {
            co_return std::move(*wrapperRes);
        }
    }
    co_return co_await PacketFallback::queryVasGroupQuotas0x96a7_1();
}

auto NtEngineServiceBackend::refreshGroupUpgradeQuotas() -> Async::Future<void> {
    if (NtSessionBridge::instance().isSessionReady()) {
        if (const auto res = co_await callKernelVoid(
                    "VasGroupService",
                    "refreshUserQuotas",
                    [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
            res) {
            co_return;
        }
    }
    if (auto pkt = co_await PacketFallback::queryVasGroupQuotas0x96a7_1(); !pkt) {
        throw std::runtime_error(pkt.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::upgradeGroup(const std::int64_t groupId, const std::int32_t levelType)
        -> Async::Future<void> {
    if (groupId <= 0) {
        return rejectedFuture<void>(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "groupId must be positive"));
    }
    return callKernelVoid(
            "VasGroupService",
            "upgradeGroupV2",
            [groupId, levelType](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Integer::New(iso, levelType));
            });
}

auto NtEngineServiceBackend::getGroupSkinInfo(const std::int64_t groupId) -> Async::Future<Nt::GroupSkinInfo> {
    return PacketFallback::queryGroupSkinInfo0x88d_0(groupId);
}

} // namespace CloverNT::Core::NtEngine
