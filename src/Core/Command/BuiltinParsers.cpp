#include <CloverNT/API/Command/Parser.hpp>
#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Command/Internal.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace CloverNT::Command {

namespace {

    [[nodiscard]] auto LevenshteinDistanceAscii(const std::string_view a, const std::string_view b) -> std::size_t {
        const std::size_t m = a.size();
        const std::size_t n = b.size();
        if (m == 0u) {
            return n;
        }
        if (n == 0u) {
            return m;
        }
        std::vector<std::size_t> prev(n + 1u);
        std::vector<std::size_t> curr(n + 1u);
        for (std::size_t j = 0; j <= n; ++j) {
            prev[j] = j;
        }
        for (std::size_t i = 1; i <= m; ++i) {
            curr[0]       = i;
            const char ca = Utils::ToLowerAsciiChar(a[i - 1u]);
            for (std::size_t j = 1; j <= n; ++j) {
                const char        cb   = Utils::ToLowerAsciiChar(b[j - 1u]);
                const std::size_t cost = ca == cb ? 0u : 1u;
                curr[j]                = (std::min) ({prev[j] + 1u, curr[j - 1u] + 1u, prev[j - 1u] + cost});
            }
            std::swap(prev, curr);
        }
        return prev[n];
    }

    [[nodiscard]] auto FormatCandidatesHint(const std::string_view input, const std::span<const std::string> candidates)
            -> std::string {
        if (const auto suggestions = SuggestClosest(input, candidates, 3u); !suggestions.empty()) {
            std::string hint = " (did you mean: ";
            for (std::size_t i = 0; i < suggestions.size(); ++i) {
                if (i > 0) {
                    hint += ", ";
                }
                hint += suggestions[i];
            }
            hint += "?)";
            return hint;
        }
        if (!candidates.empty() && candidates.size() <= 8u) {
            std::string hint = " (expected one of: ";
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                if (i > 0) {
                    hint += ", ";
                }
                hint += candidates[i];
            }
            hint += ")";
            return hint;
        }
        return {};
    }

    [[nodiscard]] auto TryParsePositiveUin(std::string_view text) noexcept -> std::optional<std::int64_t> {
        if (text.empty()) {
            return std::nullopt;
        }
        if (text.front() == '@') {
            text.remove_prefix(1u);
        }
        if (text.size() < 5u || text.size() > 15u) {
            return std::nullopt;
        }
        for (const char ch: text) {
            if (ch < '0' || ch > '9') {
                return std::nullopt;
            }
        }
        std::int64_t value = 0;
        if (const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            ec != std::errc{} || ptr != text.data() + text.size() || value <= 0) {
            return std::nullopt;
        }
        return value;
    }

    [[nodiscard]] auto MatchDurationUnitMs(const std::string_view unit) noexcept -> std::optional<std::int64_t> {
        if (Utils::IequalsAscii(unit, "ms") || Utils::IequalsAscii(unit, "msec") || unit == "毫秒") {
            return 1LL;
        }
        if (Utils::IequalsAscii(unit, "s") || Utils::IequalsAscii(unit, "sec") || Utils::IequalsAscii(unit, "secs") ||
            Utils::IequalsAscii(unit, "second") || Utils::IequalsAscii(unit, "seconds") || unit == "秒" ||
            unit == "秒钟") {
            return 1000LL;
        }
        if (Utils::IequalsAscii(unit, "m") || Utils::IequalsAscii(unit, "min") || Utils::IequalsAscii(unit, "mins") ||
            Utils::IequalsAscii(unit, "minute") || Utils::IequalsAscii(unit, "minutes") || unit == "分" ||
            unit == "分钟") {
            return 60LL * 1000LL;
        }
        if (Utils::IequalsAscii(unit, "h") || Utils::IequalsAscii(unit, "hr") || Utils::IequalsAscii(unit, "hrs") ||
            Utils::IequalsAscii(unit, "hour") || Utils::IequalsAscii(unit, "hours") || unit == "时" || unit == "小时") {
            return 3600LL * 1000LL;
        }
        if (Utils::IequalsAscii(unit, "d") || Utils::IequalsAscii(unit, "day") || Utils::IequalsAscii(unit, "days") ||
            unit == "天" || unit == "日") {
            return 86400LL * 1000LL;
        }
        if (Utils::IequalsAscii(unit, "w") || Utils::IequalsAscii(unit, "wk") || Utils::IequalsAscii(unit, "week") ||
            Utils::IequalsAscii(unit, "weeks") || unit == "周" || unit == "星期") {
            return 7LL * 86400LL * 1000LL;
        }
        return std::nullopt;
    }

    [[nodiscard]] auto ParamLabel(const CommandParamSchema& schema) -> std::string {
        return schema.name.empty() ? "argument" : "'" + schema.name + "'";
    }

} // namespace

auto SuggestClosest(const std::string_view             input,
                    const std::span<const std::string> candidates,
                    const std::size_t                  maxResults) -> std::vector<std::string> {
    if (input.empty() || candidates.empty() || maxResults == 0u) {
        return {};
    }
    struct Scored {
        std::size_t distance;
        bool        prefix;
        std::string value;
    };
    const std::string   lowerInput = Utils::AsciiLower(input);
    std::vector<Scored> scored;
    const std::size_t   threshold = (std::max<std::size_t>) (2u, input.size() / 2u + 1u);

    for (const auto& cand: candidates) {
        const std::string lowerCand = Utils::AsciiLower(cand);
        const bool        isPrefix  = lowerCand.starts_with(lowerInput) || lowerInput.starts_with(lowerCand);
        if (const std::size_t dist = LevenshteinDistanceAscii(input, cand); isPrefix || dist <= threshold) {
            scored.push_back(Scored{.distance = dist, .prefix = isPrefix, .value = cand});
        }
    }
    std::ranges::sort(scored, [](const Scored& a, const Scored& b) {
        if (a.prefix != b.prefix) {
            return a.prefix > b.prefix;
        }
        if (a.distance != b.distance) {
            return a.distance < b.distance;
        }
        return a.value < b.value;
    });

    std::vector<std::string> out;
    const std::size_t        count = (std::min) (maxResults, scored.size());
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(std::move(scored[i].value));
    }
    return out;
}

auto ParseDurationString(const std::string_view text) -> Expected<Duration> {
    const std::string trimmed = Core::CommandInternal::NormalizeTrimmed(text);
    if (trimmed.empty()) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::ParseFailed, "duration cannot be empty");
    }
    const std::string_view sv = trimmed;

    // Pure non-negative integer -> seconds.
    bool allDigits = true;
    for (const char ch: sv) {
        if (ch < '0' || ch > '9') {
            allDigits = false;
            break;
        }
    }
    if (allDigits) {
        std::int64_t secs = 0;
        if (const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), secs);
            ec != std::errc{} || ptr != sv.data() + sv.size() || secs < 0) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::ParseFailed, "duration overflow: " + trimmed);
        }
        if (secs > (std::numeric_limits<std::int64_t>::max)() / 1000LL) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::ParseFailed, "duration overflow: " + trimmed);
        }
        return Duration{std::chrono::milliseconds{secs * 1000LL}};
    }

    std::size_t  i       = 0;
    std::int64_t totalMs = 0;
    bool         anyPart = false;
    while (i < sv.size()) {
        if (sv[i] == ' ' || sv[i] == '\t') {
            ++i;
            continue;
        }
        const std::size_t numStart = i;
        while (i < sv.size() && sv[i] >= '0' && sv[i] <= '9') {
            ++i;
        }
        if (i == numStart) {
            return Unexpected(ErrorCategory::Command,
                              CommonErrorCode::ParseFailed,
                              "invalid duration '" + trimmed + "' (examples: 30s, 10m, 1h30m, 2d)");
        }
        std::int64_t number = 0;
        if (const auto [ptr, ec] = std::from_chars(sv.data() + numStart, sv.data() + i, number);
            ec != std::errc{} || ptr != sv.data() + i || number < 0) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::ParseFailed, "duration overflow: " + trimmed);
        }
        const std::size_t unitStart = i;
        while (i < sv.size() && !(sv[i] >= '0' && sv[i] <= '9') && sv[i] != ' ' && sv[i] != '\t') {
            ++i;
        }
        const std::string_view unit = sv.substr(unitStart, i - unitStart);
        if (unit.empty()) {
            return Unexpected(
                    ErrorCategory::Command, CommonErrorCode::ParseFailed, "missing duration unit in '" + trimmed + "'");
        }
        const auto mult = MatchDurationUnitMs(unit);
        if (!mult.has_value()) {
            return Unexpected(ErrorCategory::Command,
                              CommonErrorCode::ParseFailed,
                              "unknown duration unit '" + std::string(unit) + "' in '" + trimmed + "'");
        }
        if (number > ((std::numeric_limits<std::int64_t>::max)() - totalMs) / *mult) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::ParseFailed, "duration overflow: " + trimmed);
        }
        totalMs += number * *mult;
        anyPart = true;
    }

    if (!anyPart) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::ParseFailed, "invalid duration: " + trimmed);
    }
    return Duration{std::chrono::milliseconds{totalMs}};
}

auto FormatDuration(const Duration d) -> std::string {
    std::int64_t rem = d.ms();
    if (rem == 0) {
        return "0s";
    }
    std::string out;
    if (rem < 0) {
        out.push_back('-');
        rem = -rem;
    }
    constexpr std::int64_t kDay  = 86400LL * 1000LL;
    constexpr std::int64_t kHour = 3600LL * 1000LL;
    constexpr std::int64_t kMin  = 60LL * 1000LL;
    constexpr std::int64_t kSec  = 1000LL;

    if (const auto days = rem / kDay; days > 0) {
        out += std::to_string(days) + "d";
        rem %= kDay;
    }
    if (const auto hours = rem / kHour; hours > 0) {
        out += std::to_string(hours) + "h";
        rem %= kHour;
    }
    if (const auto mins = rem / kMin; mins > 0) {
        out += std::to_string(mins) + "m";
        rem %= kMin;
    }
    if (const auto secs = rem / kSec; secs > 0) {
        out += std::to_string(secs) + "s";
        rem %= kSec;
    }
    if (rem > 0) {
        out += std::to_string(rem) + "ms";
    }
    return out;
}

auto ParseBoolString(const std::string_view text) -> Expected<bool> {
    const std::string trimmed = Core::CommandInternal::NormalizeTrimmed(text);
    if (Utils::IequalsAscii(trimmed, "true") || trimmed == "1" || Utils::IequalsAscii(trimmed, "yes") ||
        Utils::IequalsAscii(trimmed, "y") || Utils::IequalsAscii(trimmed, "on") ||
        Utils::IequalsAscii(trimmed, "enable") || Utils::IequalsAscii(trimmed, "enabled") || trimmed == "是" ||
        trimmed == "开" || trimmed == "开启") {
        return true;
    }
    if (Utils::IequalsAscii(trimmed, "false") || trimmed == "0" || Utils::IequalsAscii(trimmed, "no") ||
        Utils::IequalsAscii(trimmed, "n") || Utils::IequalsAscii(trimmed, "off") ||
        Utils::IequalsAscii(trimmed, "disable") || Utils::IequalsAscii(trimmed, "disabled") || trimmed == "否" ||
        trimmed == "关" || trimmed == "关闭") {
        return false;
    }
    return Unexpected(ErrorCategory::Command,
                      CommonErrorCode::ParseFailed,
                      "invalid boolean '" + trimmed + "' (expected true/false, yes/no, on/off, 1/0)");
}

auto ParseInt32Param(ParseContext& ctx) -> Expected<std::int32_t> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required integer argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected integer for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    std::int32_t value = 0;
    if (const auto [ptr, ec] = std::from_chars(tok->text.data(), tok->text.data() + tok->text.size(), value);
        ec != std::errc{} || ptr != tok->text.data() + tok->text.size()) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "invalid integer '" + tok->text + "' for " + ParamLabel(ctx.schema));
    }
    if (ctx.schema.minValue.has_value() && static_cast<double>(value) < *ctx.schema.minValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be >= " + std::format("{:g}", *ctx.schema.minValue));
    }
    if (ctx.schema.maxValue.has_value() && static_cast<double>(value) > *ctx.schema.maxValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be <= " + std::format("{:g}", *ctx.schema.maxValue));
    }
    (void) ctx.consume();
    return value;
}

auto ParseInt64Param(ParseContext& ctx) -> Expected<std::int64_t> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required int64 argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected int64 for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    std::int64_t value = 0;
    if (const auto [ptr, ec] = std::from_chars(tok->text.data(), tok->text.data() + tok->text.size(), value);
        ec != std::errc{} || ptr != tok->text.data() + tok->text.size()) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "invalid int64 '" + tok->text + "' for " + ParamLabel(ctx.schema));
    }
    if (ctx.schema.minValue.has_value() && static_cast<double>(value) < *ctx.schema.minValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be >= " + std::format("{:g}", *ctx.schema.minValue));
    }
    if (ctx.schema.maxValue.has_value() && static_cast<double>(value) > *ctx.schema.maxValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be <= " + std::format("{:g}", *ctx.schema.maxValue));
    }
    (void) ctx.consume();
    return value;
}

auto ParseDoubleParam(ParseContext& ctx) -> Expected<double> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required number argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected number for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    double value = 0.0;
    if (const auto [ptr, ec] = std::from_chars(tok->text.data(), tok->text.data() + tok->text.size(), value);
        ec != std::errc{} || ptr != tok->text.data() + tok->text.size() || !std::isfinite(value)) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "invalid number '" + tok->text + "' for " + ParamLabel(ctx.schema));
    }
    if (ctx.schema.minValue.has_value() && value < *ctx.schema.minValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be >= " + std::format("{:g}", *ctx.schema.minValue));
    }
    if (ctx.schema.maxValue.has_value() && value > *ctx.schema.maxValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be <= " + std::format("{:g}", *ctx.schema.maxValue));
    }
    (void) ctx.consume();
    return value;
}

auto ParseBoolParam(ParseContext& ctx) -> Expected<bool> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required boolean argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected boolean for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    auto parsed = ParseBoolString(tok->text);
    if (!parsed) {
        return Unexpected(std::move(parsed).error());
    }
    (void) ctx.consume();
    return *parsed;
}

auto ParseStringParam(ParseContext& ctx) -> Expected<std::string> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required string argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected text for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    const std::string& val = tok->text;
    if (ctx.schema.minLength.has_value() && val.size() < *ctx.schema.minLength) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " length must be >= " + std::to_string(*ctx.schema.minLength));
    }
    if (ctx.schema.maxLength.has_value() && val.size() > *ctx.schema.maxLength) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " length must be <= " + std::to_string(*ctx.schema.maxLength));
    }
    if (!ctx.schema.pattern.empty()) {
        try {
            if (const std::regex re(ctx.schema.pattern); !std::regex_search(val, re)) {
                return Unexpected(ErrorCategory::Command,
                                  CommonErrorCode::ParseFailed,
                                  ParamLabel(ctx.schema) + " does not match pattern /" + ctx.schema.pattern + "/");
            }
        } catch (const std::regex_error& e) {
            return Unexpected(ErrorCategory::Command,
                              CommonErrorCode::InvalidArgument,
                              "invalid regex pattern on " + ParamLabel(ctx.schema) + ": " + e.what());
        }
    }
    (void) ctx.consume();
    return val;
}

auto ParseGreedyTextParam(ParseContext& ctx) -> Expected<GreedyText> {
    if (ctx.eof()) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required text argument " + ParamLabel(ctx.schema));
    }

    std::string combined;
    bool        first = true;
    while (!ctx.eof()) {
        const auto* tok = ctx.consume();
        if (!first) {
            combined.push_back(' ');
        }
        first = false;
        combined += tok->text;
    }

    if (ctx.schema.minLength.has_value() && combined.size() < *ctx.schema.minLength) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " length must be >= " + std::to_string(*ctx.schema.minLength));
    }
    if (ctx.schema.maxLength.has_value() && combined.size() > *ctx.schema.maxLength) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " length must be <= " + std::to_string(*ctx.schema.maxLength));
    }
    if (!ctx.schema.pattern.empty()) {
        try {
            if (const std::regex re(ctx.schema.pattern); !std::regex_search(combined, re)) {
                return Unexpected(ErrorCategory::Command,
                                  CommonErrorCode::ParseFailed,
                                  ParamLabel(ctx.schema) + " does not match pattern /" + ctx.schema.pattern + "/");
            }
        } catch (const std::regex_error& e) {
            return Unexpected(ErrorCategory::Command,
                              CommonErrorCode::InvalidArgument,
                              "invalid regex pattern on " + ParamLabel(ctx.schema) + ": " + e.what());
        }
    }
    return GreedyText{std::move(combined)};
}

auto ParseRawSegmentsParam(ParseContext& ctx) -> Expected<RawSegments> {
    if (ctx.eof()) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required segments argument " + ParamLabel(ctx.schema));
    }
    RawSegments out;
    while (!ctx.eof()) {
        const auto* tok = ctx.consume();
        if (tok->kind == CommandTokenKind::Segment && tok->segment.has_value()) {
            out.segments.push_back(*tok->segment);
            continue;
        }
        if (!out.segments.empty() && out.segments.back().is<Nt::TextSeg>()) {
            auto& prev = out.segments.back().as<Nt::TextSeg>().text;
            if (!prev.empty()) {
                prev.push_back(' ');
            }
            prev += tok->text;
        } else {
            out.segments.push_back(Nt::ToSegment(Nt::TextSeg{.text = tok->text}));
        }
    }
    return out;
}

auto ParseUserTargetParam(ParseContext& ctx) -> Expected<UserTarget> {
    if (const auto* tok = ctx.peek(); tok != nullptr) {
        if (tok->kind == CommandTokenKind::Segment && tok->segment.has_value()) {
            if (const auto* at = tok->segment->asIf<Nt::AtSeg>(); at != nullptr) {
                (void) ctx.consume();
                return UserTarget{
                        .uin         = at->uin,
                        .uid         = at->uid,
                        .name        = at->name,
                        .fromMention = true,
                        .fromQuote   = false,
                };
            }
        } else if (tok->kind == CommandTokenKind::Text) {
            if (const auto uin = TryParsePositiveUin(tok->text); uin.has_value()) {
                (void) ctx.consume();
                return UserTarget{
                        .uin         = *uin,
                        .uid         = {},
                        .name        = {},
                        .fromMention = false,
                        .fromQuote   = false,
                };
            }
        }
    }

    if (ctx.schema.fallbackQuote && ctx.origin.quote.has_value()) {
        if (const auto& q = *ctx.origin.quote; q.senderUin > 0 || !q.senderUid.empty()) {
            return UserTarget{
                    .uin         = q.senderUin,
                    .uid         = q.senderUid,
                    .name        = q.senderName,
                    .fromMention = false,
                    .fromQuote   = true,
            };
        }
    }

    if (ctx.eof()) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required user argument " + ParamLabel(ctx.schema) + " (@mention or QQ number)");
    }
    return Unexpected(ErrorCategory::Command,
                      CommonErrorCode::ParseFailed,
                      "invalid user target '" + ctx.peek()->text + "' for " + ParamLabel(ctx.schema) +
                              " (expected @mention or QQ number)");
}

auto ParseImageArgParam(ParseContext& ctx) -> Expected<ImageArg> {
    if (const auto* tok = ctx.peek(); tok != nullptr) {
        if (tok->kind == CommandTokenKind::Segment && tok->segment.has_value()) {
            if (const auto* img = tok->segment->asIf<Nt::ImageSeg>(); img != nullptr) {
                (void) ctx.consume();
                return ImageArg{.segment = *img, .fromQuote = false};
            }
        }
    }

    if (ctx.schema.fallbackQuote) {
        for (const auto& seg: ctx.origin.quotedSegments) {
            if (const auto* img = seg.asIf<Nt::ImageSeg>(); img != nullptr) {
                return ImageArg{.segment = *img, .fromQuote = true};
            }
        }
    }

    if (ctx.eof()) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required image argument " + ParamLabel(ctx.schema));
    }
    return Unexpected(ErrorCategory::Command,
                      CommonErrorCode::ParseFailed,
                      "expected image for " + ParamLabel(ctx.schema) + ", got " + ctx.peek()->text);
}

auto ParseDurationParam(ParseContext& ctx) -> Expected<Duration> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required duration argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected duration for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    auto parsed = ParseDurationString(tok->text);
    if (!parsed) {
        return Unexpected(std::move(parsed).error());
    }
    if (ctx.schema.minValue.has_value() && static_cast<double>(parsed->ms()) < *ctx.schema.minValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be >= " +
                                  FormatDuration(Duration{
                                          std::chrono::milliseconds{static_cast<std::int64_t>(*ctx.schema.minValue)}}));
    }
    if (ctx.schema.maxValue.has_value() && static_cast<double>(parsed->ms()) > *ctx.schema.maxValue) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          ParamLabel(ctx.schema) + " must be <= " +
                                  FormatDuration(Duration{
                                          std::chrono::milliseconds{static_cast<std::int64_t>(*ctx.schema.maxValue)}}));
    }
    (void) ctx.consume();
    return *parsed;
}

auto ParseEnumStringParam(ParseContext& ctx, const std::span<const std::string> values) -> Expected<std::string> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required enum argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected enum value for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    for (const auto& candidate: values) {
        if (Utils::IequalsAscii(candidate, tok->text)) {
            (void) ctx.consume();
            return candidate;
        }
    }
    return Unexpected(ErrorCategory::Command,
                      CommonErrorCode::ParseFailed,
                      "invalid value '" + tok->text + "' for " + ParamLabel(ctx.schema) +
                              FormatCandidatesHint(tok->text, values));
}

auto ParseSoftEnumParam(ParseContext& ctx, const std::string_view enumName) -> Expected<SoftEnumValue> {
    const auto* tok = ctx.peek();
    if (tok == nullptr) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "missing required argument " + ParamLabel(ctx.schema));
    }
    if (tok->kind != CommandTokenKind::Text) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::ParseFailed,
                          "expected text for " + ParamLabel(ctx.schema) + ", got " + tok->text);
    }
    const std::string targetEnum = !enumName.empty() ? std::string(enumName) : ctx.schema.softEnumName;
    const auto        candidates = ctx.lookupSoftEnum ? ctx.lookupSoftEnum(targetEnum) : std::vector<std::string>{};
    for (const auto& candidate: candidates) {
        if (Utils::IequalsAscii(candidate, tok->text)) {
            (void) ctx.consume();
            return SoftEnumValue{.enumName = targetEnum, .value = candidate};
        }
    }
    return Unexpected(ErrorCategory::Command,
                      CommonErrorCode::ParseFailed,
                      "invalid value '" + tok->text + "' for " + ParamLabel(ctx.schema) +
                              FormatCandidatesHint(tok->text, candidates));
}

auto ParseDynamicParam(ParseContext& ctx) -> Expected<Reflect::BridgeValue> {
    switch (ctx.schema.kind) {
    case CommandParamKind::Int32: {
        auto v = ParseInt32Param(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{static_cast<std::int64_t>(*v)};
    }
    case CommandParamKind::Int64: {
        auto v = ParseInt64Param(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{*v};
    }
    case CommandParamKind::Number: {
        auto v = ParseDoubleParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{*v};
    }
    case CommandParamKind::Bool: {
        auto v = ParseBoolParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{*v};
    }
    case CommandParamKind::String:
    case CommandParamKind::Custom: {
        auto v = ParseStringParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{std::move(*v)};
    }
    case CommandParamKind::GreedyText: {
        auto v = ParseGreedyTextParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{std::move(v->value)};
    }
    case CommandParamKind::RawSegments: {
        auto v = ParseRawSegmentsParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::ToBridge(v->segments);
    }
    case CommandParamKind::Enum: {
        auto v = ParseEnumStringParam(ctx, ctx.schema.enumValues);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{std::move(*v)};
    }
    case CommandParamKind::SoftEnum: {
        auto v = ParseSoftEnumParam(ctx, ctx.schema.softEnumName);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::BridgeValue{std::move(v->value)};
    }
    case CommandParamKind::UserTarget: {
        auto v = ParseUserTargetParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        Reflect::BridgeValue::Object obj;
        obj.emplace_back("uin", Reflect::BridgeValue{v->uin});
        obj.emplace_back("uid", Reflect::BridgeValue{v->uid});
        obj.emplace_back("name", Reflect::BridgeValue{v->name});
        obj.emplace_back("display", Reflect::BridgeValue{v->display()});
        obj.emplace_back("fromMention", Reflect::BridgeValue{v->fromMention});
        obj.emplace_back("fromQuote", Reflect::BridgeValue{v->fromQuote});
        return Reflect::BridgeValue{std::move(obj)};
    }
    case CommandParamKind::ImageArg: {
        auto v = ParseImageArgParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        Reflect::BridgeValue::Object obj;
        obj.emplace_back("file", Reflect::BridgeValue{v->segment.file});
        obj.emplace_back("url", Reflect::BridgeValue{v->segment.url});
        obj.emplace_back("path", Reflect::BridgeValue{v->segment.path});
        obj.emplace_back("md5", Reflect::BridgeValue{v->segment.md5});
        obj.emplace_back("fileUuid", Reflect::BridgeValue{v->segment.fileUuid});
        obj.emplace_back("width", Reflect::BridgeValue{static_cast<std::int64_t>(v->segment.width)});
        obj.emplace_back("height", Reflect::BridgeValue{static_cast<std::int64_t>(v->segment.height)});
        obj.emplace_back("size", Reflect::BridgeValue{v->segment.size});
        obj.emplace_back("subType", Reflect::BridgeValue{static_cast<std::int64_t>(v->segment.subType)});
        obj.emplace_back("summary", Reflect::BridgeValue{v->segment.summary});
        obj.emplace_back("fromQuote", Reflect::BridgeValue{v->fromQuote});
        if (auto segBv = Reflect::ToBridge(Nt::ToSegment(v->segment)); segBv) {
            obj.emplace_back("segment", std::move(*segBv));
        }
        return Reflect::BridgeValue{std::move(obj)};
    }
    case CommandParamKind::Duration: {
        auto v = ParseDurationParam(ctx);
        if (!v) {
            return Unexpected(std::move(v).error());
        }
        return Reflect::ToBridge(*v);
    }
    }
    return Unexpected(ErrorCategory::Command, CommonErrorCode::Unsupported, "unsupported parameter kind");
}

} // namespace CloverNT::Command
