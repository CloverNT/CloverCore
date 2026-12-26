#include <CloverNT/Nt/MessageBuilder.hpp>

#include <nlohmann/json.hpp>

#include <charconv>
#include <concepts>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace CloverNT::Nt {

namespace {

    [[nodiscard]] auto JsonToInt64Opt(const nlohmann::json& v) -> std::optional<std::int64_t> {
        if (v.is_number_integer()) {
            return v.get<std::int64_t>();
        }
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (!s.empty()) {
                std::int64_t out     = 0;
                const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
                if (ec == std::errc{} && ptr == s.data() + s.size()) {
                    return out;
                }
            }
        }
        return std::nullopt;
    }

    template <class FieldT>
    void ReadJsonField(const nlohmann::json& j, const std::string_view key, FieldT& dst) {
        const auto it = j.find(key);
        if (it == j.end() || it->is_null()) {
            return;
        }
        if constexpr (std::same_as<FieldT, std::string>) {
            if (it->is_string()) {
                dst = it->get<std::string>();
            }
        } else if constexpr (std::same_as<FieldT, bool>) {
            if (it->is_boolean()) {
                dst = it->get<bool>();
            }
        } else if constexpr (std::same_as<FieldT, double>) {
            if (it->is_number()) {
                dst = it->get<double>();
            }
        } else if constexpr (std::integral<FieldT>) {
            if (const auto n = JsonToInt64Opt(*it)) {
                dst = static_cast<FieldT>(*n);
            }
        }
    }

    [[nodiscard]] auto SegmentToJson(const MessageSegment& seg) -> nlohmann::json {
        return seg.visit([]<class SegT>(const SegT& value) -> nlohmann::json {
            nlohmann::json j             = nlohmann::json::object();
            j["type"]                    = std::string{SegmentTypeName<SegT>()};
            constexpr std::size_t kArity = Reflect::aggregateArity<SegT>;
            if constexpr (kArity > 0) {
                auto refs = Reflect::TieAggregate(value);
                [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                    (
                            [&] {
                                constexpr auto kName = Reflect::aggregateFieldName<SegT, Is>;
                                const auto&    field = std::get<Is>(refs);
                                using FieldT         = std::remove_cvref_t<decltype(field)>;
                                if constexpr (std::same_as<FieldT, std::string>) {
                                    if (!field.empty()) {
                                        j[std::string{kName}] = field;
                                    }
                                } else {
                                    j[std::string{kName}] = field;
                                }
                            }(),
                            ...);
                }(std::make_index_sequence<kArity>{});
            }
            return j;
        });
    }

    [[nodiscard]] auto SegmentFromJson(const nlohmann::json& j) -> MessageSegment {
        if (!j.is_object()) {
            return ToSegment(TextSeg{});
        }
        const auto type = j.value("type", std::string{});
        if (type == "rawMsgBody") {
            return ToSegment(RawSeg{
                    .kind    = "rawMsgBody",
                    .payload = j.value("payload", j.value("text", std::string{})),
                    .summary = j.value("summary", std::string{}),
            });
        }

        std::optional<MessageSegment> out;
        [&]<std::size_t... Alts>(std::index_sequence<Alts...>) {
            (
                    [&] {
                        if (out) {
                            return;
                        }
                        using Alt = std::variant_alternative_t<Alts, SegmentPayload>;
                        if (type != SegmentTypeName<Alt>()) {
                            return;
                        }
                        Alt            seg{};
                        constexpr auto kArity = Reflect::aggregateArity<Alt>;
                        if constexpr (kArity > 0) {
                            auto refs = Reflect::TieAggregate(seg);
                            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                                (ReadJsonField(j, Reflect::aggregateFieldName<Alt, Is>, std::get<Is>(refs)), ...);
                            }(std::make_index_sequence<kArity>{});
                        }
                        out.emplace(std::move(seg));
                    }(),
                    ...);
        }(std::make_index_sequence<std::variant_size_v<SegmentPayload>>{});

        if (out) {
            return std::move(*out);
        }
        return ToSegment(RawSeg{.kind = type, .payload = j.dump()});
    }

} // namespace

auto EncodeForwardNodesJson(const std::span<const ForwardNode> nodes) -> std::string {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& [senderUin, senderUid, senderName, timestamp, peer, msgId, segments]: nodes) {
        nlohmann::json segs = nlohmann::json::array();
        for (const auto& seg: segments) {
            segs.push_back(SegmentToJson(seg));
        }
        nlohmann::json entry{
                {"senderUin", senderUin},
                {"senderUid", senderUid},
                {"senderName", senderName},
                {"timestamp", timestamp},
                {"msgId", msgId},
                {"segments", std::move(segs)},
        };
        if (peer) {
            entry["peer"] = nlohmann::json{
                    {"chatType", peer->chatType},
                    {"peerUid", peer->peerUid},
                    {"guildId", peer->guildId},
            };
        }
        arr.push_back(std::move(entry));
    }
    return arr.dump();
}

auto DecodeForwardNodesJson(const std::string_view jsonText) -> std::vector<ForwardNode> {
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
            n.senderUin = JsonToInt64Opt(item["senderUin"]).value_or(0);
        }
        n.senderUid  = item.value("senderUid", std::string{});
        n.senderName = item.value("senderName", std::string{});
        if (item.contains("timestamp")) {
            n.timestamp = JsonToInt64Opt(item["timestamp"]).value_or(0);
        }
        if (item.contains("peer") && item["peer"].is_object()) {
            const auto& pObj = item["peer"];
            Peer        p{};
            if (pObj.contains("chatType")) {
                p.chatType = static_cast<std::int32_t>(JsonToInt64Opt(pObj["chatType"]).value_or(0));
            }
            p.peerUid = pObj.value("peerUid", std::string{});
            p.guildId = pObj.value("guildId", std::string{});
            if (p.chatType != 0 || !p.peerUid.empty()) {
                n.peer = std::move(p);
            }
        }
        n.msgId = item.value("msgId", std::string{});
        if (item.contains("segments") && item["segments"].is_array()) {
            for (const auto& s: item["segments"]) {
                n.segments.push_back(SegmentFromJson(s));
            }
        }
        out.push_back(std::move(n));
    }
    return out;
}

} // namespace CloverNT::Nt
