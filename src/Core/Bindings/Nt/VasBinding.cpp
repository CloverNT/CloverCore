#include <CloverNT/Core/Bindings/Nt/VasBinding.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

namespace {

    [[nodiscard]] auto unwrapUinParams(const std::vector<UinParam>& params) -> std::vector<std::int64_t> {
        std::vector<std::int64_t> out;
        out.reserve(params.size());
        for (const auto& p: params) {
            out.push_back(p.value);
        }
        return out;
    }

} // namespace

auto parseJsVasMaterialQueryItem(Alka::ConvertCtx& cx, const v8::Local<v8::Value> value)
        -> Alka::Result<Nt::VasMaterialQueryItem> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(Alka::ConvertError{"VasMaterialQueryItem must be an object"});
    }
    const auto obj     = value.As<v8::Object>();
    const auto scidVal = NtEngine::getProp(cx.mContext, obj, "scid");
    if (scidVal.IsEmpty() || !scidVal->IsString()) {
        return std::unexpected(Alka::ConvertError{"VasMaterialQueryItem.scid must be a string"});
    }
    const auto bidVal = NtEngine::getProp(cx.mContext, obj, "bid");
    const auto verVal = NtEngine::getProp(cx.mContext, obj, "curVersion");
    return Nt::VasMaterialQueryItem{
            .bid  = NtEngine::toInt64(cx.mContext, bidVal, 0),
            .scid = NtEngine::toUtf8(cx.mIsolate, scidVal),
            .curVersion =
                    (!verVal.IsEmpty() && verVal->IsString()) ? NtEngine::toUtf8(cx.mIsolate, verVal) : std::string{},
    };
}

auto toJsVasMaterialQueryItem(Alka::ConvertCtx& cx, const Nt::VasMaterialQueryItem& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    NtEngine::setPropInt(cx.mContext, obj, "bid", value.bid);
    NtEngine::setPropStr(cx.mContext, obj, "scid", value.scid);
    if (!value.curVersion.empty()) {
        NtEngine::setPropStr(cx.mContext, obj, "curVersion", value.curVersion);
    }
    return obj;
}

auto NtVasApi::getUserVasInfo(const UinParam userUin, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<Nt::UserVasInfo>> {
    return futureToJsPromise(Nt::client().vas().getUserVasInfo(userUin.value, forceRefresh.value_or(false)));
}

auto NtVasApi::getUserVasInfoByUid(std::string uid, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<Nt::UserVasInfo>> {
    return futureToJsPromise(Nt::client().vas().getUserVasInfoByUid(std::move(uid), forceRefresh.value_or(false)));
}

auto NtVasApi::getBatchUserVasInfo(const std::vector<UinParam> userUins, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::vector<Nt::UserVasInfo>> {
    return futureToJsPromise(
            Nt::client().vas().getBatchUserVasInfo(unwrapUinParams(userUins), forceRefresh.value_or(false)));
}

auto NtVasApi::getVipUserData(const UinParam userUin) const -> Alka::Promise<std::optional<Nt::VasVipUserData>> {
    return futureToJsPromise(Nt::client().vas().getVipUserData(userUin.value));
}

auto NtVasApi::getBatchVipUserData(const std::vector<UinParam> userUins) const
        -> Alka::Promise<std::vector<Nt::VasVipUserData>> {
    return futureToJsPromise(Nt::client().vas().getBatchVipUserData(unwrapUinParams(userUins)));
}

auto NtVasApi::getAvatarPendantResource(const UinParam pendantId, const std::optional<bool> download) const
        -> Alka::Promise<Nt::AvatarPendantResourceInfo> {
    return futureToJsPromise(Nt::client().vas().getAvatarPendantResource(pendantId.value, download.value_or(false)));
}

auto NtVasApi::getUserAvatarPendant(const UinParam userUin, const std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<Nt::AvatarPendantResourceInfo>> {
    return futureToJsPromise(Nt::client().vas().getUserAvatarPendant(userUin.value, forceRefresh.value_or(false)));
}

auto NtVasApi::getBubbleResource(const std::int32_t bubbleId, const std::optional<bool> download) const
        -> Alka::Promise<Nt::BubbleResourceInfo> {
    return futureToJsPromise(Nt::client().vas().getBubbleResource(bubbleId, download.value_or(false)));
}

auto NtVasApi::getNameplateResource(const std::int32_t        nameplateId,
                                    const std::optional<bool> isAlphabetDiy,
                                    const std::optional<bool> preferAvif,
                                    const std::optional<bool> download) const
        -> Alka::Promise<Nt::NameplateResourceInfo> {
    return futureToJsPromise(Nt::client().vas().getNameplateResource(
            nameplateId, isAlphabetDiy.value_or(false), preferAvif.value_or(true), download.value_or(false)));
}

auto NtVasApi::queryMaterialUrls(std::vector<Nt::VasMaterialQueryItem> items) const
        -> Alka::Promise<std::vector<Nt::VasMaterialUrlInfo>> {
    return futureToJsPromise(Nt::client().vas().queryMaterialUrls(std::move(items)));
}

auto NtVasApi::getMaterialLocalInfo(const std::int64_t bid, std::string scid) const
        -> Alka::Promise<Nt::VasMaterialLocalInfo> {
    return futureToJsPromise(Nt::client().vas().getMaterialLocalInfo(bid, std::move(scid)));
}

auto NtVasApi::downloadMaterial(const std::int64_t         bid,
                                std::string                scid,
                                std::optional<std::string> savePath,
                                const std::optional<bool>  forceUpdate) const
        -> Alka::Promise<Nt::VasMaterialLocalInfo> {
    return futureToJsPromise(Nt::client().vas().downloadMaterial(
            bid, std::move(scid), std::move(savePath).value_or(std::string{}), forceUpdate.value_or(false)));
}

auto NtVasApi::getSelfVasSettings() const -> Alka::Promise<Nt::SelfVasSettings> {
    return futureToJsPromise(Nt::client().vas().getSelfVasSettings());
}

auto NtVasApi::getSelfBubbleId() const -> Alka::Promise<std::int32_t> {
    return futureToJsPromise(Nt::client().vas().getSelfBubbleId());
}

auto NtVasApi::setSelfBubbleId(const std::int32_t bubbleId) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().setSelfBubbleId(bubbleId));
}

auto NtVasApi::setPersonalizedBubbleSwitch(const bool enable) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().setPersonalizedBubbleSwitch(enable));
}

auto NtVasApi::setSelfFontId(const std::int32_t fontId) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().setSelfFontId(fontId));
}

auto NtVasApi::setUseMyFontSwitch(const bool enable) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().setUseMyFontSwitch(enable));
}

auto NtVasApi::getZplanAvatarInfo(const UinParam userUin) const -> Alka::Promise<std::optional<Nt::ZplanAvatarInfo>> {
    return futureToJsPromise(Nt::client().vas().getZplanAvatarInfo(userUin.value));
}

auto NtVasApi::getBatchZplanAvatarInfos(const std::vector<UinParam> userUins) const
        -> Alka::Promise<std::vector<Nt::ZplanAvatarInfo>> {
    return futureToJsPromise(Nt::client().vas().getBatchZplanAvatarInfos(unwrapUinParams(userUins)));
}

auto NtVasApi::getAiAvatarCategories(const std::optional<bool> forceFetch) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().vas().getAiAvatarCategories(forceFetch.value_or(false)));
}

auto NtVasApi::getProfileLikeResources(std::vector<std::string> scids) const
        -> Alka::Promise<std::vector<Nt::ProfileLikeResourceInfo>> {
    return futureToJsPromise(Nt::client().vas().getProfileLikeResources(std::move(scids)));
}

auto NtVasApi::getCurrentTheme() const -> Alka::Promise<Nt::SkinThemeInfo> {
    return futureToJsPromise(Nt::client().vas().getCurrentTheme());
}

auto NtVasApi::getThemeHistory() const -> Alka::Promise<std::vector<Nt::SkinThemeInfo>> {
    return futureToJsPromise(Nt::client().vas().getThemeHistory());
}

auto NtVasApi::getSystemThemes() const -> Alka::Promise<std::vector<Nt::SkinThemeInfo>> {
    return futureToJsPromise(Nt::client().vas().getSystemThemes());
}

auto NtVasApi::getSystemThemePackages() const -> Alka::Promise<std::vector<Nt::SkinPackageInfo>> {
    return futureToJsPromise(Nt::client().vas().getSystemThemePackages());
}

auto NtVasApi::getTemplateThemes() const -> Alka::Promise<std::vector<Nt::SkinThemeInfo>> {
    return futureToJsPromise(Nt::client().vas().getTemplateThemes());
}

auto NtVasApi::setTheme(std::string themeId) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().setTheme(std::move(themeId)));
}

auto NtVasApi::previewTheme(std::string themeId) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().previewTheme(std::move(themeId)));
}

auto NtVasApi::setCustomPrimaryColor(std::string themeId, std::string primaryColor) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().setCustomPrimaryColor(std::move(themeId), std::move(primaryColor)));
}

auto NtVasApi::getThemeFromImage(std::string imagePath) const -> Alka::Promise<Nt::SkinThemeInfo> {
    return futureToJsPromise(Nt::client().vas().getThemeFromImage(std::move(imagePath)));
}

auto NtVasApi::getRecommendAioColors(std::string baseColor, const std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<std::string>> {
    return futureToJsPromise(Nt::client().vas().getRecommendAioColors(std::move(baseColor), count.value_or(5)));
}

auto NtVasApi::getRecommendBubbleColors(std::string baseColor, const std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<std::string>> {
    return futureToJsPromise(Nt::client().vas().getRecommendBubbleColors(std::move(baseColor), count.value_or(5)));
}

auto NtVasApi::getGroupUpgradeQuotas(const std::optional<bool> forceRefresh) const
        -> Alka::Promise<Nt::GroupUpgradeQuotaInfo> {
    return futureToJsPromise(Nt::client().vas().getGroupUpgradeQuotas(forceRefresh.value_or(false)));
}

auto NtVasApi::refreshGroupUpgradeQuotas() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().refreshGroupUpgradeQuotas());
}

auto NtVasApi::upgradeGroup(const UinParam groupId, const std::int32_t levelType) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().vas().upgradeGroup(groupId.value, levelType));
}

auto NtVasApi::getGroupSkinInfo(const UinParam groupId) const -> Alka::Promise<Nt::GroupSkinInfo> {
    return futureToJsPromise(Nt::client().vas().getGroupSkinInfo(groupId.value));
}

} // namespace CloverNT::Core::Modules::bridge
