#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::Peer> : Record<CloverNT::Nt::Peer, "Peer"> {
    using T                       = CloverNT::Nt::Peer;
    static constexpr auto doc     = "QQNT conversation peer identifier.";
    static constexpr auto members = Alka::members(Alka::prop<&T::chatType>(),
                                                  Alka::prop<&T::peerUid>(),
                                                  Alka::prop<&T::guildId>(tsType<"string | undefined">));
};

template <>
struct Alka::Converter<CloverNT::Nt::Peer> {
    static auto fromJs(const ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::Peer> {
        return CloverNT::Core::Bindings::ParseJsPeer(cx, value);
    }
    static auto toJs(const ConvertCtx& cx, const CloverNT::Nt::Peer& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Bindings::ToJsPeer(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::AccountInfo> : ReadonlyRecord<CloverNT::Nt::AccountInfo, "AccountInfo"> {
    static constexpr auto doc = "Authenticated QQNT account profile.";
};

template <>
struct Alka::Bind<CloverNT::Nt::QrCodeInfo> : ReadonlyRecord<CloverNT::Nt::QrCodeInfo, "QrCodeInfo"> {
    static constexpr auto doc = "Login QR code payload.";
};

template <>
struct Alka::Bind<CloverNT::Nt::LoginStateInfo> : ReadonlyRecord<CloverNT::Nt::LoginStateInfo, "LoginStateInfo"> {
    static constexpr auto doc = "Current login and session status.";
};

template <>
struct Alka::Bind<CloverNT::Nt::QuickLoginAccount>
    : ReadonlyRecord<CloverNT::Nt::QuickLoginAccount, "QuickLoginAccount"> {
    static constexpr auto doc = "Locally cached quick-login account.";
};

template <>
struct Alka::Bind<CloverNT::Nt::ClientKeyInfo> : ReadonlyRecord<CloverNT::Nt::ClientKeyInfo, "ClientKeyInfo"> {
    static constexpr auto doc = "Web SSO clientKey credential.";
};

template <>
struct Alka::Bind<CloverNT::Nt::WebCredentials> : ReadonlyRecord<CloverNT::Nt::WebCredentials, "WebCredentials"> {
    static constexpr auto doc = "Web cookies, skey, pskey, and CSRF bkn.";
};
