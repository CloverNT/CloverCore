#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

namespace CloverNT::Core::Modules::bridge {

[[nodiscard]] auto parseJsVasMaterialQueryItem(Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::VasMaterialQueryItem>;
[[nodiscard]] auto toJsVasMaterialQueryItem(Alka::ConvertCtx& cx, const Nt::VasMaterialQueryItem& value)
        -> v8::Local<v8::Value>;

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Nt::VasPrivilegeIconItem>
    : Record<CloverNT::Nt::VasPrivilegeIconItem, "VasPrivilegeIconItem"> {
    using T                       = CloverNT::Nt::VasPrivilegeIconItem;
    static constexpr auto doc     = "Single QQ privilege badge icon item.";
    static constexpr auto members = Alka::members(Alka::prop<&T::type>(readonly),
                                                  Alka::prop<&T::level>(readonly),
                                                  Alka::prop<&T::flag>(readonly),
                                                  Alka::prop<&T::isOfficial>(readonly),
                                                  Alka::prop<&T::iconUrl>(readonly),
                                                  Alka::prop<&T::deluxeIconUrl>(readonly),
                                                  Alka::prop<&T::jumpUrl>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasPrivilegeIconInfo>
    : Record<CloverNT::Nt::VasPrivilegeIconInfo, "VasPrivilegeIconInfo"> {
    using T                       = CloverNT::Nt::VasPrivilegeIconInfo;
    static constexpr auto doc     = "User's active and inactive privilege badge icons.";
    static constexpr auto members = Alka::members(Alka::prop<&T::jumpUrl>(readonly),
                                                  Alka::prop<&T::openIconList>(readonly),
                                                  Alka::prop<&T::closeIconList>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasGameInfo> : Record<CloverNT::Nt::VasGameInfo, "VasGameInfo"> {
    using T                       = CloverNT::Nt::VasGameInfo;
    static constexpr auto doc     = "Game card and game nameplate metadata on a user's VAS profile.";
    static constexpr auto members = Alka::members(Alka::prop<&T::gameCardId>(readonly),
                                                  Alka::prop<&T::gameNameplateId>(readonly),
                                                  Alka::prop<&T::gameLastLoginTime>(readonly),
                                                  Alka::prop<&T::gameRank>(readonly),
                                                  Alka::prop<&T::gameIconShowFlag>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::UserVasInfo> : Record<CloverNT::Nt::UserVasInfo, "UserVasInfo"> {
    using T                       = CloverNT::Nt::UserVasInfo;
    static constexpr auto doc     = "Full QQNT user VAS / dress-up profile (pendant, VIP, font, nameplate, badges).";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::vipFlag>(readonly),
                                                  Alka::prop<&T::yearVipFlag>(readonly),
                                                  Alka::prop<&T::svipFlag>(readonly),
                                                  Alka::prop<&T::vipLevel>(readonly),
                                                  Alka::prop<&T::bigClub>(readonly),
                                                  Alka::prop<&T::bigClubLevel>(readonly),
                                                  Alka::prop<&T::nameplateVipType>(readonly),
                                                  Alka::prop<&T::grayNameplateFlag>(readonly),
                                                  Alka::prop<&T::extendNameplateId>(readonly),
                                                  Alka::prop<&T::diyFontId>(readonly),
                                                  Alka::prop<&T::vipStartFlag>(readonly),
                                                  Alka::prop<&T::diyNameplateIds>(readonly),
                                                  Alka::prop<&T::vipDataFlag>(readonly),
                                                  Alka::prop<&T::pendantId>(readonly),
                                                  Alka::prop<&T::pendantDiyId>(readonly),
                                                  Alka::prop<&T::faceId>(readonly),
                                                  Alka::prop<&T::vipFont>(readonly),
                                                  Alka::prop<&T::vipFontType>(readonly),
                                                  Alka::prop<&T::magicFont>(readonly),
                                                  Alka::prop<&T::fontEffect>(readonly),
                                                  Alka::prop<&T::newLoverDiamondFlag>(readonly),
                                                  Alka::prop<&T::superVipTemplateId>(readonly),
                                                  Alka::prop<&T::vipNameColorId>(readonly),
                                                  Alka::prop<&T::gameInfo>(readonly),
                                                  Alka::prop<&T::privilegeIcon>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipSplendidInfo> : Record<CloverNT::Nt::VasVipSplendidInfo, "VasVipSplendidInfo"> {
    using T                       = CloverNT::Nt::VasVipSplendidInfo;
    static constexpr auto doc     = "Splendid avatar and profile card VAS state.";
    static constexpr auto members = Alka::members(Alka::prop<&T::isSplendidFace>(readonly),
                                                  Alka::prop<&T::faceItemId>(readonly),
                                                  Alka::prop<&T::cardItemId>(readonly),
                                                  Alka::prop<&T::avatarType>(readonly),
                                                  Alka::prop<&T::nvalue>(readonly),
                                                  Alka::prop<&T::isGray>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipNameplateInfo>
    : Record<CloverNT::Nt::VasVipNameplateInfo, "VasVipNameplateInfo"> {
    using T                       = CloverNT::Nt::VasVipNameplateInfo;
    static constexpr auto doc     = "Custom / alphabet DIY nameplate VAS configuration.";
    static constexpr auto members = Alka::members(Alka::prop<&T::itemId>(readonly),
                                                  Alka::prop<&T::vipTypeId>(readonly),
                                                  Alka::prop<&T::pendantId>(readonly),
                                                  Alka::prop<&T::type>(readonly),
                                                  Alka::prop<&T::content>(readonly),
                                                  Alka::prop<&T::fgId>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipColourNickInfo>
    : Record<CloverNT::Nt::VasVipColourNickInfo, "VasVipColourNickInfo"> {
    using T                       = CloverNT::Nt::VasVipColourNickInfo;
    static constexpr auto doc     = "Colorful nickname VAS item state.";
    static constexpr auto members = Alka::members(Alka::prop<&T::itemId>(readonly), Alka::prop<&T::isClose>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipAddonInfo> : Record<CloverNT::Nt::VasVipAddonInfo, "VasVipAddonInfo"> {
    using T                       = CloverNT::Nt::VasVipAddonInfo;
    static constexpr auto doc     = "Avatar addon ornament VAS state.";
    static constexpr auto members = Alka::members(Alka::prop<&T::itemId>(readonly), Alka::prop<&T::isClose>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipNumberItem> : Record<CloverNT::Nt::VasVipNumberItem, "VasVipNumberItem"> {
    using T                       = CloverNT::Nt::VasVipNumberItem;
    static constexpr auto doc     = "Numbered / Lianghao badge item.";
    static constexpr auto members = Alka::members(Alka::prop<&T::appId>(readonly),
                                                  Alka::prop<&T::itemId>(readonly),
                                                  Alka::prop<&T::numberItemId>(readonly),
                                                  Alka::prop<&T::numberIdx>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipUserData> : Record<CloverNT::Nt::VasVipUserData, "VasVipUserData"> {
    using T                       = CloverNT::Nt::VasVipUserData;
    static constexpr auto doc     = "Extended QQ VIP / qqva.vipdata dress-up details for a user.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::vipBitflag>(readonly),
                                                  Alka::prop<&T::splendid>(readonly),
                                                  Alka::prop<&T::nameplate>(readonly),
                                                  Alka::prop<&T::colourNick>(readonly),
                                                  Alka::prop<&T::addon>(readonly),
                                                  Alka::prop<&T::appIconId>(readonly),
                                                  Alka::prop<&T::loveChatFrameId>(readonly),
                                                  Alka::prop<&T::loveGroupId>(readonly),
                                                  Alka::prop<&T::faceMaskId>(readonly),
                                                  Alka::prop<&T::bigBadgeId>(readonly),
                                                  Alka::prop<&T::numberItems>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasMaterialQueryItem>
    : Record<CloverNT::Nt::VasMaterialQueryItem, "VasMaterialQueryItem"> {
    using T                       = CloverNT::Nt::VasMaterialQueryItem;
    static constexpr auto doc     = "SCUpdate material query descriptor (bid + scid).";
    static constexpr auto members = Alka::members(
            Alka::prop<&T::bid>(), Alka::prop<&T::scid>(), Alka::prop<&T::curVersion>(tsType<"string | undefined">));
};

template <>
struct Alka::Converter<CloverNT::Nt::VasMaterialQueryItem> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::VasMaterialQueryItem> {
        return CloverNT::Core::Modules::bridge::parseJsVasMaterialQueryItem(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::VasMaterialQueryItem& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Modules::bridge::toJsVasMaterialQueryItem(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::VasMaterialUrlInfo> : Record<CloverNT::Nt::VasMaterialUrlInfo, "VasMaterialUrlInfo"> {
    using T                       = CloverNT::Nt::VasMaterialUrlInfo;
    static constexpr auto doc     = "Resolved official CDN URL and version metadata for an SCUpdate material.";
    static constexpr auto members = Alka::members(Alka::prop<&T::bid>(readonly),
                                                  Alka::prop<&T::scid>(readonly),
                                                  Alka::prop<&T::url>(readonly),
                                                  Alka::prop<&T::dstVersion>(readonly),
                                                  Alka::prop<&T::fileSize>(readonly),
                                                  Alka::prop<&T::code>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VasMaterialLocalInfo>
    : Record<CloverNT::Nt::VasMaterialLocalInfo, "VasMaterialLocalInfo"> {
    using T                       = CloverNT::Nt::VasMaterialLocalInfo;
    static constexpr auto doc     = "Local cache status and file path for an SCUpdate material.";
    static constexpr auto members = Alka::members(Alka::prop<&T::bid>(readonly),
                                                  Alka::prop<&T::scid>(readonly),
                                                  Alka::prop<&T::exists>(readonly),
                                                  Alka::prop<&T::localPath>(readonly),
                                                  Alka::prop<&T::url>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::AvatarPendantResourceInfo>
    : Record<CloverNT::Nt::AvatarPendantResourceInfo, "AvatarPendantResourceInfo"> {
    using T                       = CloverNT::Nt::AvatarPendantResourceInfo;
    static constexpr auto doc     = "Static PNG, animated APNG archive, and layout metadata for an avatar pendant.";
    static constexpr auto members = Alka::members(Alka::prop<&T::pendantId>(readonly),
                                                  Alka::prop<&T::pendantDiyId>(readonly),
                                                  Alka::prop<&T::staticUrl>(readonly),
                                                  Alka::prop<&T::dynamicZipUrl>(readonly),
                                                  Alka::prop<&T::xydataUrl>(readonly),
                                                  Alka::prop<&T::localStaticPath>(readonly),
                                                  Alka::prop<&T::localDynamicZipPath>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::BubbleResourceInfo> : Record<CloverNT::Nt::BubbleResourceInfo, "BubbleResourceInfo"> {
    using T                       = CloverNT::Nt::BubbleResourceInfo;
    static constexpr auto doc     = "Chat bubble configuration JSON, static assets, and dynamic assets.";
    static constexpr auto members = Alka::members(Alka::prop<&T::bubbleId>(readonly),
                                                  Alka::prop<&T::configUrl>(readonly),
                                                  Alka::prop<&T::staticZipUrl>(readonly),
                                                  Alka::prop<&T::dynamicZipUrl>(readonly),
                                                  Alka::prop<&T::localConfigPath>(readonly),
                                                  Alka::prop<&T::localStaticPath>(readonly),
                                                  Alka::prop<&T::localDynamicPath>(readonly),
                                                  Alka::prop<&T::configJson>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::NameplateResourceInfo>
    : Record<CloverNT::Nt::NameplateResourceInfo, "NameplateResourceInfo"> {
    using T                       = CloverNT::Nt::NameplateResourceInfo;
    static constexpr auto doc     = "VIP or custom alphabet nameplate archive URL and local cache path.";
    static constexpr auto members = Alka::members(Alka::prop<&T::nameplateId>(readonly),
                                                  Alka::prop<&T::isAlphabetDiy>(readonly),
                                                  Alka::prop<&T::bid>(readonly),
                                                  Alka::prop<&T::scid>(readonly),
                                                  Alka::prop<&T::zipUrl>(readonly),
                                                  Alka::prop<&T::localPath>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::ZplanAvatarInfo> : Record<CloverNT::Nt::ZplanAvatarInfo, "ZplanAvatarInfo"> {
    using T                       = CloverNT::Nt::ZplanAvatarInfo;
    static constexpr auto doc     = "Super QQ Show / ZPlan dynamic avatar metadata.";
    static constexpr auto members = Alka::members(
            Alka::prop<&T::uin>(readonly), Alka::prop<&T::uid>(readonly), Alka::prop<&T::rawInfoJson>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::ProfileLikeResourceInfo>
    : Record<CloverNT::Nt::ProfileLikeResourceInfo, "ProfileLikeResourceInfo"> {
    using T                       = CloverNT::Nt::ProfileLikeResourceInfo;
    static constexpr auto doc     = "Profile card like effect SCID resource descriptor.";
    static constexpr auto members = Alka::members(Alka::prop<&T::scid>(readonly),
                                                  Alka::prop<&T::dstVersion>(readonly),
                                                  Alka::prop<&T::url>(readonly),
                                                  Alka::prop<&T::updateRet>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::SelfVasSettings> : Record<CloverNT::Nt::SelfVasSettings, "SelfVasSettings"> {
    using T                       = CloverNT::Nt::SelfVasSettings;
    static constexpr auto doc     = "Current account's local VAS bubble and font settings.";
    static constexpr auto members = Alka::members(Alka::prop<&T::bubbleId>(readonly),
                                                  Alka::prop<&T::personalizedBubbleEnabled>(readonly),
                                                  Alka::prop<&T::fontId>(readonly),
                                                  Alka::prop<&T::useMyFontEnabled>(readonly),
                                                  Alka::prop<&T::fontSize>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::SkinThemeInfo> : Record<CloverNT::Nt::SkinThemeInfo, "SkinThemeInfo"> {
    using T                       = CloverNT::Nt::SkinThemeInfo;
    static constexpr auto doc     = "QQNT desktop skin / theme descriptor.";
    static constexpr auto members = Alka::members(Alka::prop<&T::themeId>(readonly),
                                                  Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::isDark>(readonly),
                                                  Alka::prop<&T::primaryColor>(readonly),
                                                  Alka::prop<&T::resourcePath>(readonly),
                                                  Alka::prop<&T::previewUrl>(readonly),
                                                  Alka::prop<&T::rawJson>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::SkinPackageInfo> : Record<CloverNT::Nt::SkinPackageInfo, "SkinPackageInfo"> {
    using T                       = CloverNT::Nt::SkinPackageInfo;
    static constexpr auto doc     = "QQNT system theme package bundle.";
    static constexpr auto members = Alka::members(Alka::prop<&T::packageId>(readonly),
                                                  Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::previewUrl>(readonly),
                                                  Alka::prop<&T::themes>(readonly),
                                                  Alka::prop<&T::rawJson>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupUpgradeQuotaItem>
    : Record<CloverNT::Nt::GroupUpgradeQuotaItem, "GroupUpgradeQuotaItem"> {
    using T                       = CloverNT::Nt::GroupUpgradeQuotaItem;
    static constexpr auto doc     = "VIP group capacity upgrade quota entry.";
    static constexpr auto members = Alka::members(Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::desc>(readonly),
                                                  Alka::prop<&T::btnDesc>(readonly),
                                                  Alka::prop<&T::link>(readonly),
                                                  Alka::prop<&T::memberCount>(readonly),
                                                  Alka::prop<&T::toastMsg>(readonly),
                                                  Alka::prop<&T::btnEnable>(readonly),
                                                  Alka::prop<&T::vipIcon>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupUpgradeQuotaInfo>
    : Record<CloverNT::Nt::GroupUpgradeQuotaInfo, "GroupUpgradeQuotaInfo"> {
    using T                       = CloverNT::Nt::GroupUpgradeQuotaInfo;
    static constexpr auto doc     = "User's regular and Lianghao VIP group upgrade quotas.";
    static constexpr auto members = Alka::members(Alka::prop<&T::quotas>(readonly), Alka::prop<&T::lhQuotas>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupSkinInfo> : Record<CloverNT::Nt::GroupSkinInfo, "GroupSkinInfo"> {
    using T                       = CloverNT::Nt::GroupSkinInfo;
    static constexpr auto doc     = "QQ Group AIO, board, and cover dress-up skin URLs.";
    static constexpr auto members = Alka::members(Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::aioSkinUrl>(readonly),
                                                  Alka::prop<&T::aioSkinTimestamp>(readonly),
                                                  Alka::prop<&T::boardSkinUrl>(readonly),
                                                  Alka::prop<&T::boardSkinTimestamp>(readonly),
                                                  Alka::prop<&T::coverSkinUrl>(readonly),
                                                  Alka::prop<&T::coverSkinTimestamp>(readonly));
};
