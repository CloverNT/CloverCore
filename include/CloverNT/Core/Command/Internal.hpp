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

[[nodiscard]] auto FormatOverloadUsage(const std::vector<Command::CommandParamSchema>& params,
                                       const std::vector<Command::CommandFlagSchema>&  flags) -> std::string;

[[nodiscard]] auto FormatSegmentsPlainText(std::span<const Nt::MessageSegment> segments) -> std::string;

[[nodiscard]] auto NormalizeForSelfLoop(std::string_view text) -> std::string;

[[nodiscard]] auto NormalizeTrimmed(std::string_view text) -> std::string;

void RegisterBuiltinHelp(Subsystems::CommandRuntime& runtime, Command::CommandHandleId& outHandleId);

} // namespace CloverNT::Core::CommandInternal
