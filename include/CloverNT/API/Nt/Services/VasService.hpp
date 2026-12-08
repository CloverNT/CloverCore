#pragma once
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API VasService {
public:
    [[nodiscard]] auto getUserVasInfo(std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<std::optional<UserVasInfo>>;
    [[nodiscard]] auto getUserVasInfoByUid(std::string uid, bool forceRefresh = false) const
            -> Async::Future<std::optional<UserVasInfo>>;
    [[nodiscard]] auto getBatchUserVasInfo(std::vector<std::int64_t> userUins, bool forceRefresh = false) const
            -> Async::Future<std::vector<UserVasInfo>>;

    [[nodiscard]] auto getVipUserData(std::int64_t userUin) const -> Async::Future<std::optional<VasVipUserData>>;
    [[nodiscard]] auto getBatchVipUserData(std::vector<std::int64_t> userUins) const
            -> Async::Future<std::vector<VasVipUserData>>;

    [[nodiscard]] auto getAvatarPendantResource(std::int64_t pendantId, bool download = false) const
            -> Async::Future<AvatarPendantResourceInfo>;
    [[nodiscard]] auto getUserAvatarPendant(std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<std::optional<AvatarPendantResourceInfo>>;
    [[nodiscard]] auto getBubbleResource(std::int32_t bubbleId, bool download = false) const
            -> Async::Future<BubbleResourceInfo>;
    [[nodiscard]] auto getNameplateResource(std::int32_t nameplateId,
                                            bool         isAlphabetDiy = false,
                                            bool         preferAvif    = true,
                                            bool download = false) const -> Async::Future<NameplateResourceInfo>;

    [[nodiscard]] auto queryMaterialUrls(std::vector<VasMaterialQueryItem> items) const
            -> Async::Future<std::vector<VasMaterialUrlInfo>>;
    [[nodiscard]] auto getMaterialLocalInfo(std::int64_t bid, std::string scid) const
            -> Async::Future<VasMaterialLocalInfo>;
    [[nodiscard]] auto
    downloadMaterial(std::int64_t bid, std::string scid, std::string savePath = {}, bool forceUpdate = false) const
            -> Async::Future<VasMaterialLocalInfo>;

    [[nodiscard]] auto getSelfVasSettings() const -> Async::Future<SelfVasSettings>;
    [[nodiscard]] auto getSelfBubbleId() const -> Async::Future<std::int32_t>;
    [[nodiscard]] auto setSelfBubbleId(std::int32_t bubbleId) const -> Async::Future<void>;
    [[nodiscard]] auto setPersonalizedBubbleSwitch(bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto setSelfFontId(std::int32_t fontId) const -> Async::Future<void>;
    [[nodiscard]] auto setUseMyFontSwitch(bool enable) const -> Async::Future<void>;

    [[nodiscard]] auto getZplanAvatarInfo(std::int64_t userUin) const -> Async::Future<std::optional<ZplanAvatarInfo>>;
    [[nodiscard]] auto getBatchZplanAvatarInfos(std::vector<std::int64_t> userUins) const
            -> Async::Future<std::vector<ZplanAvatarInfo>>;
    [[nodiscard]] auto getAiAvatarCategories(bool forceFetch = false) const -> Async::Future<std::string>;
    [[nodiscard]] auto getProfileLikeResources(std::vector<std::string> scids) const
            -> Async::Future<std::vector<ProfileLikeResourceInfo>>;

    [[nodiscard]] auto getCurrentTheme() const -> Async::Future<SkinThemeInfo>;
    [[nodiscard]] auto getThemeHistory() const -> Async::Future<std::vector<SkinThemeInfo>>;
    [[nodiscard]] auto getSystemThemes() const -> Async::Future<std::vector<SkinThemeInfo>>;
    [[nodiscard]] auto getSystemThemePackages() const -> Async::Future<std::vector<SkinPackageInfo>>;
    [[nodiscard]] auto getTemplateThemes() const -> Async::Future<std::vector<SkinThemeInfo>>;
    [[nodiscard]] auto setTheme(std::string themeId) const -> Async::Future<void>;
    [[nodiscard]] auto previewTheme(std::string themeId) const -> Async::Future<void>;
    [[nodiscard]] auto setCustomPrimaryColor(std::string themeId, std::string primaryColor) const
            -> Async::Future<void>;
    [[nodiscard]] auto getThemeFromImage(std::string imagePath) const -> Async::Future<SkinThemeInfo>;
    [[nodiscard]] auto getRecommendAioColors(std::string baseColor, std::int32_t count = 5) const
            -> Async::Future<std::vector<std::string>>;
    [[nodiscard]] auto getRecommendBubbleColors(std::string baseColor, std::int32_t count = 5) const
            -> Async::Future<std::vector<std::string>>;

    [[nodiscard]] auto getGroupUpgradeQuotas(bool forceRefresh = false) const -> Async::Future<GroupUpgradeQuotaInfo>;
    [[nodiscard]] auto refreshGroupUpgradeQuotas() const -> Async::Future<void>;
    [[nodiscard]] auto upgradeGroup(std::int64_t groupId, std::int32_t levelType) const -> Async::Future<void>;
    [[nodiscard]] auto getGroupSkinInfo(std::int64_t groupId) const -> Async::Future<GroupSkinInfo>;
};

} // namespace CloverNT::Nt
