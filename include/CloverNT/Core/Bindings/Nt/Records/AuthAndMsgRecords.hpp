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
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::Peer> {
        return CloverNT::Core::Modules::bridge::parseJsPeer(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::Peer& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Modules::bridge::toJsPeer(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::AccountInfo> : Record<CloverNT::Nt::AccountInfo, "AccountInfo"> {
    using T                       = CloverNT::Nt::AccountInfo;
    static constexpr auto doc     = "Authenticated QQNT account profile.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::online>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::QrCodeInfo> : Record<CloverNT::Nt::QrCodeInfo, "QrCodeInfo"> {
    using T                       = CloverNT::Nt::QrCodeInfo;
    static constexpr auto doc     = "Login QR code payload.";
    static constexpr auto members = Alka::members(Alka::prop<&T::pngBase64>(readonly),
                                                  Alka::prop<&T::qrcodeUrl>(readonly),
                                                  Alka::prop<&T::expireSeconds>(readonly),
                                                  Alka::prop<&T::pngPath>(readonly),
                                                  Alka::prop<&T::terminalText>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::LoginStateInfo> : Record<CloverNT::Nt::LoginStateInfo, "LoginStateInfo"> {
    using T                       = CloverNT::Nt::LoginStateInfo;
    static constexpr auto doc     = "Current login and session status.";
    static constexpr auto members = Alka::members(Alka::prop<&T::loggedIn>(readonly),
                                                  Alka::prop<&T::online>(readonly),
                                                  Alka::prop<&T::status>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::phase>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::QuickLoginAccount> : Record<CloverNT::Nt::QuickLoginAccount, "QuickLoginAccount"> {
    using T                       = CloverNT::Nt::QuickLoginAccount;
    static constexpr auto doc     = "Locally cached quick-login account.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::avatarPath>(readonly),
                                                  Alka::prop<&T::autoLogin>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::ClientKeyInfo> : Record<CloverNT::Nt::ClientKeyInfo, "ClientKeyInfo"> {
    using T                   = CloverNT::Nt::ClientKeyInfo;
    static constexpr auto doc = "Web SSO clientKey credential.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::clientKey>(readonly), Alka::prop<&T::expireTime>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::WebCredentials> : Record<CloverNT::Nt::WebCredentials, "WebCredentials"> {
    using T                       = CloverNT::Nt::WebCredentials;
    static constexpr auto doc     = "Web cookies, skey, pskey, and CSRF bkn.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::domain>(readonly),
                                                  Alka::prop<&T::skey>(readonly),
                                                  Alka::prop<&T::pskey>(readonly),
                                                  Alka::prop<&T::bkn>(readonly),
                                                  Alka::prop<&T::cookies>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::SendMessageResult> : Record<CloverNT::Nt::SendMessageResult, "SendMessageResult"> {
    using T                       = CloverNT::Nt::SendMessageResult;
    static constexpr auto doc     = "Outbound message receipt.";
    static constexpr auto members = Alka::members(Alka::prop<&T::messageId>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::chatType>(readonly),
                                                  Alka::prop<&T::peerUid>(readonly),
                                                  Alka::prop<&T::forwardResId>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::QuotedMessage> : Record<CloverNT::Nt::QuotedMessage, "QuotedMessage"> {
    using T                       = CloverNT::Nt::QuotedMessage;
    static constexpr auto doc     = "Quoted reply reference.";
    static constexpr auto members = Alka::members(Alka::prop<&T::messageId>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::senderUid>(readonly),
                                                  Alka::prop<&T::senderName>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::rawText>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::EmojiLikeUserInfo> : Record<CloverNT::Nt::EmojiLikeUserInfo, "EmojiLikeUserInfo"> {
    using T                       = CloverNT::Nt::EmojiLikeUserInfo;
    static constexpr auto doc     = "User reaction entry on a message.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::nickName>(readonly),
                                                  Alka::prop<&T::emojiId>(readonly),
                                                  Alka::prop<&T::emojiType>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::UrlPreviewInfo> : Record<CloverNT::Nt::UrlPreviewInfo, "UrlPreviewInfo"> {
    using T                       = CloverNT::Nt::UrlPreviewInfo;
    static constexpr auto doc     = "Checked URL safety and preview metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::url>(readonly),
                                                  Alka::prop<&T::title>(readonly),
                                                  Alka::prop<&T::summary>(readonly),
                                                  Alka::prop<&T::imageUrl>(readonly),
                                                  Alka::prop<&T::siteName>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageSegment> : Record<CloverNT::Nt::MessageSegment, "MessageSegment"> {
    using T                       = CloverNT::Nt::MessageSegment;
    static constexpr auto doc     = "Structured QQNT message segment.";
    static constexpr auto members = Alka::members(Alka::prop<&T::type>(),
                                                  Alka::prop<&T::text>(),
                                                  Alka::prop<&T::uin>(),
                                                  Alka::prop<&T::uid>(),
                                                  Alka::prop<&T::name>(),
                                                  Alka::prop<&T::id>(),
                                                  Alka::prop<&T::file>(),
                                                  Alka::prop<&T::url>(),
                                                  Alka::prop<&T::md5>(),
                                                  Alka::prop<&T::summary>(),
                                                  Alka::prop<&T::size>(),
                                                  Alka::prop<&T::width>(),
                                                  Alka::prop<&T::height>(),
                                                  Alka::prop<&T::duration>(),
                                                  Alka::prop<&T::subType>(),
                                                  Alka::prop<&T::extra>());
};

template <>
struct Alka::Bind<CloverNT::Nt::ForwardNode> : Record<CloverNT::Nt::ForwardNode, "ForwardNode"> {
    using T                       = CloverNT::Nt::ForwardNode;
    static constexpr auto doc     = "Synthetic or referenced forward message node.";
    static constexpr auto members = Alka::members(Alka::prop<&T::senderUin>(tsType<"number | undefined">),
                                                  Alka::prop<&T::senderUid>(tsType<"string | undefined">),
                                                  Alka::prop<&T::senderName>(tsType<"string | undefined">),
                                                  Alka::prop<&T::timestamp>(tsType<"number | undefined">),
                                                  Alka::prop<&T::messageId>(tsType<"number | undefined">),
                                                  Alka::prop<&T::msgId>(tsType<"string | undefined">),
                                                  Alka::prop<&T::segments>());
};

template <>
struct Alka::Converter<CloverNT::Nt::ForwardNode> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::ForwardNode> {
        return CloverNT::Core::Modules::bridge::parseJsForwardNode(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::ForwardNode& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Modules::bridge::toJsForwardNode(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::ForwardMessageItem> : Record<CloverNT::Nt::ForwardMessageItem, "ForwardMessageItem"> {
    using T                       = CloverNT::Nt::ForwardMessageItem;
    static constexpr auto doc     = "Unpacked message inside a merged forward chain.";
    static constexpr auto members = Alka::members(Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::senderUid>(readonly),
                                                  Alka::prop<&T::senderName>(readonly),
                                                  Alka::prop<&T::rawText>(readonly),
                                                  Alka::prop<&T::segments>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageVasInfo> : Record<CloverNT::Nt::MessageVasInfo, "MessageVasInfo"> {
    using T                       = CloverNT::Nt::MessageVasInfo;
    static constexpr auto doc     = "Per-message sender VAS / dress-up snapshot (pendant, bubble, font, nameplate).";
    static constexpr auto members = Alka::members(Alka::prop<&T::avatarId>(readonly),
                                                  Alka::prop<&T::pendantId>(readonly),
                                                  Alka::prop<&T::pendantDiyInfoId>(readonly),
                                                  Alka::prop<&T::bubbleId>(readonly),
                                                  Alka::prop<&T::bubbleDiyTextId>(readonly),
                                                  Alka::prop<&T::subBubbleId>(readonly),
                                                  Alka::prop<&T::canConvertToText>(readonly),
                                                  Alka::prop<&T::fontId>(readonly),
                                                  Alka::prop<&T::subFontId>(readonly),
                                                  Alka::prop<&T::diyFontCfgUpdateTime>(readonly),
                                                  Alka::prop<&T::diyFontImageId>(readonly),
                                                  Alka::prop<&T::magicFontType>(readonly),
                                                  Alka::prop<&T::fontEffectId>(readonly),
                                                  Alka::prop<&T::msgVipType>(readonly),
                                                  Alka::prop<&T::msgVipLevel>(readonly),
                                                  Alka::prop<&T::msgBigClubFlag>(readonly),
                                                  Alka::prop<&T::msgBigClubLevel>(readonly),
                                                  Alka::prop<&T::grayNamePlate>(readonly),
                                                  Alka::prop<&T::namePlateType>(readonly),
                                                  Alka::prop<&T::vipStarFlag>(readonly),
                                                  Alka::prop<&T::namePlateId>(readonly),
                                                  Alka::prop<&T::carouselNamePlateIds>(readonly),
                                                  Alka::prop<&T::extendNamePlateId>(readonly),
                                                  Alka::prop<&T::gameNamePlateId>(readonly),
                                                  Alka::prop<&T::aioBadgeShowSwitch>(readonly),
                                                  Alka::prop<&T::iceBreakTemplateId>(readonly),
                                                  Alka::prop<&T::isIceBreakMsg>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageRecord> : Record<CloverNT::Nt::MessageRecord, "MessageRecord"> {
    using T                       = CloverNT::Nt::MessageRecord;
    static constexpr auto doc     = "Hydrated QQNT message record.";
    static constexpr auto members = Alka::members(Alka::prop<&T::messageId>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::msgRandom>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::chatType>(readonly),
                                                  Alka::prop<&T::subType>(readonly),
                                                  Alka::prop<&T::peerUid>(readonly),
                                                  Alka::prop<&T::peerUin>(readonly),
                                                  Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::groupName>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::senderUid>(readonly),
                                                  Alka::prop<&T::senderName>(readonly),
                                                  Alka::prop<&T::senderCard>(readonly),
                                                  Alka::prop<&T::senderRole>(readonly),
                                                  Alka::prop<&T::senderTitle>(readonly),
                                                  Alka::prop<&T::senderSex>(readonly),
                                                  Alka::prop<&T::senderAge>(readonly),
                                                  Alka::prop<&T::senderLevel>(readonly),
                                                  Alka::prop<&T::senderArea>(readonly),
                                                  Alka::prop<&T::rawText>(readonly),
                                                  Alka::prop<&T::segments>(readonly),
                                                  Alka::prop<&T::quote>(readonly),
                                                  Alka::prop<&T::vasInfo>(readonly));
};
