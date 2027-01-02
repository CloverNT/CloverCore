#pragma once

#include <CloverNT/API/Command/CommandHandle.hpp>
#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/Nt/MessageEvents.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/Core/Subsystems/ISubsystem.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::Subsystems {

// ReSharper disable CppRedundantQualifier
class CommandRuntime final : public ISubsystem {
public:
    using ChatSenderFn           = std::function<Async::Future<::CloverNT::Nt::SendMessageResult>(
            ::CloverNT::Nt::Peer, ::CloverNT::Nt::SendableMessage)>;
    using ForwardSenderFn        = std::function<Async::Future<::CloverNT::Nt::SendMessageResult>(
            ::CloverNT::Nt::Peer, std::vector<::CloverNT::Nt::ForwardNode>, std::string, std::string, std::string)>;
    using ReactionSenderFn       = std::function<Async::Future<>(::CloverNT::Nt::Peer, std::string, std::string, bool)>;
    using QuotedMessageFetcherFn = std::function<Async::Future<std::optional<::CloverNT::Nt::MessageRecord>>(
            ::CloverNT::Nt::Peer, std::string)>;
    using QuotedMessageBySeqFetcherFn = std::function<Async::Future<std::optional<::CloverNT::Nt::MessageRecord>>(
            ::CloverNT::Nt::Peer, std::int64_t)>;
    using GroupMemberRoleResolverFn =
            std::function<Async::Future<std::optional<std::string>>(std::int64_t, std::int64_t, std::string)>;

    struct CommandNode;

    CommandRuntime()                                 = default;
    ~CommandRuntime() override                       = default;
    CommandRuntime(const CommandRuntime&)            = delete;
    CommandRuntime& operator=(const CommandRuntime&) = delete;

    [[nodiscard]] auto onLoad() -> Expected<void> override;
    [[nodiscard]] auto onUnload() -> Expected<void> override;
    [[nodiscard]] auto onEnable() -> Expected<void> override;
    [[nodiscard]] auto onDisable() -> Expected<void> override;

    void setChatSender(ChatSenderFn sender);
    void setForwardSender(ForwardSenderFn sender);
    void setReactionSender(ReactionSenderFn sender);
    void setQuotedMessageFetcher(QuotedMessageFetcherFn fetcher);
    void setQuotedMessageBySeqFetcher(QuotedMessageBySeqFetcherFn fetcher);
    void setGroupMemberRoleResolver(GroupMemberRoleResolverFn resolver);
    void setConfigPathOverride(std::filesystem::path path);

    [[nodiscard]] auto registerCommand(std::string_view name, std::string_view description, std::string_view ownerKey)
            -> Expected<Command::CommandHandleId>;
    bool unregisterCommand(std::string_view nameOrQualified, std::string_view ownerKey = {});
    bool unregisterCommandById(Command::CommandHandleId id);

    [[nodiscard]] auto addAlias(Command::CommandHandleId nodeId, std::string_view alias) -> Expected<void>;
    [[nodiscard]] auto setDescription(Command::CommandHandleId nodeId, std::string_view description) -> Expected<void>;
    [[nodiscard]] auto setScopes(Command::CommandHandleId nodeId, Command::CommandScope scopes) -> Expected<void>;
    [[nodiscard]] auto setRole(Command::CommandHandleId nodeId, Command::CommandRole role) -> Expected<void>;
    [[nodiscard]] auto setPermission(Command::CommandHandleId nodeId, std::string_view permission) -> Expected<void>;
    [[nodiscard]] auto setPrefixMode(Command::CommandHandleId nodeId, Command::CommandPrefixMode mode)
            -> Expected<void>;
    [[nodiscard]] auto setCustomPrefixes(Command::CommandHandleId nodeId, std::vector<std::string> prefixes)
            -> Expected<void>;
    [[nodiscard]] auto setPriority(Command::CommandHandleId nodeId, std::int32_t priority) -> Expected<void>;
    [[nodiscard]] auto setHidden(Command::CommandHandleId nodeId, bool hidden) -> Expected<void>;
    [[nodiscard]] auto setRequireMention(Command::CommandHandleId nodeId, bool requireMention) -> Expected<void>;
    [[nodiscard]] auto setReplyOnError(Command::CommandHandleId nodeId, std::optional<bool> replyOnError)
            -> Expected<void>;
    [[nodiscard]] auto setGuard(Command::CommandHandleId nodeId, Command::CommandGuardFn guard) -> Expected<void>;
    [[nodiscard]] auto createSubcommand(Command::CommandHandleId parentId,
                                        std::string_view         name,
                                        std::string_view         description) -> Expected<Command::CommandHandleId>;
    [[nodiscard]] auto addCompiledOverload(Command::CommandHandleId nodeId, Command::Detail::CompiledOverload overload)
            -> Expected<void>;
    [[nodiscard]] auto addDynamicOverload(Command::CommandHandleId nodeId, Command::Detail::DynamicOverloadSpec spec)
            -> Expected<void>;
    [[nodiscard]] auto getNodeQualifiedName(Command::CommandHandleId nodeId) const -> std::string;
    [[nodiscard]] auto getNodeName(Command::CommandHandleId nodeId) const -> std::string;
    [[nodiscard]] auto getNodeMeta(Command::CommandHandleId nodeId) const -> std::optional<Command::CommandMeta>;

    [[nodiscard]] auto registerSoftEnum(std::string_view         name,
                                        std::vector<std::string> initialValues,
                                        std::string_view         ownerKey) -> Expected<void>;
    [[nodiscard]] auto setSoftEnumValues(std::string_view name, std::vector<std::string> values) -> Expected<void>;
    [[nodiscard]] auto addSoftEnumValues(std::string_view name, std::vector<std::string> values) -> Expected<void>;
    [[nodiscard]] auto removeSoftEnumValues(std::string_view name, std::span<const std::string> values)
            -> Expected<void>;
    [[nodiscard]] auto getSoftEnumValues(std::string_view name) const -> std::vector<std::string>;
    [[nodiscard]] auto listSoftEnums() const -> ::CloverNT::Utils::StringMap<std::vector<std::string>>;

    [[nodiscard]] auto addMiddleware(std::int32_t                 priority,
                                     Command::CommandMiddlewareFn middleware,
                                     std::string_view             ownerKey) -> Expected<Command::CommandHandleId>;
    bool               removeMiddleware(Command::CommandHandleId id);

    [[nodiscard]] auto addPermissionResolver(std::int32_t                         priority,
                                             Command::CommandPermissionResolverFn resolver,
                                             std::string_view ownerKey) -> Expected<Command::CommandHandleId>;
    bool               removePermissionResolver(Command::CommandHandleId id);

    [[nodiscard]] auto execute(std::string_view line, Command::CommandOrigin origin)
            -> Async::Future<Command::CommandExecutionResult>;
    [[nodiscard]] auto executeSegments(std::span<const ::CloverNT::Nt::MessageSegment> segments,
                                       Command::CommandOrigin origin) -> Async::Future<Command::CommandExecutionResult>;
    [[nodiscard]] auto handleChatMessage(const Event::MessageEvent& msg, bool isSelf)
            -> Async::Future<Command::CommandExecutionResult>;

    [[nodiscard]] auto complete(std::string_view              line,
                                std::optional<std::size_t>    cursor,
                                const Command::CommandOrigin& origin) const -> std::vector<Command::CommandCompletion>;

    [[nodiscard]] auto analyzeLine(std::string_view              line,
                                   std::optional<std::size_t>    cursor,
                                   const Command::CommandOrigin& origin) const -> Command::CommandLineAnalysis;

    [[nodiscard]] auto list(const std::optional<Command::CommandOrigin>& filterForOrigin) const
            -> std::vector<Command::CommandMeta>;
    [[nodiscard]] auto find(std::string_view                             nameOrQualified,
                            const std::optional<Command::CommandOrigin>& filterForOrigin) const
            -> std::optional<Command::CommandMeta>;

    [[nodiscard]] auto config() const -> Command::CommandConfig;
    [[nodiscard]] auto setConfig(Command::CommandConfig cfg, bool persist = true) -> Expected<void>;
    [[nodiscard]] auto reloadConfig() -> Expected<Command::CommandConfig>;
    [[nodiscard]] auto effectiveChatMode() const -> Command::CommandChatMode;
    [[nodiscard]] bool isChatEnabled() const;

    [[nodiscard]] auto clearPlugin(std::string_view ownerKey) -> Expected<void>;
    [[nodiscard]] auto waitPluginIdle(std::string_view ownerKey) -> Expected<void>;

    void recordSelfSentMessage(std::string_view peerUid, std::string_view normalizedText, std::string_view msgId = {});
    [[nodiscard]] bool
    consumeSelfSentMessage(std::string_view peerUid, std::string_view normalizedText, std::string_view msgId);

    // Internal helper exposed to BuiltinHelp.cpp
    [[nodiscard]] auto findCommandNodeForHelp(std::string_view              nameOrQualified,
                                              const Command::CommandOrigin& origin) const
            -> std::optional<Command::CommandMeta>;

private:
    struct SoftEnumEntry {
        std::string              name;
        std::string              ownerKey;
        std::vector<std::string> values;
    };

    struct MiddlewareEntry {
        Command::CommandHandleId                            id{Command::kInvalidCommandHandleId};
        std::int32_t                                        priority{0};
        std::string                                         ownerKey;
        std::shared_ptr<::CloverNT::Plugin::PluginActivity> activity;
        Command::CommandMiddlewareFn                        fn;
    };

    struct PermissionResolverEntry {
        Command::CommandHandleId                            id{Command::kInvalidCommandHandleId};
        std::int32_t                                        priority{0};
        std::string                                         ownerKey;
        std::shared_ptr<::CloverNT::Plugin::PluginActivity> activity;
        Command::CommandPermissionResolverFn                fn;
    };

    struct SentFingerprint {
        std::string                           msgId;
        std::string                           peerUid;
        std::string                           normalizedText;
        std::chrono::steady_clock::time_point timestamp;
    };

    struct ResolvedTrigger {
        bool                               matched{false};
        std::string                        prefix;
        bool                               matchedGlobalPrefix{false};
        bool                               triggeredByMention{false};
        std::vector<Command::CommandToken> tokens;
        std::string                        commandToken;
        std::size_t                        argStartIndex{1};
    };

    [[nodiscard]] auto configFilePath() const -> std::filesystem::path;
    [[nodiscard]] auto loadConfigFromDisk() const -> Expected<Command::CommandConfig>;
    [[nodiscard]] auto saveConfigToDisk(const Command::CommandConfig& cfg) const -> Expected<void>;

    void registerBuiltinHelpCommand();
    void unregisterBuiltinHelpCommand();
    void syncChatSubscriptions(bool active);

    [[nodiscard]] auto buildNodeMetaLocked(const CommandNode& node) const -> Command::CommandMeta;
    [[nodiscard]] bool checkOriginAccess(const CommandNode&            node,
                                         const Command::CommandOrigin& origin,
                                         const Command::CommandConfig& cfg,
                                         bool                          runPermissionResolvers,
                                         bool                          runGuards,
                                         Command::CommandStatus*       outFailureStatus = nullptr,
                                         std::string*                  outReason        = nullptr) const;
    [[nodiscard]] auto resolveChatTrigger(std::span<const ::CloverNT::Nt::MessageSegment> segments,
                                          const Command::CommandOrigin&                   origin,
                                          const Command::CommandConfig&                   cfg,
                                          bool requirePrefix) const -> Expected<ResolvedTrigger>;

    [[nodiscard]] auto dispatchResolved(std::vector<Command::CommandToken> tokens,
                                        Command::CommandOrigin             origin,
                                        bool                               fromChat,
                                        bool                               hadPrefix,
                                        bool matchedGlobalPrefix) -> Async::Future<Command::CommandExecutionResult>;

    [[nodiscard]] auto sendChatReply(Command::CommandOrigin          origin,
                                     ::CloverNT::Nt::SendableMessage content,
                                     std::optional<bool>             quoteOverride)
            -> Async::Future<::CloverNT::Nt::SendMessageResult>;

    [[nodiscard]] auto sendForwardReply(Command::CommandOrigin                   origin,
                                        std::vector<::CloverNT::Nt::ForwardNode> nodes,
                                        std::string                              prompt,
                                        std::string                              summary,
                                        std::string source) -> Async::Future<::CloverNT::Nt::SendMessageResult>;

    [[nodiscard]] auto sendReaction(Command::CommandOrigin origin, std::string emojiId, bool preferQuote, bool set)
            -> Async::Future<>;

    [[nodiscard]] auto fetchQuotedForOrigin(Command::CommandOrigin origin)
            -> Async::Future<std::optional<::CloverNT::Nt::MessageRecord>>;

    [[nodiscard]] auto resolveGroupRoleForOrigin(std::int64_t groupId, std::int64_t senderUin, std::string senderUid)
            -> Async::Future<std::optional<std::string>>;

    void emitCommandExecutedEvent(const Command::CommandOrigin&          origin,
                                  const Command::CommandExecutionResult& result) const;

    mutable std::shared_mutex                                                  mMutex;
    std::atomic<Command::CommandHandleId>                                      mNextId{1};
    std::unordered_map<Command::CommandHandleId, std::shared_ptr<CommandNode>> mNodesById;
    std::vector<std::shared_ptr<CommandNode>>                                  mRootCommands;
    ::CloverNT::Utils::StringMap<SoftEnumEntry>                                mSoftEnums;
    std::vector<MiddlewareEntry>                                               mMiddlewares;
    std::vector<PermissionResolverEntry>                                       mPermissionResolvers;

    Command::CommandConfig               mConfig{};
    std::optional<std::filesystem::path> mConfigPathOverride;
    Command::CommandHandleId             mBuiltinHelpId{Command::kInvalidCommandHandleId};

    mutable std::mutex          mHookMutex;
    ChatSenderFn                mChatSender;
    ForwardSenderFn             mForwardSender;
    ReactionSenderFn            mReactionSender;
    QuotedMessageFetcherFn      mQuotedMessageFetcher;
    QuotedMessageBySeqFetcherFn mQuotedMessageBySeqFetcher;
    GroupMemberRoleResolverFn   mGroupMemberRoleResolver;

    mutable std::mutex          mSelfSentMutex;
    std::deque<SentFingerprint> mSelfSentHistory;

    mutable std::mutex    mSubMutex;
    Event::SubscriptionId mMessageSubId{Event::kInvalidSubscriptionId};
    Event::SubscriptionId mMessageSentSubId{Event::kInvalidSubscriptionId};
};

} // namespace CloverNT::Core::Subsystems
