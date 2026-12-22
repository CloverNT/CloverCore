#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

struct SendMessageResult {
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t timestamp{};
    std::int32_t chatType{};
    std::string  peerUid;
    std::string  forwardResId;
};

struct QuotedMessage {
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t senderUin{};
    std::string  senderUid;
    std::string  senderName;
    std::int64_t timestamp{};
    std::string  rawText;
};

struct EmojiLikeUserInfo {
    std::string  uid;
    std::int64_t uin{};
    std::string  nickName;
    std::string  emojiId;
    std::int32_t emojiType{1};
};

struct UrlPreviewInfo {
    std::string url;
    std::string title;
    std::string summary;
    std::string imageUrl;
    std::string siteName;
};

} // namespace CloverNT::Nt
