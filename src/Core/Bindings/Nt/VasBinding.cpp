#include <CloverNT/Core/Bindings/Nt/VasBinding.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

namespace {

    [[nodiscard]] auto UnwrapUinParams(const std::vector<UinParam>& params) -> std::vector<std::int64_t> {
        std::vector<std::int64_t> out;
        out.reserve(params.size());
        for (const auto& p: params) {
            out.push_back(p.value);
        }
        return out;
    }

} // namespace

auto ParseJsVasMaterialQueryItem(Alka::ConvertCtx& cx, const v8::Local<v8::Value> value)
        -> Alka::Result<CloverNT::Nt::VasMaterialQueryItem> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(Alka::ConvertError{"VasMaterialQueryItem must be an object"});
    }
    const auto obj     = value.As<v8::Object>();
    const auto scidVal = Nt::GetProperty(cx.mContext, obj, "scid");
    if (scidVal.IsEmpty() || !scidVal->IsString()) {
        return std::unexpected(Alka::ConvertError{"VasMaterialQueryItem.scid must be a string"});
    }
    const auto bidVal = Nt::GetProperty(cx.mContext, obj, "bid");
    const auto verVal = Nt::GetProperty(cx.mContext, obj, "curVersion");
    return CloverNT::Nt::VasMaterialQueryItem{
            .bid        = Nt::ToInt64(cx.mContext, bidVal, 0),
            .scid       = Nt::ToUtf8(cx.mIsolate, scidVal),
            .curVersion = (!verVal.IsEmpty() && verVal->IsString()) ? Nt::ToUtf8(cx.mIsolate, verVal) : std::string{},
    };
}

auto ToJsVasMaterialQueryItem(Alka::ConvertCtx& cx, const CloverNT::Nt::VasMaterialQueryItem& value)
        -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    Nt::SetPropertyInt(cx.mContext, obj, "bid", value.bid);
    Nt::SetPropertyStr(cx.mContext, obj, "scid", value.scid);
    if (!value.curVersion.empty()) {
        Nt::SetPropertyStr(cx.mContext, obj, "curVersion", value.curVersion);
    }
    return obj;
}

auto NtVasApi::getUserVasInfo(const UinParam userUin, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<CloverNT::Nt::UserVasInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getUserVasInfo(userUin.value, forceRefresh.value_or(false)));
}

auto NtVasApi::getUserVasInfoByUid(std::string uid, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<CloverNT::Nt::UserVasInfo>> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().vas().getUserVasInfoByUid(std::move(uid), forceRefresh.value_or(false)));
}

auto NtVasApi::getBatchUserVasInfo(const std::vector<UinParam> userUins, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::vector<CloverNT::Nt::UserVasInfo>> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().vas().getBatchUserVasInfo(UnwrapUinParams(userUins), forceRefresh.value_or(false)));
}

auto NtVasApi::getVipUserData(const UinParam userUin) const
        -> Alka::Promise<std::optional<CloverNT::Nt::VasVipUserData>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getVipUserData(userUin.value));
}

auto NtVasApi::getBatchVipUserData(const std::vector<UinParam> userUins) const
        -> Alka::Promise<std::vector<CloverNT::Nt::VasVipUserData>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getBatchVipUserData(UnwrapUinParams(userUins)));
}

auto NtVasApi::getAvatarPendantResource(const UinParam pendantId, const std::optional<bool> download) const
        -> Alka::Promise<CloverNT::Nt::AvatarPendantResourceInfo> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().vas().getAvatarPendantResource(pendantId.value, download.value_or(false)));
}

auto NtVasApi::getUserAvatarPendant(const UinParam userUin, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<CloverNT::Nt::AvatarPendantResourceInfo>> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().vas().getUserAvatarPendant(userUin.value, forceRefresh.value_or(false)));
}

auto NtVasApi::getBubbleResource(const std::int32_t bubbleId, const std::optional<bool> download) const
        -> Alka::Promise<CloverNT::Nt::BubbleResourceInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getBubbleResource(bubbleId, download.value_or(false)));
}

auto NtVasApi::getNameplateResource(const std::int32_t        nameplateId,
                                    const std::optional<bool> isAlphabetDiy,
                                    const std::optional<bool> preferAvif,
                                    const std::optional<bool> download) const
        -> Alka::Promise<CloverNT::Nt::NameplateResourceInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getNameplateResource(
            nameplateId, isAlphabetDiy.value_or(false), preferAvif.value_or(true), download.value_or(false)));
}

auto NtVasApi::queryMaterialUrls(std::vector<CloverNT::Nt::VasMaterialQueryItem> items) const
        -> Alka::Promise<std::vector<CloverNT::Nt::VasMaterialUrlInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().queryMaterialUrls(std::move(items)));
}

auto NtVasApi::getMaterialLocalInfo(const std::int64_t bid, std::string scid) const
        -> Alka::Promise<CloverNT::Nt::VasMaterialLocalInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getMaterialLocalInfo(bid, std::move(scid)));
}

auto NtVasApi::downloadMaterial(const std::int64_t         bid,
                                std::string                scid,
                                std::optional<std::string> savePath,
                                const std::optional<bool>  forceUpdate) const
        -> Alka::Promise<CloverNT::Nt::VasMaterialLocalInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().downloadMaterial(
            bid, std::move(scid), std::move(savePath).value_or(std::string{}), forceUpdate.value_or(false)));
}

auto NtVasApi::getSelfVasSettings() const -> Alka::Promise<CloverNT::Nt::SelfVasSettings> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getSelfVasSettings());
}

auto NtVasApi::getSelfBubbleId() const -> Alka::Promise<std::int32_t> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getSelfBubbleId());
}

auto NtVasApi::setSelfBubbleId(const std::int32_t bubbleId) const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().setSelfBubbleId(bubbleId));
}

auto NtVasApi::setPersonalizedBubbleSwitch(const bool enable) const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().setPersonalizedBubbleSwitch(enable));
}

auto NtVasApi::setSelfFontId(const std::int32_t fontId) const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().setSelfFontId(fontId));
}

auto NtVasApi::setUseMyFontSwitch(const bool enable) const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().setUseMyFontSwitch(enable));
}

auto NtVasApi::getZplanAvatarInfo(const UinParam userUin) const
        -> Alka::Promise<std::optional<CloverNT::Nt::ZplanAvatarInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getZplanAvatarInfo(userUin.value));
}

auto NtVasApi::getBatchZplanAvatarInfos(const std::vector<UinParam> userUins) const
        -> Alka::Promise<std::vector<CloverNT::Nt::ZplanAvatarInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getBatchZplanAvatarInfos(UnwrapUinParams(userUins)));
}

auto NtVasApi::getAiAvatarCategories(const std::optional<bool> forceFetch) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getAiAvatarCategories(forceFetch.value_or(false)));
}

auto NtVasApi::getProfileLikeResources(std::vector<std::string> scids) const
        -> Alka::Promise<std::vector<CloverNT::Nt::ProfileLikeResourceInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getProfileLikeResources(std::move(scids)));
}

auto NtVasApi::getCurrentTheme() const -> Alka::Promise<CloverNT::Nt::SkinThemeInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getCurrentTheme());
}

auto NtVasApi::getThemeHistory() const -> Alka::Promise<std::vector<CloverNT::Nt::SkinThemeInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getThemeHistory());
}

auto NtVasApi::getSystemThemes() const -> Alka::Promise<std::vector<CloverNT::Nt::SkinThemeInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getSystemThemes());
}

auto NtVasApi::getSystemThemePackages() const -> Alka::Promise<std::vector<CloverNT::Nt::SkinPackageInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getSystemThemePackages());
}

auto NtVasApi::getTemplateThemes() const -> Alka::Promise<std::vector<CloverNT::Nt::SkinThemeInfo>> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getTemplateThemes());
}

auto NtVasApi::setTheme(std::string themeId) const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().setTheme(std::move(themeId)));
}

auto NtVasApi::previewTheme(std::string themeId) const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().previewTheme(std::move(themeId)));
}

auto NtVasApi::setCustomPrimaryColor(std::string themeId, std::string primaryColor) const -> Alka::Promise<> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().vas().setCustomPrimaryColor(std::move(themeId), std::move(primaryColor)));
}

auto NtVasApi::getThemeFromImage(std::string imagePath) const -> Alka::Promise<CloverNT::Nt::SkinThemeInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getThemeFromImage(std::move(imagePath)));
}

auto NtVasApi::getRecommendAioColors(std::string baseColor, const std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<std::string>> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().vas().getRecommendAioColors(std::move(baseColor), count.value_or(5)));
}

auto NtVasApi::getRecommendBubbleColors(std::string baseColor, const std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<std::string>> {
    return FutureToJsPromise(
            CloverNT::Nt::Client().vas().getRecommendBubbleColors(std::move(baseColor), count.value_or(5)));
}

auto NtVasApi::getGroupUpgradeQuotas(const std::optional<bool> forceRefresh) const
        -> Alka::Promise<CloverNT::Nt::GroupUpgradeQuotaInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getGroupUpgradeQuotas(forceRefresh.value_or(false)));
}

auto NtVasApi::refreshGroupUpgradeQuotas() const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().refreshGroupUpgradeQuotas());
}

auto NtVasApi::upgradeGroup(const UinParam groupId, const std::int32_t levelType) const -> Alka::Promise<> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().upgradeGroup(groupId.value, levelType));
}

auto NtVasApi::getGroupSkinInfo(const UinParam groupId) const -> Alka::Promise<CloverNT::Nt::GroupSkinInfo> {
    return FutureToJsPromise(CloverNT::Nt::Client().vas().getGroupSkinInfo(groupId.value));
}

} // namespace CloverNT::Core::Bindings
