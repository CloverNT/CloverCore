#pragma once

#include <CloverNT/API/Events/EventTopic.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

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

struct MessageEvent {
    std::int32_t                     messageId{};
    std::string                      msgId;
    std::int64_t                     msgSeq{};
    std::int64_t                     msgRandom{};
    std::int64_t                     timestamp{};
    std::int32_t                     chatType{};
    std::string                      subType; // "friend" | "group" | "temp" | "self"
    std::string                      peerUid;
    std::int64_t                     peerUin{};
    std::int64_t                     groupId{};
    std::string                      groupName;
    std::int64_t                     senderUin{};
    std::string                      senderUid;
    std::string                      senderName;
    std::string                      senderCard;
    std::string                      senderRole;
    std::string                      senderTitle;
    std::int32_t                     senderSex{};
    std::int32_t                     senderAge{};
    std::int32_t                     senderLevel{};
    std::string                      senderArea;
    std::string                      rawText;
    std::vector<Nt::MessageSegment>  segments;
    std::optional<Nt::QuotedMessage> quote;
    std::int64_t                     selfUin{};
    std::string                      selfUid;

    [[nodiscard]] auto peer() const -> Nt::Peer {
        return Nt::Peer{.chatType = chatType, .peerUid = peerUid, .guildId = {}};
    }

    [[nodiscard]] auto reply(const Nt::SendableMessage& content, const bool quoteSource = true) const
            -> Async::Future<Nt::SendMessageResult> {
        Nt::MessageBuilder builder;
        if (quoteSource && messageId != 0) {
            builder.reply(messageId);
        } else if (quoteSource && !msgId.empty()) {
            builder.replyMsgId(msgId, msgSeq);
        }
        for (const auto& seg: content.segments()) {
            builder.add(seg);
        }
        return Nt::client().msg().sendMessage(peer(), builder);
    }

    [[nodiscard]] auto recall() const -> Async::Future<void> {
        return Nt::client().msg().recallMessage(peer(), msgId);
    }

    [[nodiscard]] auto react(std::string emojiId, const bool set = true) const -> Async::Future<void> {
        return Nt::client().msg().setEmojiLike(peer(), msgId, std::move(emojiId), set);
    }
};

struct MessageRecalledEvent {
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int32_t chatType{};
    std::string  peerUid;
    std::int64_t groupId{};
    std::int64_t senderUin{};
    std::string  senderUid;
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::int64_t timestamp{};
    std::string  wording;
};

struct GroupMemberIncreaseEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::string  subType; // "approve" | "invite"
    std::int64_t timestamp{};
};

struct GroupMemberDecreaseEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::string  subType; // "leave" | "kick" | "kick_me"
    std::int64_t timestamp{};
};

struct GroupAdminChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    bool         enabled{};
    std::int64_t timestamp{};
};

struct GroupMuteEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::int64_t durationSeconds{};
    std::int64_t timestamp{};
};

struct GroupWholeMuteEvent {
    std::int64_t groupId{};
    std::int64_t operatorUin{};
    std::string  operatorUid;
    bool         enabled{};
    std::int64_t timestamp{};
};

struct GroupNameChangeEvent {
    std::int64_t groupId{};
    std::int64_t operatorUin{};
    std::string  newName;
    std::int64_t timestamp{};
};

struct GroupCardChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  oldCard;
    std::string  newCard;
    std::int64_t timestamp{};
};

struct GroupTitleChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  title;
    std::int64_t timestamp{};
};

struct GroupEssenceChangeEvent {
    std::int64_t groupId{};
    std::int32_t messageId{};
    std::int64_t msgSeq{};
    std::int64_t senderUin{};
    std::int64_t operatorUin{};
    bool         added{};
    std::int64_t timestamp{};
};

struct GroupReactionEvent {
    std::int64_t groupId{};
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::string  emojiId;
    std::int32_t emojiType{1};
    bool         added{true};
    std::int32_t count{1};
    std::int64_t timestamp{};
};

struct GroupPokeEvent {
    std::int64_t groupId{};
    std::int64_t senderUin{};
    std::int64_t targetUin{};
    std::string  action;
    std::string  suffix;
    std::int64_t timestamp{};
};

struct GroupFileUploadEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  fileId;
    std::string  fileName;
    std::int64_t fileSize{};
    std::int32_t busId{102};
    std::int64_t timestamp{};
};

struct GroupLuckyKingEvent {
    std::int64_t groupId{};
    std::int64_t senderUin{};
    std::int64_t targetUin{};
    std::int64_t timestamp{};
};

struct GroupHonorChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  honorType; // "talkative" | "performer" | "emotion"
    std::int64_t timestamp{};
};

struct GroupDisbandEvent {
    std::int64_t groupId{};
    std::int64_t operatorUin{};
    std::int64_t timestamp{};
};

struct FriendAddEvent {
    std::int64_t userUin{};
    std::string  userUid;
    std::string  nickname;
    std::int64_t timestamp{};
};

struct FriendDeleteEvent {
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t timestamp{};
};

struct FriendPokeEvent {
    std::int64_t senderUin{};
    std::int64_t targetUin{};
    std::string  action;
    std::string  suffix;
    std::int64_t timestamp{};
};

struct FriendFileUploadEvent {
    std::int64_t userUin{};
    std::string  fileId;
    std::string  fileName;
    std::int64_t fileSize{};
    std::string  fileHash;
    std::int64_t timestamp{};
};

struct FriendTypingEvent {
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t timestamp{};
};

struct ProfileLikeEvent {
    std::int64_t operatorUin{};
    std::string  operatorNick;
    std::int32_t count{};
    std::int64_t timestamp{};
};

struct ContactPinChangeEvent {
    std::int32_t chatType{};
    std::string  peerUid;
    std::int64_t peerUin{};
    bool         pinned{};
    std::int64_t timestamp{};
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

    using Message         = EventTopic<"clovernt:message", MessageEvent, false, true, true>;
    using PrivateMessage  = EventTopic<"clovernt:private-message", MessageEvent, false, true, true>;
    using GroupMessage    = EventTopic<"clovernt:group-message", MessageEvent, false, true, true>;
    using TempMessage     = EventTopic<"clovernt:temp-message", MessageEvent, false, true, true>;
    using MessageSent     = EventTopic<"clovernt:message-sent", MessageEvent, false, false, true>;
    using MessageRecalled = EventTopic<"clovernt:message-recalled", MessageRecalledEvent, false, false, true>;

    using GroupMemberIncrease =
            EventTopic<"clovernt:group-member-increase", GroupMemberIncreaseEvent, false, false, true>;
    using GroupMemberDecrease =
            EventTopic<"clovernt:group-member-decrease", GroupMemberDecreaseEvent, false, false, true>;
    using GroupAdminChange   = EventTopic<"clovernt:group-admin-change", GroupAdminChangeEvent, false, false, true>;
    using GroupMute          = EventTopic<"clovernt:group-mute", GroupMuteEvent, false, false, true>;
    using GroupWholeMute     = EventTopic<"clovernt:group-whole-mute", GroupWholeMuteEvent, false, false, true>;
    using GroupNameChange    = EventTopic<"clovernt:group-name-change", GroupNameChangeEvent, false, false, true>;
    using GroupCardChange    = EventTopic<"clovernt:group-card-change", GroupCardChangeEvent, false, false, true>;
    using GroupTitleChange   = EventTopic<"clovernt:group-title-change", GroupTitleChangeEvent, false, false, true>;
    using GroupEssenceChange = EventTopic<"clovernt:group-essence-change", GroupEssenceChangeEvent, false, false, true>;
    using GroupReaction      = EventTopic<"clovernt:group-reaction", GroupReactionEvent, false, false, true>;
    using GroupPoke          = EventTopic<"clovernt:group-poke", GroupPokeEvent, false, false, true>;
    using GroupFileUpload    = EventTopic<"clovernt:group-file-upload", GroupFileUploadEvent, false, false, true>;
    using GroupLuckyKing     = EventTopic<"clovernt:group-lucky-king", GroupLuckyKingEvent, false, false, true>;
    using GroupHonorChange   = EventTopic<"clovernt:group-honor-change", GroupHonorChangeEvent, false, false, true>;
    using GroupDisband       = EventTopic<"clovernt:group-disband", GroupDisbandEvent, false, false, true>;

    using FriendAdd        = EventTopic<"clovernt:friend-add", FriendAddEvent, false, false, true>;
    using FriendDelete     = EventTopic<"clovernt:friend-delete", FriendDeleteEvent, false, false, true>;
    using FriendPoke       = EventTopic<"clovernt:friend-poke", FriendPokeEvent, false, false, true>;
    using FriendFileUpload = EventTopic<"clovernt:friend-file-upload", FriendFileUploadEvent, false, false, true>;
    using FriendTyping     = EventTopic<"clovernt:friend-typing", FriendTypingEvent, false, false, true>;
    using ProfileLike      = EventTopic<"clovernt:profile-like", ProfileLikeEvent, false, false, true>;
    using ContactPinChange = EventTopic<"clovernt:contact-pin-change", ContactPinChangeEvent, false, false, true>;

    using FriendRequest = EventTopic<"clovernt:friend-request", Nt::FriendRequestInfo, false, false, true>;
    using GroupRequest  = EventTopic<"clovernt:group-request", Nt::GroupRequestInfo, false, false, true>;

} // namespace Events

} // namespace CloverNT::Event
