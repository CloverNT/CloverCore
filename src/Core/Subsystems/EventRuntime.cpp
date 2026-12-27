#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Class.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

auto GetCoreLogger() -> CloverNT::Logger& {
    return CloverNT::Core::CoreLogger();
}

[[nodiscard]] bool SlotPrecedes(const CloverNT::Event::ListenerSlotPtr& lhs,
                                const CloverNT::Event::ListenerSlotPtr& rhs) noexcept {
    if (lhs->priority() != rhs->priority()) {
        return lhs->priority() > rhs->priority();
    }
    return lhs->id() < rhs->id();
}

} // namespace

namespace CloverNT::Core::Subsystems {

auto EventRuntime::onLoad() -> Expected<void> {
    return {};
}

auto EventRuntime::onUnload() -> Expected<void> {
    if (Reflect::Detail::HasAnyActiveDispatchOnThisThread()) {
        return Unexpected(ErrorCategory::Event,
                          CommonErrorCode::InvalidState,
                          "cannot unload event system while an event listener is running");
    }
    {
        std::unique_lock lock(mMutex);
        mChannels.clear();
        mSlotTopics.clear();
    }
    if (std::string stuck; !Reflect::Detail::CloseAndDrainAllPluginActivities(5000, stuck)) {
        return Unexpected(ErrorCategory::Event,
                          CommonErrorCode::OperationFailed,
                          "timed out waiting for active plugin callbacks to finish: " + stuck);
    }
    return {};
}

auto EventRuntime::onEnable() -> Expected<void> {
    return {};
}

auto EventRuntime::onDisable() -> Expected<void> {
    return {};
}

auto EventRuntime::addSlot(const std::string_view topic, Event::ListenerSlotPtr slot)
        -> Expected<Event::SubscriptionId> {
    if (topic.empty()) {
        return Unexpected(ErrorCategory::Event, CommonErrorCode::InvalidArgument, "event topic cannot be empty");
    }
    if (!slot || slot->id() == Event::kInvalidSubscriptionId) {
        return Unexpected(ErrorCategory::Event, CommonErrorCode::InvalidArgument, "event listener is invalid");
    }

    std::unique_lock lock(mMutex);
    if (!isEnabled()) {
        return Unexpected(ErrorCategory::Event, CommonErrorCode::Inactive, "event system is not active");
    }
    if (mSlotTopics.contains(slot->id())) {
        return Unexpected(ErrorCategory::Event, CommonErrorCode::AlreadyExists, "duplicate subscription id");
    }

    const auto id    = slot->id();
    auto& [snapshot] = mChannels[std::string(topic)];
    auto nextList    = std::make_shared<SlotList>();
    if (snapshot) {
        nextList->reserve(snapshot->size() + 1);
        for (const auto& existing: *snapshot) {
            if (!existing->isConsumed()) {
                nextList->push_back(existing);
            } else {
                mSlotTopics.erase(existing->id());
            }
        }
    }
    const auto insertPos = std::ranges::upper_bound(*nextList, slot, SlotPrecedes);
    nextList->insert(insertPos, std::move(slot));
    snapshot = std::move(nextList);
    mSlotTopics.emplace(id, std::string(topic));
    return id;
}

bool EventRuntime::removeSlot(const Event::SubscriptionId id) noexcept {
    if (id == Event::kInvalidSubscriptionId) {
        return false;
    }
    Event::ListenerSlotPtr removedSlot;
    {
        std::unique_lock lock(mMutex);
        const auto       topicIt = mSlotTopics.find(id);
        if (topicIt == mSlotTopics.end()) {
            return false;
        }
        const std::string topic = topicIt->second;
        mSlotTopics.erase(topicIt);

        if (const auto chanIt = mChannels.find(topic); chanIt != mChannels.end() && chanIt->second.snapshot) {
            auto nextList = std::make_shared<SlotList>();
            nextList->reserve(chanIt->second.snapshot->size());
            for (const auto& slot: *chanIt->second.snapshot) {
                if (slot->id() == id) {
                    removedSlot = slot;
                } else if (!slot->isConsumed()) {
                    nextList->push_back(slot);
                } else {
                    mSlotTopics.erase(slot->id());
                }
            }
            if (nextList->empty()) {
                mChannels.erase(chanIt);
            } else {
                chanIt->second.snapshot = std::move(nextList);
            }
        }
    }
    removedSlot.reset();
    return true;
}

bool EventRuntime::hasSubscription(const Event::SubscriptionId id) const noexcept {
    if (id == Event::kInvalidSubscriptionId) {
        return false;
    }
    std::shared_lock lock(mMutex);
    const auto       topicIt = mSlotTopics.find(id);
    if (topicIt == mSlotTopics.end()) {
        return false;
    }
    if (const auto chanIt = mChannels.find(topicIt->second); chanIt != mChannels.end() && chanIt->second.snapshot) {
        for (const auto& slot: *chanIt->second.snapshot) {
            if (slot->id() == id) {
                return !slot->isConsumed();
            }
        }
    }
    return false;
}

auto EventRuntime::listenerCount(const std::string_view topic) const noexcept -> std::size_t {
    std::shared_lock lock(mMutex);
    if (topic.empty()) {
        std::size_t total = 0;
        for (const auto& [snapshot]: mChannels | std::views::values) {
            if (snapshot) {
                for (const auto& slot: *snapshot) {
                    if (!slot->isConsumed()) {
                        ++total;
                    }
                }
            }
        }
        return total;
    }
    if (const auto it = mChannels.find(topic); it != mChannels.end() && it->second.snapshot) {
        std::size_t count = 0;
        for (const auto& slot: *it->second.snapshot) {
            if (!slot->isConsumed()) {
                ++count;
            }
        }
        return count;
    }
    return 0;
}

auto EventRuntime::topics() const -> std::vector<std::string> {
    std::shared_lock         lock(mMutex);
    std::vector<std::string> names;
    names.reserve(mChannels.size());
    for (const auto& [name, chan]: mChannels) {
        if (chan.snapshot && !chan.snapshot->empty()) {
            names.push_back(name);
        }
    }
    return names;
}

void EventRuntime::compactConsumedOnceSlots(const std::string_view topic) noexcept {
    std::vector<Event::ListenerSlotPtr> doomed;
    {
        std::unique_lock lock(mMutex);
        const auto       chanIt = mChannels.find(topic);
        if (chanIt == mChannels.end() || !chanIt->second.snapshot) {
            return;
        }
        bool anyConsumed = false;
        for (const auto& slot: *chanIt->second.snapshot) {
            if (slot->isConsumed()) {
                anyConsumed = true;
                break;
            }
        }
        if (!anyConsumed) {
            return;
        }
        auto nextList = std::make_shared<SlotList>();
        nextList->reserve(chanIt->second.snapshot->size());
        for (const auto& slot: *chanIt->second.snapshot) {
            if (slot->isConsumed()) {
                mSlotTopics.erase(slot->id());
                doomed.push_back(slot);
            } else {
                nextList->push_back(slot);
            }
        }
        if (nextList->empty()) {
            mChannels.erase(chanIt);
        } else {
            chanIt->second.snapshot = std::move(nextList);
        }
    }
    doomed.clear();
}

auto EventRuntime::dispatch(Event::EventInvocation& inv) -> Expected<bool> {
    ImmutableSlotList                           snapshot;
    std::vector<Reflect::PluginActivity::Guard> pinnedGuards;
    {
        std::shared_lock lock(mMutex);
        if (!isEnabled()) {
            return false;
        }
        const auto it = mChannels.find(inv.topic());
        if (it == mChannels.end() || !it->second.snapshot || it->second.snapshot->empty()) {
            return false;
        }
        snapshot = it->second.snapshot;
        pinnedGuards.reserve(snapshot->size());
        for (const auto& slot: *snapshot) {
            if (slot->activity()) {
                pinnedGuards.push_back(slot->activity()->tryEnter());
            } else {
                pinnedGuards.emplace_back();
            }
        }
    }

    struct SnapshotHoldCleanup {
        ImmutableSlotList&                           snap;
        std::vector<Reflect::PluginActivity::Guard>& guards;
        ~SnapshotHoldCleanup() {
            snap.reset();
            guards.clear();
        }
    } holdCleanup{.snap = snapshot, .guards = pinnedGuards};

    bool anyOnceConsumed = false;

    for (std::size_t i = 0; i < snapshot->size(); ++i) {
        const auto& slot = (*snapshot)[i];
        if (slot->activity() && (!pinnedGuards[i] || slot->activity()->isClosing())) {
            continue;
        }
        if (inv.isCancelled() && slot->priority() != Event::EventPriority::Monitor) {
            continue;
        }
        if (!slot->tryConsumeOnce()) {
            continue;
        }
        if (slot->isOnce()) {
            anyOnceConsumed = true;
        }

        try {
            Reflect::ScopedOwnerPlugin            ownerScope(slot->ownerPlugin());
            Reflect::Detail::ScopedDispatchPlugin dispatchScope(std::string(slot->ownerPlugin()));
            slot->dispatch(inv);
        } catch (const Exception& ex) {
            GetCoreLogger().error("Event listener {} (owner '{}') faulted on '{}': {}",
                                  slot->id(),
                                  slot->ownerPlugin(),
                                  inv.topic(),
                                  ex.describe());
        } catch (const std::exception& ex) {
            GetCoreLogger().error("Event listener {} (owner '{}') threw on '{}': {}",
                                  slot->id(),
                                  slot->ownerPlugin(),
                                  inv.topic(),
                                  ex.what());
        } catch (...) {
            GetCoreLogger().error("Event listener {} (owner '{}') threw an unknown exception on '{}'",
                                  slot->id(),
                                  slot->ownerPlugin(),
                                  inv.topic());
        }
    }

    if (anyOnceConsumed) {
        compactConsumedOnceSlots(inv.topic());
    }
    return inv.isCancelled();
}

auto EventRuntime::clearPlugin(const std::string_view pluginName) -> Expected<void> {
    if (pluginName.empty()) {
        return {};
    }
    Reflect::Detail::BeginClosePluginActivity(pluginName);

    std::vector<Event::ListenerSlotPtr> removedSlots;
    {
        std::unique_lock lock(mMutex);
        for (auto chanIt = mChannels.begin(); chanIt != mChannels.end();) {
            const auto& snap = chanIt->second.snapshot;
            if (!snap || snap->empty()) {
                chanIt = mChannels.erase(chanIt);
                continue;
            }
            bool matches = false;
            for (const auto& slot: *snap) {
                if (slot->ownerPlugin() == pluginName || slot->isConsumed()) {
                    matches = true;
                    break;
                }
            }
            if (!matches) {
                ++chanIt;
                continue;
            }
            auto nextList = std::make_shared<SlotList>();
            nextList->reserve(snap->size());
            for (const auto& slot: *snap) {
                if (slot->ownerPlugin() == pluginName || slot->isConsumed()) {
                    mSlotTopics.erase(slot->id());
                    removedSlots.push_back(slot);
                } else {
                    nextList->push_back(slot);
                }
            }
            if (nextList->empty()) {
                chanIt = mChannels.erase(chanIt);
            } else {
                chanIt->second.snapshot = std::move(nextList);
                ++chanIt;
            }
        }
    }
    removedSlots.clear();
    return {};
}

auto EventRuntime::waitPluginIdle(const std::string_view pluginName) -> Expected<void> {
    if (pluginName.empty()) {
        return {};
    }
    if (Reflect::Detail::IsPluginActivelyDispatchingOnThisThread(pluginName)) {
        return Unexpected(ErrorCategory::Event,
                          CommonErrorCode::InvalidState,
                          "cannot unload plugin '" + std::string(pluginName) + "' from inside its own active callback");
    }
    if (!Reflect::Detail::WaitPluginActivityIdleAndRevoke(pluginName, 5000)) {
        return Unexpected(ErrorCategory::Event,
                          CommonErrorCode::OperationFailed,
                          "timed out waiting for active callbacks of plugin '" + std::string(pluginName) +
                                  "' to finish");
    }
    return {};
}

} // namespace CloverNT::Core::Subsystems

namespace CloverNT::Event {

namespace {

    [[nodiscard]] auto RequireEventRuntime()
            -> Expected<Core::Subsystems::SubsystemRef<Core::Subsystems::EventRuntime>> {
        return Core::Subsystems::SubsystemManager::getInstance().requireSubsystem<Core::Subsystems::EventRuntime>();
    }

    [[nodiscard]] auto ValidateTopicSyntax(const std::string_view topic) -> Expected<std::size_t> {
        if (topic.empty()) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied, "event topic cannot be empty");
        }
        const auto colon = topic.find(':');
        if (colon == 0 || colon == topic.size() - 1) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "invalid event topic '" + std::string(topic) +
                                                     "': expected '<namespace>:<topic>'");
        }
        return colon;
    }

} // namespace

namespace Detail {

    void ReportListenerDispatchError(const std::string_view topic,
                                     const std::string_view ownerPlugin,
                                     const Error&           error) noexcept {
        try {
            GetCoreLogger().error("Event listener (owner '{}') on '{}': {}", ownerPlugin, topic, error.message);
        } catch (...) {}
    }

} // namespace Detail

bool ScopedSubscription::unsubscribe() noexcept {
    const auto id = std::exchange(mId, kInvalidSubscriptionId);
    if (id == kInvalidSubscriptionId) {
        return false;
    }
    return EventBus::off(id);
}

auto EventBus::allocateSubscriptionId() noexcept -> SubscriptionId {
    static std::atomic<SubscriptionId> sNextId{1};
    return sNextId.fetch_add(1, std::memory_order_relaxed);
}

auto EventBus::normalizeSubscribeTopic(const std::string_view rawTopic,
                                       const std::string_view ownerPlugin,
                                       const bool             normalizeBare) -> Expected<std::string> {
    const auto colon = ValidateTopicSyntax(rawTopic);
    if (!colon) {
        return Unexpected(colon.error());
    }
    if (*colon == std::string_view::npos) {
        if (!normalizeBare) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "event topic '" + std::string(rawTopic) +
                                                     "' must include a '<namespace>:' prefix");
        }
        const std::string_view logicalOwner = Plugin::Detail::LogicalNameOf(ownerPlugin);
        const std::string_view ns           = logicalOwner.empty() ? "CloverCore" : logicalOwner;
        return std::string(ns) + ":" + std::string(rawTopic);
    }
    return std::string(rawTopic);
}

auto EventBus::normalizeEmitTopic(const std::string_view rawTopic,
                                  const std::string_view ownerPlugin,
                                  const bool             normalizeBare) -> Expected<std::string> {
    const auto colon = ValidateTopicSyntax(rawTopic);
    if (!colon) {
        return Unexpected(colon.error());
    }
    const std::string_view logicalOwner   = Plugin::Detail::LogicalNameOf(ownerPlugin);
    const std::string_view effectiveOwner = logicalOwner.empty() ? "CloverCore" : logicalOwner;
    if (*colon == std::string_view::npos) {
        if (!normalizeBare) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "event topic '" + std::string(rawTopic) +
                                                     "' must include a '<namespace>:' prefix");
        }
        if (effectiveOwner == "clovernt") {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "namespace 'clovernt' is reserved for built-in events");
        }
        return std::string(effectiveOwner) + ":" + std::string(rawTopic);
    }

    const std::string_view ns = rawTopic.substr(0, *colon);
    if (ns == "clovernt") {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "namespace 'clovernt' is reserved for built-in events");
    }
    if (effectiveOwner != "CloverCore" && ns != effectiveOwner) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "plugin '" + std::string(effectiveOwner) +
                                                 "' cannot emit events in namespace '" + std::string(ns) + "'");
    }
    return std::string(rawTopic);
}

auto EventBus::addSlot(const std::string_view topic, ListenerSlotPtr slot) -> Expected<SubscriptionId> {
    auto runtime = RequireEventRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().addSlot(topic, std::move(slot));
}

bool EventBus::off(const SubscriptionId id) noexcept {
    const auto runtime = RequireEventRuntime();
    return runtime && runtime->get().removeSlot(id);
}

bool EventBus::hasSubscription(const SubscriptionId id) noexcept {
    const auto runtime = RequireEventRuntime();
    return runtime && runtime->get().hasSubscription(id);
}

auto EventBus::listenerCount(const std::string_view topic) noexcept -> std::size_t {
    const auto runtime = RequireEventRuntime();
    return runtime ? runtime->get().listenerCount(topic) : 0;
}

auto EventBus::topics() -> std::vector<std::string> {
    const auto runtime = RequireEventRuntime();
    return runtime ? runtime->get().topics() : std::vector<std::string>{};
}

auto EventBus::dispatchPluginInvocation(EventInvocation& inv) -> Expected<bool> {
    auto runtime = RequireEventRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().dispatch(inv);
}

auto EventBus::dispatchKernelInvocation(EventInvocation& inv, KernelPublishToken) -> Expected<bool> {
    auto runtime = RequireEventRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().dispatch(inv);
}

auto EventBus::clearPlugin(const std::string_view pluginName) -> Expected<void> {
    auto runtime = RequireEventRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().clearPlugin(pluginName);
}

auto EventBus::waitPluginIdle(const std::string_view pluginName) -> Expected<void> {
    auto runtime = RequireEventRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().waitPluginIdle(pluginName);
}

} // namespace CloverNT::Event
