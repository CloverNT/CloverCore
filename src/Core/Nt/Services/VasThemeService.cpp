#include <CloverNT/Core/Nt/Services/VasServiceInternal.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::VasDetail;

auto VasService::getSelfVasSettings() const -> Async::Future<SelfVasSettings> {
    if (NtSessionBridge::instance().isSessionReady()) {
        auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<>>(
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Async::Future<>>& p) {
                    const auto setSvc = ResolveKernelService(iso, ctx, "SettingService");
                    if (setSvc.IsEmpty()) {
                        Async::Promise<> imm;
                        imm.resolve();
                        p.resolve(imm.future());
                        return;
                    }
                    auto [settingsFut, cancelWait] = NtEventRouter::instance().awaitNumSettings(iso, ctx, 1500);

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
                    if (const auto res = CallMethod(ctx, setSvc, "getSettingForNum", args); res && !res->IsEmpty()) {
                        AttachV8PromiseContinuation(
                                iso,
                                ctx,
                                *res,
                                [iso](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                                    auto src = v;
                                    if (src->IsObject() && !src->IsMap()) {
                                        if (const auto inner = GetProperty(c, src.As<v8::Object>(), "setting");
                                            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
                                            src = inner;
                                        }
                                    }
                                    std::unordered_map<std::int32_t, std::int32_t> patch;
                                    ForEachV8MapOrObject(
                                            iso, c, src, [&](const std::string& k, const v8::Local<v8::Value> sv) {
                                                if (std::int32_t kn = 0;
                                                    std::from_chars(k.data(), k.data() + k.size(), kn).ec ==
                                                    std::errc{}) {
                                                    patch[kn] = ToInt32(c, sv, 0);
                                                }
                                            });
                                    if (!patch.empty()) {
                                        NtEventRouter::instance().fulfillNumSettings(patch);
                                    }
                                },
                                [cancelWait](const std::string& err) {
                                    cancelWait(
                                            MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                                });
                    } else if (!res) {
                        cancelWait(res.error());
                    }
                    p.resolve(std::move(settingsFut));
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
    co_return SelfVasSettings{
            .bubbleId                  = lookupOr(kSettingKeyVasBubble, 0),
            .personalizedBubbleEnabled = lookupOr(kSettingKeyPersonalizedBubble, 1) != 2,
            .fontId                    = lookupOr(kSettingKeyFont, 0),
            .useMyFontEnabled          = lookupOr(kSettingKeyUseMyFont, 1) != 2,
            .fontSize                  = lookupOr(kSettingKeyFontSize, 2),
    };
}

auto VasService::getSelfBubbleId() const -> Async::Future<std::int32_t> {
    auto s = co_await getSelfVasSettings();
    if (!s) {
        co_return Unexpected(s.error());
    }
    co_return s->bubbleId;
}

auto VasService::setSelfBubbleId(const std::int32_t bubbleId) const -> Async::Future<> {
    return SetSingleNumSetting(kSettingKeyVasBubble, (std::max) (bubbleId, 0));
}

auto VasService::setPersonalizedBubbleSwitch(const bool enable) const -> Async::Future<> {
    return SetSingleNumSetting(kSettingKeyPersonalizedBubble, enable ? 1 : 2);
}

auto VasService::setSelfFontId(const std::int32_t fontId) const -> Async::Future<> {
    return SetSingleNumSetting(kSettingKeyFont, (std::max) (fontId, 0));
}

auto VasService::setUseMyFontSwitch(const bool enable) const -> Async::Future<> {
    return SetSingleNumSetting(kSettingKeyUseMyFont, enable ? 1 : 2);
}

auto VasService::getBatchZplanAvatarInfos(std::vector<std::int64_t> userUins) const
        -> Async::Future<std::vector<ZplanAvatarInfo>> {
    std::vector<std::int64_t>        orderedUins;
    std::unordered_set<std::int64_t> seen;
    for (const auto u: userUins) {
        if (u > 0 && seen.insert(u).second) {
            orderedUins.push_back(u);
        }
    }
    if (orderedUins.empty()) {
        co_return std::vector<ZplanAvatarInfo>{};
    }

    auto                                          uidMapRes = co_await Client().user().resolveUids(orderedUins);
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
        co_return std::vector<ZplanAvatarInfo>{};
    }

    if (NtSessionBridge::instance().isSessionReady()) {
        auto wrapperRes = co_await CallKernel<std::vector<ZplanAvatarInfo>>(
                "ProfileService",
                "getZplanAvatarInfos",
                [uids](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8StringArray(iso, ctx, uids));
                },
                [uidToUin](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    std::vector<ZplanAvatarInfo> out;
                    auto                         src = val;
                    if (val->IsObject() && !val->IsMap()) {
                        if (const auto inner = GetProperty(ctx, val.As<v8::Object>(), "infos");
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
                            auto       uid  = ToUtf8(iso, GetProperty(ctx, eo, "uid"));
                            const auto info = GetProperty(ctx, eo, "info");
                            const auto raw  = info->IsString() ? ToUtf8(iso, info) : V8ToJson(iso, ctx, eo).dump();
                            const auto it   = uidToUin.find(uid);
                            out.push_back(ZplanAvatarInfo{
                                    .uin         = it != uidToUin.end() ? it->second : 0,
                                    .uid         = std::move(uid),
                                    .rawInfoJson = raw,
                            });
                        }
                    } else {
                        ForEachV8MapOrObject(iso, ctx, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
                            if (k == "result" || k == "errMsg") {
                                return;
                            }
                            const auto raw = v->IsString() ? ToUtf8(iso, v) : V8ToJson(iso, ctx, v).dump();
                            const auto it  = uidToUin.find(k);
                            out.push_back(ZplanAvatarInfo{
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

    auto pktRes = co_await Protocol::QueryZplanAvatarInfos0x114b_0(std::move(uids));
    if (!pktRes) {
        co_return Unexpected(pktRes.error());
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

auto VasService::getZplanAvatarInfo(const std::int64_t userUin) const -> Async::Future<std::optional<ZplanAvatarInfo>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    auto list = co_await getBatchZplanAvatarInfos({userUin});
    if (!list) {
        co_return Unexpected(list.error());
    }
    if (list->empty()) {
        co_return std::nullopt;
    }
    co_return std::move(list->front());
}

auto VasService::getAiAvatarCategories(const bool forceFetch) const -> Async::Future<std::string> {
    return CallKernel<std::string>(
            "ProfileService",
            "getAiAvatarCategoryInfos",
            [forceFetch](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Object::New(iso));
                args.emplace_back(v8::Boolean::New(iso, forceFetch));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return V8ToJson(iso, ctx, val).dump();
            },
            false);
}

auto VasService::getProfileLikeResources(std::vector<std::string> scids) const
        -> Async::Future<std::vector<ProfileLikeResourceInfo>> {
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
        co_return std::vector<ProfileLikeResourceInfo>{};
    }
    co_return co_await Protocol::QueryProfileLikeResources0xd14_1(std::move(normalized));
}

auto VasService::getCurrentTheme() const -> Async::Future<SkinThemeInfo> {
    return CallKernel<SkinThemeInfo>(
            "SkinService",
            "getThemeInfo",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return val->IsObject() ? ParseSkinThemeInfoV8(iso, ctx, val.As<v8::Object>()) : SkinThemeInfo{};
            },
            false);
}

auto VasService::getThemeHistory() const -> Async::Future<std::vector<SkinThemeInfo>> {
    return CallKernel<std::vector<SkinThemeInfo>>(
            "SkinService",
            "getThemeHistory",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ParseThemeArrayV8(iso, ctx, val, {"themeHistory", "historyList", "themes", "list"});
            },
            false);
}

auto VasService::getSystemThemes() const -> Async::Future<std::vector<SkinThemeInfo>> {
    return CallKernel<std::vector<SkinThemeInfo>>(
            "SkinService",
            "getSystemThemeList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ParseThemeArrayV8(iso, ctx, val, {"systemThemeList", "themeList", "themes", "list"});
            },
            false);
}

auto VasService::getSystemThemePackages() const -> Async::Future<std::vector<SkinPackageInfo>> {
    return CallKernel<std::vector<SkinPackageInfo>>(
            "SkinService",
            "getSystemThemePackageList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<SkinPackageInfo> out;
                auto                         arrVal = val;
                if (val->IsObject() && !val->IsArray()) {
                    const auto obj = val.As<v8::Object>();
                    for (const std::string_view k: {"systemThemePackageList", "packageList", "list"}) {
                        if (const auto sub = GetProperty(ctx, obj, k); !sub.IsEmpty() && sub->IsArray()) {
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
                    const auto      po = pv.As<v8::Object>();
                    SkinPackageInfo pkg{};
                    pkg.packageId = ToUtf8(iso, GetProperty(ctx, po, "packageId"));
                    if (pkg.packageId.empty()) {
                        pkg.packageId = ToUtf8(iso, GetProperty(ctx, po, "id"));
                    }
                    pkg.name = ToUtf8(iso, GetProperty(ctx, po, "packageName"));
                    if (pkg.name.empty()) {
                        pkg.name = ToUtf8(iso, GetProperty(ctx, po, "name"));
                    }
                    pkg.previewUrl = ToUtf8(iso, GetProperty(ctx, po, "previewUrl"));
                    pkg.themes     = ParseThemeArrayV8(iso, ctx, po, {"systemThemeList", "themeList", "themes"});
                    pkg.rawJson    = V8ToJson(iso, ctx, po).dump();
                    out.push_back(std::move(pkg));
                }
                return out;
            },
            false);
}

auto VasService::getTemplateThemes() const -> Async::Future<std::vector<SkinThemeInfo>> {
    return CallKernel<std::vector<SkinThemeInfo>>(
            "SkinService",
            "getTemplateThemeList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ParseThemeArrayV8(iso, ctx, val, {"templateThemeList", "themeList", "themes", "list"});
            },
            false);
}

auto VasService::setTheme(std::string themeId) const -> Async::Future<> {
    if (themeId.empty()) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "themeId cannot be empty"));
    }
    return CallKernelVoid("SkinService",
                          "setThemeInfo",
                          [themeId = std::move(themeId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, themeId));
                              args.emplace_back(v8::Undefined(iso));
                              args.emplace_back(v8::Undefined(iso));
                          });
}

auto VasService::previewTheme(std::string themeId) const -> Async::Future<> {
    if (themeId.empty()) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "themeId cannot be empty"));
    }
    return CallKernelVoid("SkinService",
                          "previewTheme",
                          [themeId = std::move(themeId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, themeId));
                              args.emplace_back(v8::Undefined(iso));
                              args.emplace_back(v8::Undefined(iso));
                          });
}

auto VasService::setCustomPrimaryColor(std::string themeId, std::string primaryColor) const -> Async::Future<> {
    if (themeId.empty() || primaryColor.empty()) {
        return Async::Future<>::rejected(MakeError(
                ErrorCategory::General, CommonErrorCode::InvalidArgument, "themeId and primaryColor cannot be empty"));
    }
    return CallKernelVoid("SkinService",
                          "setTemplateCustomPrimaryColor",
                          [themeId = std::move(themeId), primaryColor = std::move(primaryColor)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, themeId));
                              args.emplace_back(V8Str(iso, primaryColor));
                          });
}

auto VasService::getThemeFromImage(std::string imagePath) const -> Async::Future<SkinThemeInfo> {
    if (imagePath.empty()) {
        return Async::Future<SkinThemeInfo>::rejected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "imagePath cannot be empty"));
    }
    return CallKernel<SkinThemeInfo>(
            "SkinService",
            "getThemeInfoFromImage",
            [imagePath = std::move(imagePath)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, imagePath));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> Expected<SkinThemeInfo> {
                if (val.IsEmpty() || !val->IsObject()) {
                    return Unexpected(MakeError(ErrorCategory::General,
                                                CommonErrorCode::OperationFailed,
                                                "getThemeInfoFromImage: bad result"));
                }
                const auto o  = val.As<v8::Object>();
                const auto ti = GetProperty(ctx, o, "themeInfo");
                if (ti.IsEmpty() || !ti->IsObject() || ti->IsArray()) {
                    const auto rc = ToInt32(ctx, GetProperty(ctx, o, "result"), -1);
                    return Unexpected(MakeError(ErrorCategory::General,
                                                CommonErrorCode::OperationFailed,
                                                std::format("getThemeInfoFromImage failed (result={})", rc),
                                                rc));
                }
                return ParseSkinThemeInfoV8(iso, ctx, ti.As<v8::Object>());
            },
            false);
}

auto VasService::getRecommendAioColors(std::string baseColor, const std::int32_t count) const
        -> Async::Future<std::vector<std::string>> {
    return CallKernel<std::vector<std::string>>(
            "SkinService",
            "getRecommendAIOColor",
            [baseColor = std::move(baseColor),
             count](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, baseColor));
                args.emplace_back(v8::Integer::New(iso, (std::max) (count, 1)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ParseColorStringListV8(iso, ctx, val);
            },
            false);
}

auto VasService::getRecommendBubbleColors(std::string baseColor, const std::int32_t count) const
        -> Async::Future<std::vector<std::string>> {
    return CallKernel<std::vector<std::string>>(
            "SkinService",
            "getRecommendBubbleColor",
            [baseColor = std::move(baseColor),
             count](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, baseColor));
                args.emplace_back(v8::Integer::New(iso, (std::max) (count, 1)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ParseColorStringListV8(iso, ctx, val);
            },
            false);
}

auto VasService::getGroupUpgradeQuotas(const bool forceRefresh) const -> Async::Future<GroupUpgradeQuotaInfo> {
    if (NtSessionBridge::instance().isSessionReady()) {
        auto wrapperRes = co_await CallKernel<GroupUpgradeQuotaInfo>(
                "VasGroupService",
                forceRefresh ? "refreshUserQuotas" : "getUserQuotas",
                [forceRefresh](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    if (!forceRefresh) {
                        args.emplace_back(v8::Boolean::New(iso, false));
                    }
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    return val->IsObject() ? ParseGroupUpgradeQuotasV8(iso, ctx, val.As<v8::Object>())
                                           : GroupUpgradeQuotaInfo{};
                });
        if (wrapperRes && (!wrapperRes->quotas.empty() || !wrapperRes->lhQuotas.empty())) {
            co_return std::move(*wrapperRes);
        }
    }
    co_return co_await Protocol::QueryVasGroupQuotas0x96a7_1();
}

auto VasService::refreshGroupUpgradeQuotas() const -> Async::Future<> {
    if (NtSessionBridge::instance().isSessionReady()) {
        if (const auto res = co_await CallKernelVoid(
                    "VasGroupService",
                    "refreshUserQuotas",
                    [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
            res) {
            co_return {};
        }
    }
    if (auto pkt = co_await Protocol::QueryVasGroupQuotas0x96a7_1(); !pkt) {
        co_return Unexpected(std::move(pkt).error());
    }
    co_return {};
}

auto VasService::upgradeGroup(const std::int64_t groupId, const std::int32_t levelType) const -> Async::Future<> {
    if (groupId <= 0) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "groupId must be positive"));
    }
    return CallKernel<void>(
            "VasGroupService",
            "upgradeGroupV2",
            [groupId, levelType](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8::Integer::New(iso, levelType));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) -> Expected<void> {
                const auto inner = (!val.IsEmpty() && val->IsObject())
                                           ? GetProperty(ctx, val.As<v8::Object>(), "result")
                                           : v8::Local<v8::Value>{};
                if (inner.IsEmpty() || !inner->IsObject() || inner->IsArray()) {
                    return Unexpected(MakeError(
                            ErrorCategory::General, CommonErrorCode::OperationFailed, "upgradeGroupV2: bad result"));
                }
                const auto o = inner.As<v8::Object>();
                if (const auto url = ToUtf8(iso, GetProperty(ctx, o, "verifyUrl")); !url.empty()) {
                    return Unexpected(MakeError(
                            ErrorCategory::General, CommonErrorCode::OperationFailed, "verification required: " + url));
                }
                if (!ToBool(iso, GetProperty(ctx, o, "success"), false)) {
                    return Unexpected(MakeError(
                            ErrorCategory::General, CommonErrorCode::OperationFailed, "upgradeGroupV2 not success"));
                }
                return {};
            },
            NtCallOptions{.policy = NtPolicy::extraCodePaths<"result.result">});
}

auto VasService::getGroupSkinInfo(const std::int64_t groupId) const -> Async::Future<GroupSkinInfo> {
    return Protocol::QueryGroupSkinInfo0x88d_0(groupId);
}

} // namespace CloverNT::Nt
