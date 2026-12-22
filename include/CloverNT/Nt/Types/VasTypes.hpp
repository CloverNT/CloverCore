#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

struct VasPrivilegeIconItem {
    std::int32_t type{};
    std::int32_t level{};
    std::int32_t flag{};
    bool         isOfficial{};
    std::string  iconUrl;
    std::string  deluxeIconUrl;
    std::string  jumpUrl;
};

struct VasPrivilegeIconInfo {
    std::string                       jumpUrl;
    std::vector<VasPrivilegeIconItem> openIconList;
    std::vector<VasPrivilegeIconItem> closeIconList;
};

struct VasGameInfo {
    std::int64_t gameCardId{};
    std::int64_t gameNameplateId{};
    std::int64_t gameLastLoginTime{};
    std::int32_t gameRank{};
    bool         gameIconShowFlag{};
};

struct UserVasInfo {
    std::int64_t              uin{};
    std::string               uid;
    bool                      vipFlag{};
    bool                      yearVipFlag{};
    bool                      svipFlag{};
    std::int32_t              vipLevel{};
    bool                      bigClub{};
    std::int32_t              bigClubLevel{};
    std::int32_t              nameplateVipType{};
    std::int32_t              grayNameplateFlag{};
    std::int32_t              extendNameplateId{};
    std::int32_t              diyFontId{};
    std::int32_t              vipStartFlag{};
    std::vector<std::int32_t> diyNameplateIds;
    std::int32_t              vipDataFlag{};
    std::int64_t              pendantId{};
    std::int32_t              pendantDiyId{};
    std::int32_t              faceId{};
    std::int32_t              vipFont{};
    std::int32_t              vipFontType{};
    std::int32_t              magicFont{};
    std::int32_t              fontEffect{};
    std::int32_t              newLoverDiamondFlag{};
    std::int32_t              superVipTemplateId{};
    std::int64_t              vipNameColorId{};
    VasGameInfo               gameInfo{};
    VasPrivilegeIconInfo      privilegeIcon{};
};

struct VasVipSplendidInfo {
    bool         isSplendidFace{};
    std::int64_t faceItemId{};
    std::int64_t cardItemId{};
    std::int32_t avatarType{};
    std::int64_t nvalue{};
    bool         isGray{};
};

struct VasVipNameplateInfo {
    std::int32_t              itemId{};
    std::int32_t              vipTypeId{};
    std::int32_t              pendantId{};
    std::int32_t              type{};
    std::vector<std::int32_t> content;
    std::int32_t              fgId{};
};

struct VasVipColourNickInfo {
    std::int32_t itemId{};
    bool         isClose{};
};

struct VasVipAddonInfo {
    std::int32_t itemId{};
    bool         isClose{};
};

struct VasVipNumberItem {
    std::int32_t appId{};
    std::int64_t itemId{};
    std::int64_t numberItemId{};
    std::int32_t numberIdx{};
};

struct VasVipUserData {
    std::int64_t                  uin{};
    std::int64_t                  vipBitflag{};
    VasVipSplendidInfo            splendid{};
    VasVipNameplateInfo           nameplate{};
    VasVipColourNickInfo          colourNick{};
    VasVipAddonInfo               addon{};
    std::int32_t                  appIconId{};
    std::int32_t                  loveChatFrameId{};
    std::int32_t                  loveGroupId{};
    std::int32_t                  faceMaskId{};
    std::int32_t                  bigBadgeId{};
    std::vector<VasVipNumberItem> numberItems;
};

struct VasMaterialQueryItem {
    std::int64_t bid{};
    std::string  scid;
    std::string  curVersion;
};

struct VasMaterialUrlInfo {
    std::int64_t bid{};
    std::string  scid;
    std::string  url;
    std::string  dstVersion;
    std::int64_t fileSize{};
    std::int32_t code{};
};

struct VasMaterialLocalInfo {
    std::int64_t bid{};
    std::string  scid;
    bool         exists{};
    std::string  localPath;
    std::string  url;
};

struct AvatarPendantResourceInfo {
    std::int64_t pendantId{};
    std::int32_t pendantDiyId{};
    std::string  staticUrl;
    std::string  dynamicZipUrl;
    std::string  xydataUrl;
    std::string  localStaticPath;
    std::string  localDynamicZipPath;
};

struct BubbleResourceInfo {
    std::int32_t bubbleId{};
    std::string  configUrl;
    std::string  staticZipUrl;
    std::string  dynamicZipUrl;
    std::string  localConfigPath;
    std::string  localStaticPath;
    std::string  localDynamicPath;
    std::string  configJson;
};

struct NameplateResourceInfo {
    std::int32_t nameplateId{};
    bool         isAlphabetDiy{};
    std::int64_t bid{};
    std::string  scid;
    std::string  zipUrl;
    std::string  localPath;
};

struct ZplanAvatarInfo {
    std::int64_t uin{};
    std::string  uid;
    std::string  rawInfoJson;
};

struct ProfileLikeResourceInfo {
    std::string  scid;
    std::string  dstVersion;
    std::string  url;
    std::int32_t updateRet{};
};

struct SelfVasSettings {
    std::int32_t bubbleId{};
    bool         personalizedBubbleEnabled{true};
    std::int32_t fontId{};
    bool         useMyFontEnabled{true};
    std::int32_t fontSize{};
};

struct SkinThemeInfo {
    std::string themeId;
    std::string name;
    bool        isDark{};
    std::string primaryColor;
    std::string resourcePath;
    std::string previewUrl;
    std::string rawJson;
};

struct SkinPackageInfo {
    std::string                packageId;
    std::string                name;
    std::string                previewUrl;
    std::vector<SkinThemeInfo> themes;
    std::string                rawJson;
};

struct GroupUpgradeQuotaItem {
    std::string  name;
    std::string  desc;
    std::string  btnDesc;
    std::string  link;
    std::int32_t memberCount{};
    std::string  toastMsg;
    bool         btnEnable{};
    std::string  vipIcon;
};

struct GroupUpgradeQuotaInfo {
    std::vector<GroupUpgradeQuotaItem> quotas;
    std::vector<GroupUpgradeQuotaItem> lhQuotas;
};

struct GroupSkinInfo {
    std::int64_t groupId{};
    std::string  aioSkinUrl;
    std::int64_t aioSkinTimestamp{};
    std::string  boardSkinUrl;
    std::int64_t boardSkinTimestamp{};
    std::string  coverSkinUrl;
    std::int64_t coverSkinTimestamp{};
};

struct MessageVasInfo {
    std::int32_t              avatarId{};
    std::int64_t              pendantId{};
    std::int32_t              pendantDiyInfoId{};
    std::int32_t              bubbleId{};
    std::int32_t              bubbleDiyTextId{};
    std::int32_t              subBubbleId{};
    std::int32_t              canConvertToText{};
    std::int32_t              fontId{};
    std::int64_t              subFontId{};
    std::int64_t              diyFontCfgUpdateTime{};
    std::int32_t              diyFontImageId{};
    std::int32_t              magicFontType{};
    std::int32_t              fontEffectId{};
    std::int32_t              msgVipType{};
    std::int32_t              msgVipLevel{};
    std::int32_t              msgBigClubFlag{};
    std::int32_t              msgBigClubLevel{};
    std::int32_t              grayNamePlate{};
    std::int32_t              namePlateType{};
    std::int32_t              vipStarFlag{};
    std::int32_t              namePlateId{};
    std::vector<std::int32_t> carouselNamePlateIds;
    std::int32_t              extendNamePlateId{};
    std::int32_t              gameNamePlateId{};
    std::int32_t              aioBadgeShowSwitch{};
    std::int32_t              iceBreakTemplateId{};
    std::int32_t              isIceBreakMsg{};
};

} // namespace CloverNT::Nt
