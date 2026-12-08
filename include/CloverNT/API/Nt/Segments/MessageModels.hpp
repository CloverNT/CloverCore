#pragma once
#include <CloverNT/API/Nt/Segments/ElementSegments.hpp>
#include <CloverNT/API/Nt/Types/MessageTypes.hpp>
#include <CloverNT/API/Nt/Types/VasTypes.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Nt {

struct ForwardNode {
    std::int64_t                senderUin{};
    std::string                 senderUid;
    std::string                 senderName;
    std::int64_t                timestamp{};
    std::int32_t                messageId{};
    std::string                 msgId;
    std::vector<MessageSegment> segments;
};

struct ForwardMessageItem {
    std::string                 msgId;
    std::int64_t                msgSeq{};
    std::int64_t                timestamp{};
    std::int64_t                senderUin{};
    std::string                 senderUid;
    std::string                 senderName;
    std::string                 rawText;
    std::vector<MessageSegment> segments;
};

struct MessageRecord {
    std::int32_t                  messageId{};
    std::string                   msgId;
    std::int64_t                  msgSeq{};
    std::int64_t                  msgRandom{};
    std::int64_t                  timestamp{};
    std::int32_t                  chatType{};
    std::string                   subType; // "friend" | "group" | "temp" | "self"
    std::string                   peerUid;
    std::int64_t                  peerUin{};
    std::int64_t                  groupId{};
    std::string                   groupName;
    std::int64_t                  senderUin{};
    std::string                   senderUid;
    std::string                   senderName;
    std::string                   senderCard;
    std::string                   senderRole;
    std::string                   senderTitle;
    std::int32_t                  senderSex{};
    std::int32_t                  senderAge{};
    std::int32_t                  senderLevel{};
    std::string                   senderArea;
    std::string                   rawText;
    std::vector<MessageSegment>   segments;
    std::optional<QuotedMessage>  quote;
    std::optional<MessageVasInfo> vasInfo;
};

} // namespace CloverNT::Nt
