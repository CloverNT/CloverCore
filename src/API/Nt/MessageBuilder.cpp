#include <CloverNT/API/Nt/MessageBuilder.hpp>

#include <nlohmann/json.hpp>

#include <charconv>

namespace CloverNT::Nt {

namespace {

    auto jsonToInt64Opt(const nlohmann::json& v) -> std::optional<std::int64_t> {
        if (v.is_number_integer()) {
            return v.get<std::int64_t>();
        }
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (!s.empty()) {
                std::int64_t out = 0;
                const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
                if (ec == std::errc{} && ptr == s.data() + s.size()) {
                    return out;
                }
            }
        }
        return std::nullopt;
    }

    auto segmentToJson(const MessageSegment& s) -> nlohmann::json {
        nlohmann::json j{{"type", s.type}};
        if (s.text)
            j["text"] = *s.text;
        if (s.uin)
            j["uin"] = *s.uin;
        if (s.uid)
            j["uid"] = *s.uid;
        if (s.name)
            j["name"] = *s.name;
        if (s.id)
            j["id"] = *s.id;
        if (s.file)
            j["file"] = *s.file;
        if (s.url)
            j["url"] = *s.url;
        if (s.md5)
            j["md5"] = *s.md5;
        if (s.summary)
            j["summary"] = *s.summary;
        if (s.size)
            j["size"] = *s.size;
        if (s.width)
            j["width"] = *s.width;
        if (s.height)
            j["height"] = *s.height;
        if (s.duration)
            j["duration"] = *s.duration;
        if (s.subType)
            j["subType"] = *s.subType;
        if (s.extra)
            j["extra"] = *s.extra;
        return j;
    }

    auto segmentFromJson(const nlohmann::json& j) -> MessageSegment {
        MessageSegment s = {};
        if (!j.is_object()) {
            return s;
        }
        s.type = j.value("type", "");
        if (j.contains("text") && j["text"].is_string())
            s.text = j["text"].get<std::string>();
        if (j.contains("uin")) {
            if (const auto v = jsonToInt64Opt(j["uin"])) {
                s.uin = *v;
            }
        }
        if (j.contains("uid") && j["uid"].is_string())
            s.uid = j["uid"].get<std::string>();
        if (j.contains("name") && j["name"].is_string())
            s.name = j["name"].get<std::string>();
        if (j.contains("id") && j["id"].is_string())
            s.id = j["id"].get<std::string>();
        if (j.contains("file") && j["file"].is_string())
            s.file = j["file"].get<std::string>();
        if (j.contains("url") && j["url"].is_string())
            s.url = j["url"].get<std::string>();
        if (j.contains("md5") && j["md5"].is_string())
            s.md5 = j["md5"].get<std::string>();
        if (j.contains("summary") && j["summary"].is_string())
            s.summary = j["summary"].get<std::string>();
        if (j.contains("size")) {
            if (const auto v = jsonToInt64Opt(j["size"])) {
                s.size = *v;
            }
        }
        if (j.contains("width") && j["width"].is_number_integer())
            s.width = j["width"].get<std::int32_t>();
        if (j.contains("height") && j["height"].is_number_integer())
            s.height = j["height"].get<std::int32_t>();
        if (j.contains("duration") && j["duration"].is_number_integer())
            s.duration = j["duration"].get<std::int32_t>();
        if (j.contains("subType") && j["subType"].is_number_integer())
            s.subType = j["subType"].get<std::int32_t>();
        if (j.contains("extra") && j["extra"].is_object()) {
            std::map<std::string, std::string> ex;
            for (const auto& [k, v]: j["extra"].items()) {
                if (v.is_string()) {
                    ex[k] = v.get<std::string>();
                }
            }
            s.extra = std::move(ex);
        }
        return s;
    }

} // namespace

auto encodeForwardNodesJson(const std::span<const ForwardNode> nodes) -> std::string {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& [senderUin, senderUid, senderName, timestamp, messageId, msgId, segments]: nodes) {
        nlohmann::json segs = nlohmann::json::array();
        for (const auto& seg: segments) {
            segs.push_back(segmentToJson(seg));
        }
        arr.push_back(nlohmann::json{
                {"senderUin", senderUin},
                {"senderUid", senderUid},
                {"senderName", senderName},
                {"timestamp", timestamp},
                {"messageId", messageId},
                {"msgId", msgId},
                {"segments", std::move(segs)},
        });
    }
    return arr.dump();
}

auto decodeForwardNodesJson(const std::string_view jsonText) -> std::vector<ForwardNode> {
    std::vector<ForwardNode> out;
    if (jsonText.empty()) {
        return out;
    }
    const auto parsed = nlohmann::json::parse(jsonText, nullptr, false);
    if (!parsed.is_array()) {
        return out;
    }
    for (const auto& item: parsed) {
        if (!item.is_object()) {
            continue;
        }
        ForwardNode n;
        if (item.contains("senderUin")) {
            n.senderUin = jsonToInt64Opt(item["senderUin"]).value_or(0);
        }
        n.senderUid  = item.value("senderUid", std::string{});
        n.senderName = item.value("senderName", std::string{});
        if (item.contains("timestamp")) {
            n.timestamp = jsonToInt64Opt(item["timestamp"]).value_or(0);
        }
        n.messageId  = item.value("messageId", std::int32_t{0});
        n.msgId      = item.value("msgId", std::string{});
        if (item.contains("segments") && item["segments"].is_array()) {
            for (const auto& s: item["segments"]) {
                n.segments.push_back(segmentFromJson(s));
            }
        }
        out.push_back(std::move(n));
    }
    return out;
}

} // namespace CloverNT::Nt
