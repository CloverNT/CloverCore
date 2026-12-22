#pragma once

#include <CloverNT/API/Reflect/Wire.hpp>

#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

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
    std::int32_t width{};
    std::int32_t height{};
};

struct ReplySeg {
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t senderUin{};
    std::string  senderUid;
    std::string  text;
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

struct VoiceSeg {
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
    std::string  folderId;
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

struct ForwardSeg {
    std::string resId;
    std::string prompt;
    std::string summary;
    std::string source;
    std::string arkJson;
    std::string nodesJson;
};

struct RawSeg {
    std::string kind;
    std::string payload;
    std::string summary;
};

using SegmentPayload = std::variant<TextSeg,
                                    AtSeg,
                                    AtAllSeg,
                                    FaceSeg,
                                    MarketFaceSeg,
                                    ReplySeg,
                                    ImageSeg,
                                    VoiceSeg,
                                    VideoSeg,
                                    FileSeg,
                                    JsonSeg,
                                    XmlSeg,
                                    MarkdownSeg,
                                    DiceSeg,
                                    RpsSeg,
                                    PokeSeg,
                                    LocationSeg,
                                    MusicSeg,
                                    ContactSeg,
                                    ForwardSeg,
                                    RawSeg>;

template <class SegT>
[[nodiscard]] consteval auto SegmentTypeName() noexcept -> std::string_view {
    using Clean = std::remove_cvref_t<SegT>;
    if constexpr (std::same_as<Clean, TextSeg>) {
        return "text";
    } else if constexpr (std::same_as<Clean, AtSeg>) {
        return "at";
    } else if constexpr (std::same_as<Clean, AtAllSeg>) {
        return "atAll";
    } else if constexpr (std::same_as<Clean, FaceSeg>) {
        return "face";
    } else if constexpr (std::same_as<Clean, MarketFaceSeg>) {
        return "marketFace";
    } else if constexpr (std::same_as<Clean, ReplySeg>) {
        return "reply";
    } else if constexpr (std::same_as<Clean, ImageSeg>) {
        return "image";
    } else if constexpr (std::same_as<Clean, VoiceSeg>) {
        return "voice";
    } else if constexpr (std::same_as<Clean, VideoSeg>) {
        return "video";
    } else if constexpr (std::same_as<Clean, FileSeg>) {
        return "file";
    } else if constexpr (std::same_as<Clean, JsonSeg>) {
        return "json";
    } else if constexpr (std::same_as<Clean, XmlSeg>) {
        return "xml";
    } else if constexpr (std::same_as<Clean, MarkdownSeg>) {
        return "markdown";
    } else if constexpr (std::same_as<Clean, DiceSeg>) {
        return "dice";
    } else if constexpr (std::same_as<Clean, RpsSeg>) {
        return "rps";
    } else if constexpr (std::same_as<Clean, PokeSeg>) {
        return "poke";
    } else if constexpr (std::same_as<Clean, LocationSeg>) {
        return "location";
    } else if constexpr (std::same_as<Clean, MusicSeg>) {
        return "music";
    } else if constexpr (std::same_as<Clean, ContactSeg>) {
        return "contact";
    } else if constexpr (std::same_as<Clean, ForwardSeg>) {
        return "forward";
    } else if constexpr (std::same_as<Clean, RawSeg>) {
        return "raw";
    } else {
        static_assert(!std::same_as<Clean, Clean>, "CloverNT::Nt: unknown message segment alternative");
        return {};
    }
}

struct MessageSegment {
    SegmentPayload payload{TextSeg{}};

    MessageSegment() = default;

    template <class SegT>
        requires(!std::same_as<std::remove_cvref_t<SegT>, MessageSegment> &&
                 std::constructible_from<SegmentPayload, SegT>)
    // ReSharper disable once CppNonExplicitConvertingConstructor
    MessageSegment(SegT&& seg) : payload(std::forward<SegT>(seg)) {}

    [[nodiscard]] auto typeName() const noexcept -> std::string_view {
        return std::visit([]<class SegT>(const SegT&) noexcept { return SegmentTypeName<SegT>(); }, payload);
    }

    template <class SegT>
    [[nodiscard]] bool is() const noexcept {
        return std::holds_alternative<SegT>(payload);
    }

    template <class SegT>
    [[nodiscard]] auto as() -> SegT& {
        return std::get<SegT>(payload);
    }

    template <class SegT>
    [[nodiscard]] auto as() const -> const SegT& {
        return std::get<SegT>(payload);
    }

    template <class SegT>
    [[nodiscard]] auto asIf() noexcept -> SegT* {
        return std::get_if<SegT>(&payload);
    }

    template <class SegT>
    [[nodiscard]] auto asIf() const noexcept -> const SegT* {
        return std::get_if<SegT>(&payload);
    }

    template <class Visitor>
    decltype(auto) visit(Visitor&& vis) {
        return std::visit(std::forward<Visitor>(vis), payload);
    }

    template <class Visitor>
    decltype(auto) visit(Visitor&& vis) const {
        return std::visit(std::forward<Visitor>(vis), payload);
    }
};

template <class SegT>
    requires(!std::same_as<std::remove_cvref_t<SegT>, MessageSegment> && std::constructible_from<SegmentPayload, SegT>)
[[nodiscard]] inline auto ToSegment(SegT&& seg) -> MessageSegment {
    return MessageSegment{std::forward<SegT>(seg)};
}

} // namespace CloverNT::Nt

namespace CloverNT::Reflect {

template <>
struct DisableAggregate<Nt::MessageSegment> : std::true_type {};

template <>
struct MarshalTraits<Nt::MessageSegment> {
    static auto toBridge(const Nt::MessageSegment& seg, MarshalContext& ctx) -> Expected<BridgeValue> {
        return seg.visit([&]<class SegT>(const SegT& value) -> Expected<BridgeValue> {
            BridgeValue::Object obj;
            constexpr std::size_t kArity = aggregateArity<SegT>;
            obj.reserve(kArity + 1);
            obj.emplace_back("type", BridgeValue{std::string{Nt::SegmentTypeName<SegT>()}});

            std::optional<Error> err;
            if constexpr (kArity > 0) {
                auto refs = TieAggregate(value);
                [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                    (
                            [&] {
                                if (err) {
                                    return;
                                }
                                constexpr auto kName = aggregateFieldName<SegT, Is>;
                                auto           elem  = Reflect::ToBridge(std::get<Is>(refs), ctx);
                                if (!elem) {
                                    err = PrependErrorPath(std::move(elem).error(), "." + std::string(kName));
                                    return;
                                }
                                obj.emplace_back(std::string(kName), std::move(*elem));
                            }(),
                            ...);
                }(std::make_index_sequence<kArity>{});
            }
            if (err) {
                return Unexpected(*err);
            }
            return BridgeValue{std::move(obj)};
        });
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<Nt::MessageSegment> {
        const auto* obj    = std::get_if<BridgeValue::Object>(&v.data);
        const auto* remote = std::get_if<RemoteObject>(&v.data);
        if (obj == nullptr && (remote == nullptr || !*remote)) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                    "expected MessageSegment object, got " + std::string(v.kindName()));
        }

        std::optional<BridgeValue> typeFetched;
        const BridgeValue*         typeVal = nullptr;
        if (obj != nullptr) {
            typeVal = v.findField("type");
        } else {
            auto rawType = (*remote)->getProperty("type");
            if (!rawType) {
                return Unexpected(PrependErrorPath(std::move(rawType).error(), ".type"));
            }
            typeFetched.emplace(std::move(*rawType));
            typeVal = &*typeFetched;
        }
        if (typeVal == nullptr) {
            return BridgeUnexpected(BridgeErrorCode::MissingField, "MessageSegment missing required 'type' field");
        }
        auto typeStr = Reflect::FromBridge<std::string>(*typeVal, ctx);
        if (!typeStr) {
            return Unexpected(PrependErrorPath(std::move(typeStr).error(), ".type"));
        }

        std::optional<Expected<Nt::MessageSegment>> matched;
        [&]<std::size_t... Alts>(std::index_sequence<Alts...>) {
            (
                    [&] {
                        if (matched) {
                            return;
                        }
                        using Alt = std::variant_alternative_t<Alts, Nt::SegmentPayload>;
                        if (*typeStr != Nt::SegmentTypeName<Alt>()) {
                            return;
                        }
                        Alt                  out{};
                        std::optional<Error> err;
                        constexpr auto       kArity = aggregateArity<Alt>;
                        if constexpr (kArity > 0) {
                            auto refs = TieAggregate(out);
                            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                                (
                                        [&] {
                                            if (err) {
                                                return;
                                            }
                                            constexpr auto kFieldName = aggregateFieldName<Alt, Is>;
                                            using FieldT = std::remove_cvref_t<decltype(std::get<Is>(refs))>;

                                            std::optional<BridgeValue> fetched;
                                            const BridgeValue*         fieldPtr = nullptr;
                                            if (obj != nullptr) {
                                                fieldPtr = v.findField(kFieldName);
                                            } else {
                                                auto hasProp = (*remote)->hasProperty(kFieldName);
                                                if (!hasProp) {
                                                    err = PrependErrorPath(std::move(hasProp).error(),
                                                                           "." + std::string(kFieldName));
                                                    return;
                                                }
                                                if (*hasProp) {
                                                    auto rawProp = (*remote)->getProperty(kFieldName);
                                                    if (!rawProp) {
                                                        err = PrependErrorPath(std::move(rawProp).error(),
                                                                               "." + std::string(kFieldName));
                                                        return;
                                                    }
                                                    fetched.emplace(std::move(*rawProp));
                                                    fieldPtr = &*fetched;
                                                }
                                            }
                                            if (fieldPtr == nullptr || fieldPtr->isNull()) {
                                                return;
                                            }
                                            auto converted = Reflect::FromBridge<FieldT>(*fieldPtr, ctx);
                                            if (!converted) {
                                                err = PrependErrorPath(std::move(converted).error(),
                                                                       "." + std::string(kFieldName));
                                                return;
                                            }
                                            std::get<Is>(refs) = std::move(*converted);
                                        }(),
                                        ...);
                            }(std::make_index_sequence<kArity>{});
                        }
                        if (err) {
                            matched.emplace(Unexpected(*err));
                        } else {
                            matched.emplace(Nt::MessageSegment{std::move(out)});
                        }
                    }(),
                    ...);
        }(std::make_index_sequence<std::variant_size_v<Nt::SegmentPayload>>{});

        if (!matched) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "unknown MessageSegment type: '" + *typeStr + "'");
        }
        return std::move(*matched);
    }

    static auto schema() -> const TypeSchema* {
        return SchemaOf<Nt::SegmentPayload>();
    }
};

template <>
struct WireCodec<Nt::MessageSegment> {
    static auto canonicalSig() -> std::string {
        return WireDetail::CanonicalWireSig<Nt::SegmentPayload>();
    }

    static auto encode(WireWriter& w, const Nt::MessageSegment& v) -> Expected<void> {
        return WireCodec<Nt::SegmentPayload>::encode(w, v.payload);
    }

    static auto decode(WireReader& r) -> Expected<Nt::MessageSegment> {
        auto decoded = WireCodec<Nt::SegmentPayload>::decode(r);
        if (!decoded) {
            return Unexpected(std::move(decoded).error());
        }
        return Nt::MessageSegment{std::move(*decoded)};
    }
};

} // namespace CloverNT::Reflect
