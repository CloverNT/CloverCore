#pragma once

#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Enum.hpp>
#include <CloverNT/API/Utils/String.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Command {

struct ParseContext {
    const CommandOrigin&                                      origin;
    std::span<const CommandToken>                             tokens;
    std::size_t                                               index{0};
    const CommandParamSchema&                                 schema;
    std::function<std::vector<std::string>(std::string_view)> lookupSoftEnum;

    [[nodiscard]] bool eof() const noexcept {
        return index >= tokens.size();
    }

    [[nodiscard]] auto remaining() const noexcept -> std::size_t {
        return index < tokens.size() ? (tokens.size() - index) : 0u;
    }

    [[nodiscard]] auto peek() const noexcept -> const CommandToken* {
        return index < tokens.size() ? &tokens[index] : nullptr;
    }

    [[nodiscard]] auto consume() noexcept -> const CommandToken* {
        if (index >= tokens.size()) {
            return nullptr;
        }
        return &tokens[index++];
    }
};

[[nodiscard]] CloverNT_API auto TokenizeSegments(std::span<const Nt::MessageSegment> segments)
        -> Expected<std::vector<CommandToken>>;
[[nodiscard]] CloverNT_API auto TokenizeText(std::string_view text) -> Expected<std::vector<CommandToken>>;

[[nodiscard]] CloverNT_API auto ParseDurationString(std::string_view text) -> Expected<Duration>;
[[nodiscard]] CloverNT_API auto FormatDuration(Duration d) -> std::string;
[[nodiscard]] CloverNT_API auto ParseBoolString(std::string_view text) -> Expected<bool>;
[[nodiscard]] CloverNT_API auto SuggestClosest(std::string_view             input,
                                               std::span<const std::string> candidates,
                                               std::size_t                  maxResults = 3) -> std::vector<std::string>;

[[nodiscard]] CloverNT_API auto ParseInt32Param(ParseContext& ctx) -> Expected<std::int32_t>;
[[nodiscard]] CloverNT_API auto ParseInt64Param(ParseContext& ctx) -> Expected<std::int64_t>;
[[nodiscard]] CloverNT_API auto ParseDoubleParam(ParseContext& ctx) -> Expected<double>;
[[nodiscard]] CloverNT_API auto ParseBoolParam(ParseContext& ctx) -> Expected<bool>;
[[nodiscard]] CloverNT_API auto ParseStringParam(ParseContext& ctx) -> Expected<std::string>;
[[nodiscard]] CloverNT_API auto ParseGreedyTextParam(ParseContext& ctx) -> Expected<GreedyText>;
[[nodiscard]] CloverNT_API auto ParseRawSegmentsParam(ParseContext& ctx) -> Expected<RawSegments>;
[[nodiscard]] CloverNT_API auto ParseUserTargetParam(ParseContext& ctx) -> Expected<UserTarget>;
[[nodiscard]] CloverNT_API auto ParseImageArgParam(ParseContext& ctx) -> Expected<ImageArg>;
[[nodiscard]] CloverNT_API auto ParseDurationParam(ParseContext& ctx) -> Expected<Duration>;
[[nodiscard]] CloverNT_API auto ParseSoftEnumParam(ParseContext& ctx, std::string_view enumName)
        -> Expected<SoftEnumValue>;
[[nodiscard]] CloverNT_API auto ParseEnumStringParam(ParseContext& ctx, std::span<const std::string> values)
        -> Expected<std::string>;
[[nodiscard]] CloverNT_API auto ParseDynamicParam(ParseContext& ctx) -> Expected<Reflect::BridgeValue>;

template <class T, class Enable = void>
struct ParamParser;

template <>
struct ParamParser<std::int32_t> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::Int32, .typeName = "int"};
    }
    static auto parse(ParseContext& ctx) -> Expected<std::int32_t> {
        return ParseInt32Param(ctx);
    }
};

template <>
struct ParamParser<std::int64_t> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::Int64, .typeName = "int64"};
    }
    static auto parse(ParseContext& ctx) -> Expected<std::int64_t> {
        return ParseInt64Param(ctx);
    }
};

template <>
struct ParamParser<double> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::Number, .typeName = "number"};
    }
    static auto parse(ParseContext& ctx) -> Expected<double> {
        return ParseDoubleParam(ctx);
    }
};

template <>
struct ParamParser<float> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::Number, .typeName = "number"};
    }
    static auto parse(ParseContext& ctx) -> Expected<float> {
        auto v = ParseDoubleParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return static_cast<float>(*v);
    }
};

template <>
struct ParamParser<bool> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::Bool, .typeName = "bool"};
    }
    static auto parse(ParseContext& ctx) -> Expected<bool> {
        return ParseBoolParam(ctx);
    }
};

template <>
struct ParamParser<std::string> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::String, .typeName = "string"};
    }
    static auto parse(ParseContext& ctx) -> Expected<std::string> {
        return ParseStringParam(ctx);
    }
};

template <>
struct ParamParser<GreedyText> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::GreedyText, .typeName = "rest"};
    }
    static auto parse(ParseContext& ctx) -> Expected<GreedyText> {
        return ParseGreedyTextParam(ctx);
    }
};

template <>
struct ParamParser<RawSegments> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::RawSegments, .typeName = "segments"};
    }
    static auto parse(ParseContext& ctx) -> Expected<RawSegments> {
        return ParseRawSegmentsParam(ctx);
    }
};

template <>
struct ParamParser<UserTarget> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::UserTarget, .typeName = "user"};
    }
    static auto parse(ParseContext& ctx) -> Expected<UserTarget> {
        return ParseUserTargetParam(ctx);
    }
};

template <>
struct ParamParser<ImageArg> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::ImageArg, .typeName = "image"};
    }
    static auto parse(ParseContext& ctx) -> Expected<ImageArg> {
        return ParseImageArgParam(ctx);
    }
};

template <>
struct ParamParser<Duration> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::Duration, .typeName = "duration"};
    }
    static auto parse(ParseContext& ctx) -> Expected<Duration> {
        return ParseDurationParam(ctx);
    }
};

template <>
struct ParamParser<SoftEnumValue> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{.kind = CommandParamKind::SoftEnum, .typeName = "softEnum"};
    }
    static auto parse(ParseContext& ctx) -> Expected<SoftEnumValue> {
        return ParseSoftEnumParam(ctx, ctx.schema.softEnumName);
    }
};

template <Reflect::FixedString EnumName>
struct ParamParser<SoftEnum<EnumName>> {
    static auto schema() -> CommandParamSchema {
        return CommandParamSchema{
                .kind         = CommandParamKind::SoftEnum,
                .typeName     = std::string(EnumName.view()),
                .softEnumName = std::string(EnumName.view()),
        };
    }

    static auto parse(ParseContext& ctx) -> Expected<SoftEnum<EnumName>> {
        auto parsed = ParseSoftEnumParam(ctx, EnumName.view());
        if (!parsed) {
            return Unexpected(std::move(parsed).error());
        }
        return SoftEnum<EnumName>{std::move(parsed->value)};
    }
};

template <class E>
    requires std::is_enum_v<E>
struct ParamParser<E> {
    static auto schema() -> CommandParamSchema {
        CommandParamSchema out;
        out.kind     = CommandParamKind::Enum;
        out.typeName = std::string(Reflect::shortTypeNameOf<E>.view());
        for (const auto& entry: Reflect::enumEntriesOf<E>) {
            out.enumValues.emplace_back(entry.name);
        }
        return out;
    }

    static auto parse(ParseContext& ctx) -> Expected<E> {
        std::vector<std::string> names;
        names.reserve(Reflect::enumEntriesOf<E>.size());
        for (const auto& entry: Reflect::enumEntriesOf<E>) {
            names.emplace_back(entry.name);
        }
        auto matched = ParseEnumStringParam(ctx, names);
        if (!matched) {
            return Unexpected(std::move(matched).error());
        }
        for (const auto& entry: Reflect::enumEntriesOf<E>) {
            if (Utils::IequalsAscii(entry.name, *matched)) {
                return entry.value;
            }
        }
        return Unexpected(ErrorCategory::Command, CommonErrorCode::ParseFailed, "invalid enum value: " + *matched);
    }
};

template <class T>
struct ParamParser<std::optional<T>> {
    static auto schema() -> CommandParamSchema {
        auto s     = ParamParser<T>::schema();
        s.optional = true;
        return s;
    }

    static auto parse(ParseContext& ctx) -> Expected<std::optional<T>> {
        auto parsed = ParamParser<T>::parse(ctx);
        if (!parsed) {
            return Unexpected(std::move(parsed).error());
        }
        return std::optional<T>{std::move(*parsed)};
    }
};

namespace Detail {

    template <class T>
    struct UnwrapOptional {
        using Type                  = T;
        static constexpr bool value = false;
    };

    template <class T>
    struct UnwrapOptional<std::optional<T>> {
        using Type                  = T;
        static constexpr bool value = true;
    };

    template <class T>
    [[nodiscard]] auto
    MakeParamSchema(std::string name, std::string description, const ParamOptions& opts, const bool forceOptional)
            -> CommandParamSchema {
        using Clean   = std::remove_cvref_t<T>;
        auto s        = ParamParser<Clean>::schema();
        s.name        = std::move(name);
        s.description = std::move(description);
        if (forceOptional || UnwrapOptional<Clean>::value) {
            s.optional = true;
        }
        if (opts.fallbackQuote) {
            s.fallbackQuote = true;
        }
        if (opts.minValue.has_value()) {
            s.minValue = opts.minValue;
        }
        if (opts.maxValue.has_value()) {
            s.maxValue = opts.maxValue;
        }
        if (opts.minLength.has_value()) {
            s.minLength = opts.minLength;
        }
        if (opts.maxLength.has_value()) {
            s.maxLength = opts.maxLength;
        }
        if (!opts.pattern.empty()) {
            s.pattern = opts.pattern;
        }
        if (!opts.defaultDisplay.empty()) {
            s.hasDefault     = true;
            s.defaultDisplay = opts.defaultDisplay;
        }
        if (!opts.softEnumName.empty()) {
            s.softEnumName = opts.softEnumName;
            if (s.typeName.empty() || s.typeName == "softEnum") {
                s.typeName = opts.softEnumName;
            }
        }
        return s;
    }

} // namespace Detail

} // namespace CloverNT::Command
