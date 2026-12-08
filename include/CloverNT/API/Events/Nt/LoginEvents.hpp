#pragma once
#include <CloverNT/API/Events/EventTopic.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Event {

struct ReadyEvent {
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  runtimeMode;
    std::string  qqVersion;
};

struct LoginQrCodeEvent {
    std::string  pngBase64;
    std::string  qrcodeUrl;
    std::int32_t expireSeconds{120};
    std::string  pngPath;
};

struct LoginQrCodeScannedEvent {
    std::int64_t uin{};
    std::string  avatarUrl;
};

struct LoginVerifyRequiredEvent {
    std::string url;
    std::string phone;
    std::string tips;
};

struct LoginConnectedEvent {
    std::int64_t timestamp{};
};

struct LoginDisconnectedEvent {
    std::int32_t reason{};
    std::string  message;
};

struct LoginFailedEvent {
    std::int32_t code{};
    std::string  message;
    std::string  verifyUrl;
};

struct KickedOfflineEvent {
    std::int32_t reason{};
    std::string  tipsTitle;
    std::string  tipsContent;
};

namespace Events {

    using Ready              = EventTopic<"clovernt:ready", ReadyEvent, false, false, true>;
    using LoginQrCode        = EventTopic<"clovernt:login-qrcode", LoginQrCodeEvent, false, false, true>;
    using LoginQrCodeScanned = EventTopic<"clovernt:login-qrcode-scanned", LoginQrCodeScannedEvent, false, false, true>;
    using LoginVerifyRequired =
            EventTopic<"clovernt:login-verify-required", LoginVerifyRequiredEvent, false, false, true>;
    using LoginConnected    = EventTopic<"clovernt:login-connected", LoginConnectedEvent, false, false, true>;
    using LoginDisconnected = EventTopic<"clovernt:login-disconnected", LoginDisconnectedEvent, false, false, true>;
    using LoginFailed       = EventTopic<"clovernt:login-failed", LoginFailedEvent, false, false, true>;
    using KickedOffline     = EventTopic<"clovernt:kicked-offline", KickedOfflineEvent, false, false, true>;

} // namespace Events

} // namespace CloverNT::Event
