#pragma once

#include <CloverNT/API/Command/CommandHandle.hpp>
#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Command {

class CloverNT_API CommandRegistry final {
public:
    CommandRegistry() = delete;

    [[nodiscard]] static auto registerCommand(std::string_view name,
                                              std::string_view description = {},
                                              std::string_view ownerKey    = {}) -> Expected<CommandHandle>;

    [[nodiscard]] static auto
    command(std::string_view name, std::string_view description = {}, std::string_view ownerKey = {}) -> CommandHandle;

    static bool unregisterCommand(std::string_view nameOrQualified, std::string_view ownerKey = {});
    static bool unregisterCommandById(CommandHandleId id);

    [[nodiscard]] static auto registerSoftEnum(std::string_view         name,
                                               std::vector<std::string> initialValues = {},
                                               std::string_view         ownerKey      = {}) -> Expected<SoftEnumHandle>;

    [[nodiscard]] static auto softEnum(std::string_view         name,
                                       std::vector<std::string> initialValues = {},
                                       std::string_view         ownerKey      = {}) -> SoftEnumHandle;

    static auto setSoftEnumValues(std::string_view name, std::vector<std::string> values) -> Expected<void>;
    static auto addSoftEnumValues(std::string_view name, std::vector<std::string> values) -> Expected<void>;
    static auto removeSoftEnumValues(std::string_view name, std::span<const std::string> values) -> Expected<void>;
    [[nodiscard]] static auto getSoftEnumValues(std::string_view name) -> std::vector<std::string>;
    [[nodiscard]] static auto listSoftEnums() -> Utils::StringMap<std::vector<std::string>>;

    [[nodiscard]] static auto use(std::int32_t priority, CommandMiddlewareFn middleware, std::string_view ownerKey = {})
            -> Expected<CommandHandleId>;

    [[nodiscard]] static auto use(CommandMiddlewareFn middleware, const std::string_view ownerKey = {})
            -> Expected<CommandHandleId> {
        return use(0, std::move(middleware), ownerKey);
    }

    static bool removeMiddleware(CommandHandleId id);

    [[nodiscard]] static auto setPermissionResolver(std::int32_t                priority,
                                                    CommandPermissionResolverFn resolver,
                                                    std::string_view ownerKey = {}) -> Expected<CommandHandleId>;

    [[nodiscard]] static auto setPermissionResolver(CommandPermissionResolverFn resolver,
                                                    const std::string_view ownerKey = {}) -> Expected<CommandHandleId> {
        return setPermissionResolver(0, std::move(resolver), ownerKey);
    }

    static bool removePermissionResolver(CommandHandleId id);

    [[nodiscard]] static auto execute(std::string_view line, CommandOrigin origin = CommandOrigin::Programmatic())
            -> Async::Future<CommandExecutionResult>;

    [[nodiscard]] static auto executeSegments(std::span<const Nt::MessageSegment> segments,
                                              CommandOrigin origin = CommandOrigin::Programmatic())
            -> Async::Future<CommandExecutionResult>;

    [[nodiscard]] static auto complete(std::string_view           line,
                                       std::optional<std::size_t> cursor = std::nullopt,
                                       const CommandOrigin&       origin = CommandOrigin::Console())
            -> std::vector<CommandCompletion>;

    [[nodiscard]] static auto analyzeLine(std::string_view           line,
                                          std::optional<std::size_t> cursor = std::nullopt,
                                          const CommandOrigin&       origin = CommandOrigin::Console())
            -> CommandLineAnalysis;

    [[nodiscard]] static auto list(const std::optional<CommandOrigin>& filterForOrigin = std::nullopt)
            -> std::vector<CommandMeta>;

    [[nodiscard]] static auto find(std::string_view                    nameOrQualified,
                                   const std::optional<CommandOrigin>& filterForOrigin = std::nullopt)
            -> std::optional<CommandMeta>;

    [[nodiscard]] static auto config() -> CommandConfig;
    static auto               setConfig(CommandConfig config, bool persist = true) -> Expected<void>;
    static auto               reloadConfig() -> Expected<CommandConfig>;
    [[nodiscard]] static auto effectiveChatMode() -> CommandChatMode;
    [[nodiscard]] static bool isChatEnabled();

    static auto clearPlugin(std::string_view ownerKey) -> Expected<void>;
    static auto waitPluginIdle(std::string_view ownerKey) -> Expected<void>;
};

[[nodiscard]] inline auto execute(const std::string_view line, CommandOrigin origin = CommandOrigin::Programmatic())
        -> Async::Future<CommandExecutionResult> {
    return CommandRegistry::execute(line, std::move(origin));
}

[[nodiscard]] inline auto executeSegments(const std::span<const Nt::MessageSegment> segments,
                                          CommandOrigin origin = CommandOrigin::Programmatic())
        -> Async::Future<CommandExecutionResult> {
    return CommandRegistry::executeSegments(segments, std::move(origin));
}

} // namespace CloverNT::Command
