#pragma once
#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/Records/VasRecords.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtVasApi : public Alka::Trackable {
public:
    NtVasApi() = default;

    [[nodiscard]] auto getUserVasInfo(UinParam userUin, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::optional<Nt::UserVasInfo>>;
    [[nodiscard]] auto getUserVasInfoByUid(std::string uid, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::optional<Nt::UserVasInfo>>;
    [[nodiscard]] auto getBatchUserVasInfo(std::vector<UinParam> userUins, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::vector<Nt::UserVasInfo>>;

    [[nodiscard]] auto getVipUserData(UinParam userUin) const -> Alka::Promise<std::optional<Nt::VasVipUserData>>;
    [[nodiscard]] auto getBatchVipUserData(std::vector<UinParam> userUins) const
            -> Alka::Promise<std::vector<Nt::VasVipUserData>>;

    [[nodiscard]] auto getAvatarPendantResource(UinParam pendantId, std::optional<bool> download) const
            -> Alka::Promise<Nt::AvatarPendantResourceInfo>;
    [[nodiscard]] auto getUserAvatarPendant(UinParam userUin, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::optional<Nt::AvatarPendantResourceInfo>>;
    [[nodiscard]] auto getBubbleResource(std::int32_t bubbleId, std::optional<bool> download) const
            -> Alka::Promise<Nt::BubbleResourceInfo>;
    [[nodiscard]] auto getNameplateResource(std::int32_t        nameplateId,
                                            std::optional<bool> isAlphabetDiy,
                                            std::optional<bool> preferAvif,
                                            std::optional<bool> download) const
            -> Alka::Promise<Nt::NameplateResourceInfo>;

    [[nodiscard]] auto queryMaterialUrls(std::vector<Nt::VasMaterialQueryItem> items) const
            -> Alka::Promise<std::vector<Nt::VasMaterialUrlInfo>>;
    [[nodiscard]] auto getMaterialLocalInfo(std::int64_t bid, std::string scid) const
            -> Alka::Promise<Nt::VasMaterialLocalInfo>;
    [[nodiscard]] auto downloadMaterial(std::int64_t               bid,
                                        std::string                scid,
                                        std::optional<std::string> savePath,
                                        std::optional<bool>        forceUpdate) const
            -> Alka::Promise<Nt::VasMaterialLocalInfo>;

    [[nodiscard]] auto getSelfVasSettings() const -> Alka::Promise<Nt::SelfVasSettings>;
    [[nodiscard]] auto getSelfBubbleId() const -> Alka::Promise<std::int32_t>;
    [[nodiscard]] auto setSelfBubbleId(std::int32_t bubbleId) const -> Alka::Promise<>;
    [[nodiscard]] auto setPersonalizedBubbleSwitch(bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto setSelfFontId(std::int32_t fontId) const -> Alka::Promise<>;
    [[nodiscard]] auto setUseMyFontSwitch(bool enable) const -> Alka::Promise<>;

    [[nodiscard]] auto getZplanAvatarInfo(UinParam userUin) const -> Alka::Promise<std::optional<Nt::ZplanAvatarInfo>>;
    [[nodiscard]] auto getBatchZplanAvatarInfos(std::vector<UinParam> userUins) const
            -> Alka::Promise<std::vector<Nt::ZplanAvatarInfo>>;
    [[nodiscard]] auto getAiAvatarCategories(std::optional<bool> forceFetch) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getProfileLikeResources(std::vector<std::string> scids) const
            -> Alka::Promise<std::vector<Nt::ProfileLikeResourceInfo>>;

    [[nodiscard]] auto getCurrentTheme() const -> Alka::Promise<Nt::SkinThemeInfo>;
    [[nodiscard]] auto getThemeHistory() const -> Alka::Promise<std::vector<Nt::SkinThemeInfo>>;
    [[nodiscard]] auto getSystemThemes() const -> Alka::Promise<std::vector<Nt::SkinThemeInfo>>;
    [[nodiscard]] auto getSystemThemePackages() const -> Alka::Promise<std::vector<Nt::SkinPackageInfo>>;
    [[nodiscard]] auto getTemplateThemes() const -> Alka::Promise<std::vector<Nt::SkinThemeInfo>>;
    [[nodiscard]] auto setTheme(std::string themeId) const -> Alka::Promise<>;
    [[nodiscard]] auto previewTheme(std::string themeId) const -> Alka::Promise<>;
    [[nodiscard]] auto setCustomPrimaryColor(std::string themeId, std::string primaryColor) const -> Alka::Promise<>;
    [[nodiscard]] auto getThemeFromImage(std::string imagePath) const -> Alka::Promise<Nt::SkinThemeInfo>;
    [[nodiscard]] auto getRecommendAioColors(std::string baseColor, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<std::string>>;
    [[nodiscard]] auto getRecommendBubbleColors(std::string baseColor, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<std::string>>;

    [[nodiscard]] auto getGroupUpgradeQuotas(std::optional<bool> forceRefresh) const
            -> Alka::Promise<Nt::GroupUpgradeQuotaInfo>;
    [[nodiscard]] auto refreshGroupUpgradeQuotas() const -> Alka::Promise<>;
    [[nodiscard]] auto upgradeGroup(UinParam groupId, std::int32_t levelType) const -> Alka::Promise<>;
    [[nodiscard]] auto getGroupSkinInfo(UinParam groupId) const -> Alka::Promise<Nt::GroupSkinInfo>;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtVasApi>
    : Class<CloverNT::Core::Modules::bridge::NtVasApi, "NtVasApi"> {
    using V                   = CloverNT::Core::Modules::bridge::NtVasApi;
    static constexpr auto doc = "QQNT VAS / dress-up service (avatar pendants, bubbles, nameplates, VIP data, SCUpdate "
                                "materials, themes, and group skins).";
    static constexpr auto members = Alka::members(
            Alka::method<&V::getUserVasInfo>(arg("userUin"), arg("forceRefresh")),
            Alka::method<&V::getUserVasInfoByUid>(arg("uid"), arg("forceRefresh")),
            Alka::method<&V::getBatchUserVasInfo>(arg("userUins"), arg("forceRefresh")),
            Alka::method<&V::getVipUserData>(arg("userUin")),
            Alka::method<&V::getBatchVipUserData>(arg("userUins")),
            Alka::method<&V::getAvatarPendantResource>(arg("pendantId"), arg("download")),
            Alka::method<&V::getUserAvatarPendant>(arg("userUin"), arg("forceRefresh")),
            Alka::method<&V::getBubbleResource>(arg("bubbleId"), arg("download")),
            Alka::method<&V::getNameplateResource>(
                    arg("nameplateId"), arg("isAlphabetDiy"), arg("preferAvif"), arg("download")),
            Alka::method<&V::queryMaterialUrls>(arg("items")),
            Alka::method<&V::getMaterialLocalInfo>(arg("bid"), arg("scid")),
            Alka::method<&V::downloadMaterial>(arg("bid"), arg("scid"), arg("savePath"), arg("forceUpdate")),
            Alka::method<&V::getSelfVasSettings>(),
            Alka::method<&V::getSelfBubbleId>(),
            Alka::method<&V::setSelfBubbleId>(arg("bubbleId")),
            Alka::method<&V::setPersonalizedBubbleSwitch>(arg("enable")),
            Alka::method<&V::setSelfFontId>(arg("fontId")),
            Alka::method<&V::setUseMyFontSwitch>(arg("enable")),
            Alka::method<&V::getZplanAvatarInfo>(arg("userUin")),
            Alka::method<&V::getBatchZplanAvatarInfos>(arg("userUins")),
            Alka::method<&V::getAiAvatarCategories>(arg("forceFetch")),
            Alka::method<&V::getProfileLikeResources>(arg("scids")),
            Alka::method<&V::getCurrentTheme>(),
            Alka::method<&V::getThemeHistory>(),
            Alka::method<&V::getSystemThemes>(),
            Alka::method<&V::getSystemThemePackages>(),
            Alka::method<&V::getTemplateThemes>(),
            Alka::method<&V::setTheme>(arg("themeId")),
            Alka::method<&V::previewTheme>(arg("themeId")),
            Alka::method<&V::setCustomPrimaryColor>(arg("themeId"), arg("primaryColor")),
            Alka::method<&V::getThemeFromImage>(arg("imagePath")),
            Alka::method<&V::getRecommendAioColors>(arg("baseColor"), arg("count")),
            Alka::method<&V::getRecommendBubbleColors>(arg("baseColor"), arg("count")),
            Alka::method<&V::getGroupUpgradeQuotas>(arg("forceRefresh")),
            Alka::method<&V::refreshGroupUpgradeQuotas>(),
            Alka::method<&V::upgradeGroup>(arg("groupId"), arg("levelType")),
            Alka::method<&V::getGroupSkinInfo>(arg("groupId")));
};
