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
#include <utility>
#include <vector>

namespace CloverNT::Event {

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
    std::string                       rawText;
    std::vector<Nt::MessageSegment>   segments;
    std::optional<Nt::QuotedMessage>  quote;
    std::optional<Nt::MessageVasInfo> vasInfo;
    std::int64_t                      selfUin{};
    std::string                       selfUid;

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

namespace Events {

    using Message         = EventTopic<"clovernt:message", MessageEvent, false, true, true>;
    using PrivateMessage  = EventTopic<"clovernt:private-message", MessageEvent, false, true, true>;
    using GroupMessage    = EventTopic<"clovernt:group-message", MessageEvent, false, true, true>;
    using TempMessage     = EventTopic<"clovernt:temp-message", MessageEvent, false, true, true>;
    using MessageSent     = EventTopic<"clovernt:message-sent", MessageEvent, false, false, true>;
    using MessageRecalled = EventTopic<"clovernt:message-recalled", MessageRecalledEvent, false, false, true>;

} // namespace Events

} // namespace CloverNT::Event
