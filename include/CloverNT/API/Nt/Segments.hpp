#pragma once

#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

struct TextSeg {
    std::string text;
};

struct AtSeg {
    std::int64_t uin{};
    std::string  uid;
    std::string  name;
};

struct AtAllSeg {};

struct FaceSeg {
    std::int32_t id{};
    std::string  name;
    bool         isLarge{};
};

struct MarketFaceSeg {
    std::string  emojiId;
    std::int32_t emojiPackageId{};
    std::string  key;
    std::string  summary;
};

struct ReplySeg {
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t senderUin{};
    std::string  senderUid;
};

struct ImageSeg {
    std::string  file;
    std::string  url;
    std::string  path;
    std::string  md5;
    std::string  fileUuid;
    std::int32_t width{};
    std::int32_t height{};
    std::int64_t size{};
    std::int32_t subType{}; // 0 = normal image, 1 = sticker
    std::string  summary;
};

struct RecordSeg {
    std::string  file;
    std::string  url;
    std::string  path;
    std::string  md5;
    std::string  fileUuid;
    std::int32_t duration{};
    std::int64_t size{};
    bool         magic{};
};

struct VideoSeg {
    std::string  file;
    std::string  thumb;
    std::string  url;
    std::string  path;
    std::string  md5;
    std::string  fileUuid;
    std::int32_t duration{};
    std::int32_t width{};
    std::int32_t height{};
    std::int64_t size{};
};

struct FileSeg {
    std::string  file;
    std::string  name;
    std::string  url;
    std::string  path;
    std::string  fileId;
    std::string  md5;
    std::int64_t size{};
};

struct JsonSeg {
    std::string data;
};

struct XmlSeg {
    std::string  data;
    std::int32_t serviceId{60};
};

struct MarkdownSeg {
    std::string content;
};

struct DiceSeg {
    std::int32_t value{}; // 1..6 (0 = random on send)
};

struct RpsSeg {
    std::int32_t value{}; // 1..3 (0 = random on send)
};

struct PokeSeg {
    std::int32_t pokeType{1};
    std::int32_t pokeId{};
    std::int32_t strength{};
    std::string  name;
};

struct LocationSeg {
    double      lat{};
    double      lon{};
    std::string title;
    std::string address;
};

struct MusicSeg {
    std::string platform; // "qq" | "163" | "xm" | "custom"
    std::string id;
    std::string url;
    std::string audio;
    std::string title;
    std::string content;
    std::string image;
};

struct ContactSeg {
    std::string  contactType; // "qq" | "group"
    std::int64_t id{};
    std::string  title;
};

struct MessageSegment {
    std::string                                       type;
    std::optional<std::string>                        text;
    std::optional<std::int64_t>                       uin;
    std::optional<std::string>                        uid;
    std::optional<std::string>                        name;
    std::optional<std::string>                        id;
    std::optional<std::string>                        file;
    std::optional<std::string>                        url;
    std::optional<std::string>                        md5;
    std::optional<std::string>                        summary;
    std::optional<std::int64_t>                       size;
    std::optional<std::int32_t>                       width;
    std::optional<std::int32_t>                       height;
    std::optional<std::int32_t>                       duration;
    std::optional<std::int32_t>                       subType;
    std::optional<std::map<std::string, std::string>> extra;
};

[[nodiscard]] inline auto toSegment(TextSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "text";
    out.text = std::move(s.text);
    return out;
}

[[nodiscard]] inline auto toSegment(AtSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "at";
    if (s.uin != 0) {
        out.uin = s.uin;
    }
    if (!s.uid.empty()) {
        out.uid = std::move(s.uid);
    }
    if (!s.name.empty()) {
        out.name = std::move(s.name);
    }
    return out;
}

[[nodiscard]] inline auto toSegment(AtAllSeg) -> MessageSegment {
    return MessageSegment{.type = "atAll"};
}

[[nodiscard]] inline auto toSegment(FaceSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "face";
    out.id   = std::to_string(s.id);
    if (!s.name.empty()) {
        out.name = std::move(s.name);
    }
    if (s.isLarge) {
        out.subType = 1;
    }
    return out;
}

[[nodiscard]] inline auto toSegment(MarketFaceSeg s) -> MessageSegment {
    MessageSegment out;
    out.type  = "marketFace";
    out.id    = std::move(s.emojiId);
    out.width = s.emojiPackageId;
    out.md5   = std::move(s.key);
    if (!s.summary.empty()) {
        out.summary = std::move(s.summary);
    }
    return out;
}

[[nodiscard]] inline auto toSegment(ReplySeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "reply";
    if (s.messageId != 0) {
        out.id = std::to_string(s.messageId);
    } else if (!s.msgId.empty()) {
        out.id = std::move(s.msgId);
    }
    if (s.msgSeq != 0) {
        out.size = s.msgSeq;
    }
    if (s.senderUin != 0) {
        out.uin = s.senderUin;
    }
    if (!s.senderUid.empty()) {
        out.uid = std::move(s.senderUid);
    }
    if (!s.msgId.empty() && s.messageId != 0) {
        out.extra = std::map<std::string, std::string>{{"msgId", std::move(s.msgId)}};
    }
    return out;
}

[[nodiscard]] inline auto toSegment(ImageSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "image";
    if (!s.file.empty()) {
        out.file = std::move(s.file);
    } else if (!s.path.empty()) {
        out.file = s.path;
    }
    if (!s.url.empty()) {
        out.url = std::move(s.url);
    }
    if (!s.md5.empty()) {
        out.md5 = std::move(s.md5);
    }
    if (!s.fileUuid.empty()) {
        out.id = std::move(s.fileUuid);
    }
    if (!s.summary.empty()) {
        out.summary = std::move(s.summary);
    }
    if (s.size > 0) {
        out.size = s.size;
    }
    if (s.width > 0) {
        out.width = s.width;
    }
    if (s.height > 0) {
        out.height = s.height;
    }
    if (s.subType != 0) {
        out.subType = s.subType;
    }
    if (!s.path.empty()) {
        out.extra = std::map<std::string, std::string>{{"path", std::move(s.path)}};
    }
    return out;
}

[[nodiscard]] inline auto toSegment(RecordSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "record";
    if (!s.file.empty()) {
        out.file = std::move(s.file);
    } else if (!s.path.empty()) {
        out.file = s.path;
    }
    if (!s.url.empty()) {
        out.url = std::move(s.url);
    }
    if (!s.md5.empty()) {
        out.md5 = std::move(s.md5);
    }
    if (!s.fileUuid.empty()) {
        out.id = std::move(s.fileUuid);
    }
    if (s.size > 0) {
        out.size = s.size;
    }
    if (s.duration > 0) {
        out.duration = s.duration;
    }
    if (s.magic) {
        out.subType = 1;
    }
    if (!s.path.empty()) {
        out.extra = std::map<std::string, std::string>{{"path", std::move(s.path)}};
    }
    return out;
}

[[nodiscard]] inline auto toSegment(VideoSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "video";
    if (!s.file.empty()) {
        out.file = std::move(s.file);
    }
    if (!s.url.empty()) {
        out.url = std::move(s.url);
    }
    if (!s.md5.empty()) {
        out.md5 = std::move(s.md5);
    }
    if (!s.fileUuid.empty()) {
        out.id = std::move(s.fileUuid);
    }
    if (s.size > 0) {
        out.size = s.size;
    }
    if (s.width > 0) {
        out.width = s.width;
    }
    if (s.height > 0) {
        out.height = s.height;
    }
    if (s.duration > 0) {
        out.duration = s.duration;
    }
    std::map<std::string, std::string> ex;
    if (!s.thumb.empty()) {
        ex["thumb"] = std::move(s.thumb);
    }
    if (!s.path.empty()) {
        ex["path"] = std::move(s.path);
    }
    if (!ex.empty()) {
        out.extra = std::move(ex);
    }
    return out;
}

[[nodiscard]] inline auto toSegment(FileSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "file";
    if (!s.file.empty()) {
        out.file = std::move(s.file);
    }
    if (!s.name.empty()) {
        out.name = std::move(s.name);
    }
    if (!s.url.empty()) {
        out.url = std::move(s.url);
    }
    if (!s.fileId.empty()) {
        out.id = std::move(s.fileId);
    }
    if (!s.md5.empty()) {
        out.md5 = std::move(s.md5);
    }
    if (s.size > 0) {
        out.size = s.size;
    }
    if (!s.path.empty()) {
        out.extra = std::map<std::string, std::string>{{"path", std::move(s.path)}};
    }
    return out;
}

[[nodiscard]] inline auto toSegment(JsonSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "json";
    out.text = std::move(s.data);
    return out;
}

[[nodiscard]] inline auto toSegment(XmlSeg s) -> MessageSegment {
    MessageSegment out;
    out.type    = "xml";
    out.text    = std::move(s.data);
    out.subType = s.serviceId;
    return out;
}

[[nodiscard]] inline auto toSegment(MarkdownSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "markdown";
    out.text = std::move(s.content);
    return out;
}

[[nodiscard]] inline auto toSegment(DiceSeg s) -> MessageSegment {
    MessageSegment out;
    out.type     = "dice";
    out.duration = s.value;
    return out;
}

[[nodiscard]] inline auto toSegment(RpsSeg s) -> MessageSegment {
    MessageSegment out;
    out.type     = "rps";
    out.duration = s.value;
    return out;
}

[[nodiscard]] inline auto toSegment(PokeSeg s) -> MessageSegment {
    MessageSegment out;
    out.type     = "poke";
    out.width    = s.pokeType;
    out.height   = s.pokeId;
    out.duration = s.strength;
    if (!s.name.empty()) {
        out.name = std::move(s.name);
    }
    return out;
}

[[nodiscard]] inline auto toSegment(LocationSeg s) -> MessageSegment {
    MessageSegment out;
    out.type    = "location";
    out.name    = std::move(s.title);
    out.summary = std::move(s.address);
    out.extra   = std::map<std::string, std::string>{
            {"lat", std::to_string(s.lat)},
            {"lon", std::to_string(s.lon)},
    };
    return out;
}

[[nodiscard]] inline auto toSegment(MusicSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "music";
    out.id   = std::move(s.id);
    if (!s.url.empty()) {
        out.url = std::move(s.url);
    }
    if (!s.title.empty()) {
        out.name = std::move(s.title);
    }
    if (!s.content.empty()) {
        out.summary = std::move(s.content);
    }
    std::map<std::string, std::string> ex{{"platform", std::move(s.platform)}};
    if (!s.audio.empty()) {
        ex["audio"] = std::move(s.audio);
    }
    if (!s.image.empty()) {
        ex["image"] = std::move(s.image);
    }
    out.extra = std::move(ex);
    return out;
}

[[nodiscard]] inline auto toSegment(ContactSeg s) -> MessageSegment {
    MessageSegment out;
    out.type = "contact";
    out.uin  = s.id;
    if (!s.title.empty()) {
        out.name = std::move(s.title);
    }
    out.extra = std::map<std::string, std::string>{{"contactType", std::move(s.contactType)}};
    return out;
}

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
    std::int32_t                 messageId{};
    std::string                  msgId;
    std::int64_t                 msgSeq{};
    std::int64_t                 msgRandom{};
    std::int64_t                 timestamp{};
    std::int32_t                 chatType{};
    std::string                  subType; // "friend" | "group" | "temp" | "self"
    std::string                  peerUid;
    std::int64_t                 peerUin{};
    std::int64_t                 groupId{};
    std::string                  groupName;
    std::int64_t                 senderUin{};
    std::string                  senderUid;
    std::string                  senderName;
    std::string                  senderCard;
    std::string                  senderRole;
    std::string                  senderTitle;
    std::int32_t                 senderSex{};
    std::int32_t                 senderAge{};
    std::int32_t                 senderLevel{};
    std::string                  senderArea;
    std::string                  rawText;
    std::vector<MessageSegment>  segments;
    std::optional<QuotedMessage> quote;
};

} // namespace CloverNT::Nt
