#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

namespace CloverNT::Core::Bindings {

[[nodiscard]] auto ParseJsVasMaterialQueryItem(Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::VasMaterialQueryItem>;
[[nodiscard]] auto ToJsVasMaterialQueryItem(Alka::ConvertCtx& cx, const CloverNT::Nt::VasMaterialQueryItem& value)
        -> v8::Local<v8::Value>;

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Nt::VasPrivilegeIconItem>
    : ReadonlyRecord<CloverNT::Nt::VasPrivilegeIconItem, "VasPrivilegeIconItem"> {
    static constexpr auto doc = "Single QQ privilege badge icon item.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasPrivilegeIconInfo>
    : ReadonlyRecord<CloverNT::Nt::VasPrivilegeIconInfo, "VasPrivilegeIconInfo"> {
    static constexpr auto doc = "User's active and inactive privilege badge icons.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasGameInfo> : ReadonlyRecord<CloverNT::Nt::VasGameInfo, "VasGameInfo"> {
    static constexpr auto doc = "Game card and game nameplate metadata on a user's VAS profile.";
};

template <>
struct Alka::Bind<CloverNT::Nt::UserVasInfo> : ReadonlyRecord<CloverNT::Nt::UserVasInfo, "UserVasInfo"> {
    static constexpr auto doc = "Full QQNT user VAS / dress-up profile (pendant, VIP, font, nameplate, badges).";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipSplendidInfo>
    : ReadonlyRecord<CloverNT::Nt::VasVipSplendidInfo, "VasVipSplendidInfo"> {
    static constexpr auto doc = "Splendid avatar and profile card VAS state.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipNameplateInfo>
    : ReadonlyRecord<CloverNT::Nt::VasVipNameplateInfo, "VasVipNameplateInfo"> {
    static constexpr auto doc = "Custom / alphabet DIY nameplate VAS configuration.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipColourNickInfo>
    : ReadonlyRecord<CloverNT::Nt::VasVipColourNickInfo, "VasVipColourNickInfo"> {
    static constexpr auto doc = "Colorful nickname VAS item state.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipAddonInfo> : ReadonlyRecord<CloverNT::Nt::VasVipAddonInfo, "VasVipAddonInfo"> {
    static constexpr auto doc = "Avatar addon ornament VAS state.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipNumberItem> : ReadonlyRecord<CloverNT::Nt::VasVipNumberItem, "VasVipNumberItem"> {
    static constexpr auto doc = "Numbered / Lianghao badge item.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasVipUserData> : ReadonlyRecord<CloverNT::Nt::VasVipUserData, "VasVipUserData"> {
    static constexpr auto doc = "Extended QQ VIP / qqva.vipdata dress-up details for a user.";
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
        return CloverNT::Core::Bindings::ParseJsVasMaterialQueryItem(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::VasMaterialQueryItem& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Bindings::ToJsVasMaterialQueryItem(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::VasMaterialUrlInfo>
    : ReadonlyRecord<CloverNT::Nt::VasMaterialUrlInfo, "VasMaterialUrlInfo"> {
    static constexpr auto doc = "Resolved official CDN URL and version metadata for an SCUpdate material.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VasMaterialLocalInfo>
    : ReadonlyRecord<CloverNT::Nt::VasMaterialLocalInfo, "VasMaterialLocalInfo"> {
    static constexpr auto doc = "Local cache status and file path for an SCUpdate material.";
};

template <>
struct Alka::Bind<CloverNT::Nt::AvatarPendantResourceInfo>
    : ReadonlyRecord<CloverNT::Nt::AvatarPendantResourceInfo, "AvatarPendantResourceInfo"> {
    static constexpr auto doc = "Static PNG, animated APNG archive, and layout metadata for an avatar pendant.";
};

template <>
struct Alka::Bind<CloverNT::Nt::BubbleResourceInfo>
    : ReadonlyRecord<CloverNT::Nt::BubbleResourceInfo, "BubbleResourceInfo"> {
    static constexpr auto doc = "Chat bubble configuration JSON, static assets, and dynamic assets.";
};

template <>
struct Alka::Bind<CloverNT::Nt::NameplateResourceInfo>
    : ReadonlyRecord<CloverNT::Nt::NameplateResourceInfo, "NameplateResourceInfo"> {
    static constexpr auto doc = "VIP or custom alphabet nameplate archive URL and local cache path.";
};

template <>
struct Alka::Bind<CloverNT::Nt::ZplanAvatarInfo> : ReadonlyRecord<CloverNT::Nt::ZplanAvatarInfo, "ZplanAvatarInfo"> {
    static constexpr auto doc = "Super QQ Show / ZPlan dynamic avatar metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::ProfileLikeResourceInfo>
    : ReadonlyRecord<CloverNT::Nt::ProfileLikeResourceInfo, "ProfileLikeResourceInfo"> {
    static constexpr auto doc = "Profile card like effect SCID resource descriptor.";
};

template <>
struct Alka::Bind<CloverNT::Nt::SelfVasSettings> : ReadonlyRecord<CloverNT::Nt::SelfVasSettings, "SelfVasSettings"> {
    static constexpr auto doc = "Current account's local VAS bubble and font settings.";
};

template <>
struct Alka::Bind<CloverNT::Nt::SkinThemeInfo> : ReadonlyRecord<CloverNT::Nt::SkinThemeInfo, "SkinThemeInfo"> {
    static constexpr auto doc = "QQNT desktop skin / theme descriptor.";
};

template <>
struct Alka::Bind<CloverNT::Nt::SkinPackageInfo> : ReadonlyRecord<CloverNT::Nt::SkinPackageInfo, "SkinPackageInfo"> {
    static constexpr auto doc = "QQNT system theme package bundle.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupUpgradeQuotaItem>
    : ReadonlyRecord<CloverNT::Nt::GroupUpgradeQuotaItem, "GroupUpgradeQuotaItem"> {
    static constexpr auto doc = "VIP group capacity upgrade quota entry.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupUpgradeQuotaInfo>
    : ReadonlyRecord<CloverNT::Nt::GroupUpgradeQuotaInfo, "GroupUpgradeQuotaInfo"> {
    static constexpr auto doc = "User's regular and Lianghao VIP group upgrade quotas.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupSkinInfo> : ReadonlyRecord<CloverNT::Nt::GroupSkinInfo, "GroupSkinInfo"> {
    static constexpr auto doc = "QQ Group AIO, board, and cover dress-up skin URLs.";
};
