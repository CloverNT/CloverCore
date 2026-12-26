#pragma once

#include <CloverNT/API/Command/CommandHandle.hpp>
#include <CloverNT/API/Command/Parser.hpp>
#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Subsystems {

struct CommandRuntime::CommandNode {
    Command::CommandHandleId                       id{Command::kInvalidCommandHandleId};
    Command::CommandHandleId                       parentId{Command::kInvalidCommandHandleId};
    std::string                                    name;
    std::string                                    pluginName;
    std::string                                    ownerKey;
    std::string                                    qualifiedName;
    std::string                                    description;
    std::vector<std::string>                       aliases;
    Command::CommandScope                          scopes{Command::CommandScope::All};
    Command::CommandRole                           minRole{Command::CommandRole::Any};
    std::string                                    permission;
    Command::CommandPrefixMode                     prefixMode{Command::CommandPrefixMode::Default};
    std::vector<std::string>                       customPrefixes;
    std::int32_t                                   priority{0};
    bool                                           hidden{false};
    bool                                           requireMention{false};
    std::optional<bool>                            replyOnError;
    std::vector<Command::CommandGuardFn>           guards;
    std::vector<Command::Detail::CompiledOverload> overloads;
    std::vector<std::shared_ptr<CommandNode>>      subcommands;
    std::shared_ptr<Plugin::PluginActivity>        activity;
};

} // namespace CloverNT::Core::Subsystems

namespace CloverNT::Core::CommandInternal {

[[nodiscard]] inline auto NormalizeName(const std::string_view text, const bool caseSensitive) -> std::string {
    return caseSensitive ? std::string(text) : Utils::AsciiLower(text);
}

[[nodiscard]] inline bool
NamesEqual(const std::string_view a, const std::string_view b, const bool caseSensitive) noexcept {
    return caseSensitive ? a == b : Utils::IequalsAscii(a, b);
}

[[nodiscard]] inline bool OwnerMatches(const std::string_view entryOwner, const std::string_view targetOwner) noexcept {
    if (targetOwner.empty()) {
        return false;
    }
    if (entryOwner == targetOwner) {
        return true;
    }
    if (targetOwner.find(Plugin::Detail::kSubUnitSeparator) == std::string_view::npos) {
        return Plugin::Detail::LogicalNameOf(entryOwner) == targetOwner;
    }
    return false;
}

[[nodiscard]] inline auto MatchWhitespaceLen(const std::string_view text, const std::size_t pos) noexcept
        -> std::size_t {
    if (pos >= text.size()) {
        return 0u;
    }
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 == ' ' || b0 == '\t' || b0 == '\r' || b0 == '\n' || b0 == '\f' || b0 == '\v') {
        return 1u;
    }
    // UTF-8 NBSP U+00A0: C2 A0
    if (b0 == 0xC2u && pos + 1u < text.size() && static_cast<unsigned char>(text[pos + 1u]) == 0xA0u) {
        return 2u;
    }
    // UTF-8 Ideographic Space U+3000: E3 80 80
    if (b0 == 0xE3u && pos + 2u < text.size() && static_cast<unsigned char>(text[pos + 1u]) == 0x80u &&
        static_cast<unsigned char>(text[pos + 2u]) == 0x80u) {
        return 3u;
    }
    // UTF-8 Zero-Width Space U+200B: E2 80 8B
    if (b0 == 0xE2u && pos + 2u < text.size() && static_cast<unsigned char>(text[pos + 1u]) == 0x80u &&
        static_cast<unsigned char>(text[pos + 2u]) == 0x8Bu) {
        return 3u;
    }
    return 0u;
}

[[nodiscard]] inline auto MatchTrailingWhitespaceLen(const std::string_view text) noexcept -> std::size_t {
    if (text.empty()) {
        return 0u;
    }
    const std::size_t n = text.size();
    if (MatchWhitespaceLen(text, n - 1u) == 1u) {
        return 1u;
    }
    if (n >= 2u && MatchWhitespaceLen(text, n - 2u) == 2u) {
        return 2u;
    }
    if (n >= 3u && MatchWhitespaceLen(text, n - 3u) == 3u) {
        return 3u;
    }
    return 0u;
}

[[nodiscard]] inline auto TrimLeadingWhitespace(std::string_view sv) noexcept -> std::string_view {
    while (const std::size_t n = MatchWhitespaceLen(sv, 0u)) {
        sv.remove_prefix(n);
    }
    return sv;
}

[[nodiscard]] inline auto TrimWhitespace(std::string_view sv) noexcept -> std::string_view {
    sv = TrimLeadingWhitespace(sv);
    while (const std::size_t n = MatchTrailingWhitespaceLen(sv)) {
        sv.remove_suffix(n);
    }
    return sv;
}

[[nodiscard]] inline bool HasTrailingWhitespace(const std::string_view sv) noexcept {
    return MatchTrailingWhitespaceLen(sv) > 0u;
}

[[nodiscard]] inline auto ExtractFirstWord(std::string_view sv) noexcept -> std::string_view {
    sv              = TrimLeadingWhitespace(sv);
    std::size_t end = 0u;
    while (end < sv.size() && MatchWhitespaceLen(sv, end) == 0u) {
        ++end;
    }
    return sv.substr(0u, end);
}

[[nodiscard]] auto FormatOverloadUsage(const std::vector<Command::CommandParamSchema>& params,
                                       const std::vector<Command::CommandFlagSchema>&  flags) -> std::string;

[[nodiscard]] auto FormatSegmentsPlainText(std::span<const Nt::MessageSegment> segments) -> std::string;

[[nodiscard]] auto FormatForwardNodesPlainText(std::span<const Nt::ForwardNode> nodes) -> std::string;

[[nodiscard]] auto NormalizeForSelfLoop(std::string_view text) -> std::string;

[[nodiscard]] auto NormalizeTrimmed(std::string_view text) -> std::string;

void RegisterBuiltinHelp(Subsystems::CommandRuntime& runtime, Command::CommandHandleId& outHandleId);

} // namespace CloverNT::Core::CommandInternal
