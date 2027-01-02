#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/Nt/MessageEvents.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/Core/Command/Internal.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>

#include <chrono>
#include <cstddef>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Core::Subsystems {

namespace {

    constexpr auto        kSelfSentTtl      = std::chrono::seconds(30);
    constexpr std::size_t kSelfSentMaxItems = 512u;

    [[nodiscard]] auto ResolveEffectiveChatMode(const Command::CommandChatMode configured) noexcept
            -> Command::CommandChatMode {
        if (configured == Command::CommandChatMode::Auto) {
            return Host::IsHeadless() ? Command::CommandChatMode::All : Command::CommandChatMode::Off;
        }
        return configured;
    }

} // namespace

auto CommandRuntime::onLoad() -> Expected<void> {
    if (auto loaded = loadConfigFromDisk(); loaded) {
        std::unique_lock lock(mMutex);
        mConfig = std::move(*loaded);
    } else {
        CoreLogger().warn("CommandRuntime: {}", loaded.error().message);
    }
    return {};
}

auto CommandRuntime::onUnload() -> Expected<void> {
    unregisterBuiltinHelpCommand();
    {
        std::unique_lock lock(mMutex);
        mNodesById.clear();
        mRootCommands.clear();
        mSoftEnums.clear();
        mMiddlewares.clear();
        mPermissionResolvers.clear();
    }
    {
        std::lock_guard lock(mSelfSentMutex);
        mSelfSentHistory.clear();
    }
    {
        std::lock_guard lock(mHookMutex);
        mChatSender                = {};
        mForwardSender             = {};
        mReactionSender            = {};
        mQuotedMessageFetcher      = {};
        mQuotedMessageBySeqFetcher = {};
        mGroupMemberRoleResolver   = {};
    }
    return {};
}

auto CommandRuntime::onEnable() -> Expected<void> {
    bool wantHelp;
    {
        std::shared_lock lock(mMutex);
        wantHelp = mConfig.enableBuiltinHelp;
    }
    if (wantHelp) {
        registerBuiltinHelpCommand();
    }
    syncChatSubscriptions(true);
    return {};
}

auto CommandRuntime::onDisable() -> Expected<void> {
    syncChatSubscriptions(false);
    unregisterBuiltinHelpCommand();
    return {};
}

auto CommandRuntime::effectiveChatMode() const -> Command::CommandChatMode {
    std::shared_lock lock(mMutex);
    return ResolveEffectiveChatMode(mConfig.chatMode);
}

bool CommandRuntime::isChatEnabled() const {
    return effectiveChatMode() != Command::CommandChatMode::Off;
}

void CommandRuntime::syncChatSubscriptions(const bool active) {
    bool wantMessage     = false;
    bool wantMessageSent = false;

    if (active) {
        Command::CommandConfig cfg;
        {
            std::shared_lock lock(mMutex);
            cfg = mConfig;
        }
        switch (ResolveEffectiveChatMode(cfg.chatMode)) {
        case Command::CommandChatMode::Off:
            wantMessage     = false;
            wantMessageSent = false;
            break;
        case Command::CommandChatMode::SelfOnly:
            wantMessage     = false;
            wantMessageSent = true;
            break;
        case Command::CommandChatMode::All:
            wantMessage     = true;
            wantMessageSent = cfg.allowSelfMessages;
            break;
        case Command::CommandChatMode::Auto:
            break;
        }
    }

    std::lock_guard subLock(mSubMutex);
    if (wantMessage) {
        if (mMessageSubId == Event::kInvalidSubscriptionId) {
            auto msgSub = Event::EventBus::on<Event::Events::Message>(
                    [this](const Event::MessageEvent& msg) { (void) handleChatMessage(msg, false); },
                    Event::EventPriority::Normal,
                    "CloverCore");
            if (msgSub) {
                mMessageSubId = msgSub->release();
            }
        }
    } else if (mMessageSubId != Event::kInvalidSubscriptionId) {
        Event::EventBus::off(mMessageSubId);
        mMessageSubId = Event::kInvalidSubscriptionId;
    }

    if (wantMessageSent) {
        if (mMessageSentSubId == Event::kInvalidSubscriptionId) {
            auto sentSub = Event::EventBus::on<Event::Events::MessageSent>(
                    [this](const Event::MessageEvent& msg) { (void) handleChatMessage(msg, true); },
                    Event::EventPriority::Normal,
                    "CloverCore");
            if (sentSub) {
                mMessageSentSubId = sentSub->release();
            }
        }
    } else if (mMessageSentSubId != Event::kInvalidSubscriptionId) {
        Event::EventBus::off(mMessageSentSubId);
        mMessageSentSubId = Event::kInvalidSubscriptionId;
    }
}

void CommandRuntime::setChatSender(ChatSenderFn sender) {
    std::lock_guard lock(mHookMutex);
    mChatSender = std::move(sender);
}

void CommandRuntime::setForwardSender(ForwardSenderFn sender) {
    std::lock_guard lock(mHookMutex);
    mForwardSender = std::move(sender);
}

void CommandRuntime::setReactionSender(ReactionSenderFn sender) {
    std::lock_guard lock(mHookMutex);
    mReactionSender = std::move(sender);
}

void CommandRuntime::setQuotedMessageFetcher(QuotedMessageFetcherFn fetcher) {
    std::lock_guard lock(mHookMutex);
    mQuotedMessageFetcher = std::move(fetcher);
}

void CommandRuntime::setQuotedMessageBySeqFetcher(QuotedMessageBySeqFetcherFn fetcher) {
    std::lock_guard lock(mHookMutex);
    mQuotedMessageBySeqFetcher = std::move(fetcher);
}

void CommandRuntime::setGroupMemberRoleResolver(GroupMemberRoleResolverFn resolver) {
    std::lock_guard lock(mHookMutex);
    mGroupMemberRoleResolver = std::move(resolver);
}

void CommandRuntime::registerBuiltinHelpCommand() {
    CommandInternal::RegisterBuiltinHelp(*this, mBuiltinHelpId);
}

void CommandRuntime::unregisterBuiltinHelpCommand() {
    if (mBuiltinHelpId != Command::kInvalidCommandHandleId) {
        (void) unregisterCommandById(mBuiltinHelpId);
        mBuiltinHelpId = Command::kInvalidCommandHandleId;
    }
}

auto CommandRuntime::handleChatMessage(const Event::MessageEvent& msg, const bool isSelf)
        -> Async::Future<Command::CommandExecutionResult> {
    Command::CommandConfig cfg;
    {
        std::shared_lock lock(mMutex);
        cfg = mConfig;
    }

    const auto effective = ResolveEffectiveChatMode(cfg.chatMode);
    if (effective == Command::CommandChatMode::Off) {
        return Async::Future<Command::CommandExecutionResult>::resolved(
                Command::CommandExecutionResult{.status = Command::CommandStatus::NotMatched});
    }
    if (effective == Command::CommandChatMode::SelfOnly && !isSelf) {
        return Async::Future<Command::CommandExecutionResult>::resolved(
                Command::CommandExecutionResult{.status = Command::CommandStatus::NotMatched});
    }

    if (isSelf) {
        if (effective == Command::CommandChatMode::All && !cfg.allowSelfMessages) {
            return Async::Future<Command::CommandExecutionResult>::resolved(
                    Command::CommandExecutionResult{.status = Command::CommandStatus::NotMatched});
        }
        const std::string textForLoop = CommandInternal::NormalizeForSelfLoop(
                !msg.rawText.empty() ? msg.rawText : CommandInternal::FormatSegmentsPlainText(msg.segments));
        if (consumeSelfSentMessage(msg.peerUid, textForLoop, msg.msgId)) {
            return Async::Future<Command::CommandExecutionResult>::resolved(
                    Command::CommandExecutionResult{.status = Command::CommandStatus::NotMatched});
        }
    }

    auto origin = Command::CommandOrigin::FromMessageEvent(msg, isSelf);
    if (!msg.segments.empty()) {
        return executeSegments(msg.segments, std::move(origin));
    }
    if (!msg.rawText.empty()) {
        return execute(msg.rawText, std::move(origin));
    }
    return Async::Future<Command::CommandExecutionResult>::resolved(
            Command::CommandExecutionResult{.status = Command::CommandStatus::NotMatched});
}

void CommandRuntime::recordSelfSentMessage(const std::string_view peerUid,
                                           const std::string_view normalizedText,
                                           const std::string_view msgId) {
    const auto      now = std::chrono::steady_clock::now();
    std::lock_guard lock(mSelfSentMutex);
    while (!mSelfSentHistory.empty() && now - mSelfSentHistory.front().timestamp > kSelfSentTtl) {
        mSelfSentHistory.pop_front();
    }
    if (!msgId.empty()) {
        for (auto& it: std::views::reverse(mSelfSentHistory)) {
            if (it.msgId.empty() && it.peerUid == peerUid && it.normalizedText == normalizedText) {
                it.msgId     = std::string(msgId);
                it.timestamp = now;
                return;
            }
        }
    }
    if (mSelfSentHistory.size() >= kSelfSentMaxItems) {
        mSelfSentHistory.pop_front();
    }
    mSelfSentHistory.push_back(SentFingerprint{
            .msgId          = std::string(msgId),
            .peerUid        = std::string(peerUid),
            .normalizedText = std::string(normalizedText),
            .timestamp      = now,
    });
}

bool CommandRuntime::consumeSelfSentMessage(const std::string_view peerUid,
                                            const std::string_view normalizedText,
                                            const std::string_view msgId) {
    const auto      now = std::chrono::steady_clock::now();
    std::lock_guard lock(mSelfSentMutex);
    while (!mSelfSentHistory.empty() && now - mSelfSentHistory.front().timestamp > kSelfSentTtl) {
        mSelfSentHistory.pop_front();
    }
    if (!msgId.empty()) {
        for (auto it = mSelfSentHistory.begin(); it != mSelfSentHistory.end(); ++it) {
            if (!it->msgId.empty() && it->msgId == msgId) {
                mSelfSentHistory.erase(it);
                return true;
            }
        }
    }
    for (auto it = mSelfSentHistory.begin(); it != mSelfSentHistory.end(); ++it) {
        if (it->peerUid == peerUid && it->normalizedText == normalizedText) {
            mSelfSentHistory.erase(it);
            return true;
        }
    }
    return false;
}

auto CommandRuntime::waitPluginIdle(const std::string_view ownerKey) -> Expected<void> {
    if (ownerKey.empty()) {
        return {};
    }
    if (Plugin::Detail::IsPluginActivelyDispatchingOnThisThread(ownerKey)) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::InvalidState,
                          "cannot unload plugin while its command handler is running on this thread");
    }
    if (!Plugin::Detail::WaitPluginActivityIdleAndRevoke(ownerKey, 5000)) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::Timeout,
                          "timed out waiting for active command handlers of '" + std::string(ownerKey) + "'");
    }
    return {};
}

} // namespace CloverNT::Core::Subsystems
