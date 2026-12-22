#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::FriendInfo> : ReadonlyRecord<CloverNT::Nt::FriendInfo, "FriendInfo"> {
    static constexpr auto doc = "Buddy / friend entry.";
};

template <>
struct Alka::Bind<CloverNT::Nt::FriendCategoryInfo>
    : ReadonlyRecord<CloverNT::Nt::FriendCategoryInfo, "FriendCategoryInfo"> {
    static constexpr auto doc = "Buddy category group.";
};

template <>
struct Alka::Bind<CloverNT::Nt::FriendRequestInfo>
    : ReadonlyRecord<CloverNT::Nt::FriendRequestInfo, "FriendRequestInfo"> {
    static constexpr auto doc = "Incoming friend request.";
};

template <>
struct Alka::Bind<CloverNT::Nt::UserProfile> : ReadonlyRecord<CloverNT::Nt::UserProfile, "UserProfile"> {
    static constexpr auto doc = "Detailed QQ user profile.";
};

template <>
struct Alka::Bind<CloverNT::Nt::ProfilePatch> : Record<CloverNT::Nt::ProfilePatch, "ProfilePatch"> {
    static constexpr auto doc = "Editable fields on the current account's profile.";
};

template <>
struct Alka::Bind<CloverNT::Nt::OnlineStatusInfo> : Record<CloverNT::Nt::OnlineStatusInfo, "OnlineStatusInfo"> {
    using T                       = CloverNT::Nt::OnlineStatusInfo;
    static constexpr auto doc     = "Account online presence status.";
    static constexpr auto members = Alka::members(Alka::prop<&T::status>(),
                                                  Alka::prop<&T::extStatus>(tsType<"number | undefined">),
                                                  Alka::prop<&T::batteryStatus>(tsType<"number | undefined">),
                                                  Alka::prop<&T::customText>(tsType<"string | undefined">),
                                                  Alka::prop<&T::customFaceId>(tsType<"number | undefined">));
};

template <>
struct Alka::Converter<CloverNT::Nt::OnlineStatusInfo> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::OnlineStatusInfo> {
        return CloverNT::Core::Bindings::ParseJsOnlineStatus(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::OnlineStatusInfo& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Bindings::ToJsOnlineStatus(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::UserStatusDetail> : ReadonlyRecord<CloverNT::Nt::UserStatusDetail, "UserStatusDetail"> {
    static constexpr auto doc = "Detailed online status of a user.";
};
