#include <CloverNT/Core/Bridge/StreamHub.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

namespace {

    class RendererSinkSubscriber final : public Bridge::Detail::StreamSubscriberImpl {
    public:
        RendererSinkSubscriber(IBridgeTransport* transport, Bridge::BridgeHandleId subId, std::string ownerKey) noexcept
            : mTransport(transport), mSubId(subId), mOwnerKey(std::move(ownerKey)) {}

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] bool wantsJsThread() const noexcept override {
            return true;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mAlive.load(std::memory_order_acquire);
        }

        void revoke() noexcept override {
            mAlive.store(false, std::memory_order_release);
        }

        void onBatch(const std::span<const Bridge::Detail::StreamItemPtr> batch) override {
            if (!alive() || mTransport == nullptr || batch.empty()) {
                return;
            }
            mTransport->dispatchRendererBatch(mSubId, batch);
        }

    private:
        IBridgeTransport*      mTransport{};
        Bridge::BridgeHandleId mSubId{Bridge::kInvalidBridgeHandleId};
        std::string            mOwnerKey;
        std::atomic<bool>      mAlive{true};
    };

} // namespace

class StreamHub::StreamChannel final : public Bridge::Detail::StreamChannelBackend,
                                       public std::enable_shared_from_this<StreamChannel> {
public:
    struct SubscriberEntry {
        Bridge::BridgeHandleId              id{Bridge::kInvalidBridgeHandleId};
        Bridge::Detail::StreamSubscriberPtr subscriber;
    };

    using SubscriberList     = std::vector<SubscriberEntry>;
    using SubscriberSnapshot = std::shared_ptr<const SubscriberList>;

    StreamChannel(IBridgeTransport*            transport,
                  std::string                  ownerKey,
                  std::string                  name,
                  const Bridge::StreamOptions& options)
        : mTransport(transport),
          mOwnerKey(std::move(ownerKey)),
          mName(std::move(name)),
          mOptions(sanitizeOptions(options)),
          mRing(mOptions.capacity),
          mSubscribers(std::make_shared<const SubscriberList>()) {}

    [[nodiscard]] auto ownerKey() const noexcept -> std::string_view {
        return mOwnerKey;
    }

    [[nodiscard]] auto name() const noexcept -> std::string_view {
        return mName;
    }

    [[nodiscard]] auto options() const noexcept -> const Bridge::StreamOptions& {
        return mOptions;
    }

    [[nodiscard]] auto subscriberCount() const noexcept -> std::size_t {
        std::lock_guard lock(mSubMutex);
        return mSubscribers ? mSubscribers->size() : 0;
    }

    auto detachTransport() noexcept -> std::vector<Bridge::BridgeHandleId> {
        close();
        {
            std::lock_guard lock(mQueueMutex);
            clearRingLocked();
        }
        std::shared_ptr<const SubscriberList> detached;
        {
            std::lock_guard subLock(mSubMutex);
            mTransport = nullptr;
            detached   = std::exchange(mSubscribers, std::make_shared<const SubscriberList>());
        }
        std::vector<Bridge::BridgeHandleId> detachedIds;
        if (detached) {
            detachedIds.reserve(detached->size());
            for (const auto& [id, subscriber]: *detached) {
                detachedIds.push_back(id);
                if (subscriber) {
                    subscriber->revoke();
                }
            }
        }
        return detachedIds;
    }

    [[nodiscard]] auto pushItem(Bridge::Detail::StreamItemPtr item) -> Expected<void> override {
        if (!item) {
            return {};
        }
        if (mClosed.load(std::memory_order_acquire)) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::StreamClosed,
                                             "stream '" + mName + "' is closed");
        }

        {
            std::unique_lock lock(mQueueMutex);
            if (mClosed.load(std::memory_order_relaxed)) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::StreamClosed,
                                                 "stream '" + mName + "' is closed");
            }

            const std::size_t capacity = mRing.size();
            if (mOptions.overflow == Bridge::OverflowPolicy::CoalesceLatest) {
                if (mCount > 0) {
                    mDroppedCount.fetch_add(mCount, std::memory_order_relaxed);
                    clearRingLocked();
                }
                pushRingLocked(std::move(item));
            } else if (mCount < capacity) {
                pushRingLocked(std::move(item));
            } else {
                switch (mOptions.overflow) {
                case Bridge::OverflowPolicy::DropOldest:
                    mRing[mHead] = std::move(item);
                    mHead        = (mHead + 1) % capacity;
                    mDroppedCount.fetch_add(1, std::memory_order_relaxed);
                    break;

                case Bridge::OverflowPolicy::DropNewest:
                    mDroppedCount.fetch_add(1, std::memory_order_relaxed);
                    return {};

                case Bridge::OverflowPolicy::CoalesceLatest:
                    clearRingLocked();
                    pushRingLocked(std::move(item));
                    break;

                case Bridge::OverflowPolicy::Block: {
                    if (mTransport != nullptr && mTransport->isOnJsThread()) {
                        mDroppedCount.fetch_add(1, std::memory_order_relaxed);
                        return Reflect::BridgeUnexpected(
                                Reflect::BridgeErrorCode::StreamFull,
                                "stream '" + mName +
                                        "' is full (OverflowPolicy::Block cannot block the JS main thread)");
                    }
                    mSpaceCv.wait(lock,
                                  [&] { return mClosed.load(std::memory_order_relaxed) || mCount < mRing.size(); });
                    if (mClosed.load(std::memory_order_relaxed)) {
                        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::StreamClosed,
                                                         "stream '" + mName + "' was closed while waiting");
                    }
                    pushRingLocked(std::move(item));
                    break;
                }
                }
            }
        }

        signalDrainIfNeeded();
        return {};
    }

    void close() noexcept override {
        if (const bool wasClosed = mClosed.exchange(true, std::memory_order_acq_rel); !wasClosed) {
            std::lock_guard lock(mQueueMutex);
            mSpaceCv.notify_all();
        }
    }

    [[nodiscard]] bool isClosed() const noexcept override {
        return mClosed.load(std::memory_order_acquire);
    }

    [[nodiscard]] auto pending() const noexcept -> std::size_t override {
        std::lock_guard lock(mQueueMutex);
        return mCount;
    }

    [[nodiscard]] auto droppedCount() const noexcept -> std::uint64_t override {
        return mDroppedCount.load(std::memory_order_relaxed);
    }

    void addSubscriber(const Bridge::BridgeHandleId id, Bridge::Detail::StreamSubscriberPtr sub) {
        {
            std::lock_guard lock(mSubMutex);
            auto            next = std::make_shared<SubscriberList>(*mSubscribers);
            next->push_back(SubscriberEntry{.id = id, .subscriber = std::move(sub)});
            mSubscribers = std::move(next);
        }
        if (pending() > 0) {
            signalDrainIfNeeded();
        }
    }

    bool removeSubscriber(const Bridge::BridgeHandleId id) noexcept {
        Bridge::Detail::StreamSubscriberPtr removed;
        {
            std::lock_guard lock(mSubMutex);
            auto            next = std::make_shared<SubscriberList>();
            next->reserve(mSubscribers->size());
            for (const auto& entry: *mSubscribers) {
                if (entry.id == id) {
                    removed = entry.subscriber;
                } else {
                    next->push_back(entry);
                }
            }
            if (!removed) {
                return false;
            }
            mSubscribers = std::move(next);
        }
        removed->revoke();
        return true;
    }

    auto removeSubscribersOwnedBy(const std::string_view clearKey) -> std::vector<Bridge::BridgeHandleId> {
        std::vector<Bridge::BridgeHandleId>              removedIds;
        std::vector<Bridge::Detail::StreamSubscriberPtr> removedSubs;
        {
            std::lock_guard lock(mSubMutex);
            auto            next = std::make_shared<SubscriberList>();
            next->reserve(mSubscribers->size());
            for (const auto& entry: *mSubscribers) {
                if (entry.subscriber && OwnerMatchesClearTarget(entry.subscriber->ownerKey(), clearKey)) {
                    removedIds.push_back(entry.id);
                    removedSubs.push_back(entry.subscriber);
                } else {
                    next->push_back(entry);
                }
            }
            if (!removedIds.empty()) {
                mSubscribers = std::move(next);
            }
        }
        for (const auto& sub: removedSubs) {
            if (sub) {
                sub->revoke();
            }
        }
        return removedIds;
    }

private:
    enum class DrainState : std::uint8_t {
        Idle     = 0,
        Signaled = 1,
        Draining = 2,
    };

    static constexpr std::size_t kMaxStreamCapacity = 1u << 20;

    [[nodiscard]] static auto sanitizeOptions(Bridge::StreamOptions opts) noexcept -> Bridge::StreamOptions {
        opts.capacity = std::clamp<std::size_t>(opts.capacity, 1u, kMaxStreamCapacity);
        if (opts.maxBatchSize == 0) {
            opts.maxBatchSize = 1;
        }
        return opts;
    }

    void pushRingLocked(Bridge::Detail::StreamItemPtr item) noexcept {
        const std::size_t capacity = mRing.size();
        const std::size_t tail     = (mHead + mCount) % capacity;
        mRing[tail]                = std::move(item);
        ++mCount;
    }

    [[nodiscard]] auto popRingLocked() noexcept -> Bridge::Detail::StreamItemPtr {
        auto item = std::move(mRing[mHead]);
        mRing[mHead].reset();
        mHead = (mHead + 1) % mRing.size();
        --mCount;
        return item;
    }

    void clearRingLocked() noexcept {
        const std::size_t capacity = mRing.size();
        for (std::size_t i = 0; i < mCount; ++i) {
            mRing[(mHead + i) % capacity].reset();
        }
        mHead  = 0;
        mCount = 0;
    }

    [[nodiscard]] auto snapshotSubscribers() const -> SubscriberSnapshot {
        std::lock_guard lock(mSubMutex);
        return mSubscribers;
    }

    void signalDrainIfNeeded() {
        const auto subs = snapshotSubscribers();
        if (!subs || subs->empty()) {
            return;
        }

        auto state = mDrainState.load(std::memory_order_acquire);
        for (;;) {
            if (state == DrainState::Signaled) {
                return;
            }
            if (state == DrainState::Draining) {
                if (mDrainState.compare_exchange_weak(
                            state, DrainState::Signaled, std::memory_order_acq_rel, std::memory_order_acquire)) {
                    return;
                }
                continue;
            }
            if (mDrainState.compare_exchange_weak(
                        state, DrainState::Signaled, std::memory_order_acq_rel, std::memory_order_acquire)) {
                scheduleDrain(*subs);
                return;
            }
        }
    }

    void scheduleDrain(const SubscriberList& subsHint) {
        IBridgeTransport* transport;
        {
            std::lock_guard lock(mSubMutex);
            transport = mTransport;
        }
        if (transport == nullptr) {
            mDrainState.store(DrainState::Idle, std::memory_order_release);
            return;
        }

        bool allWantJs = !subsHint.empty();
        for (const auto& [id, subscriber]: subsHint) {
            if (subscriber && subscriber->alive() && !subscriber->wantsJsThread()) {
                allWantJs = false;
                break;
            }
        }

        auto self = shared_from_this();
        if (allWantJs) {
            if (transport->postToJsThread([self] { self->drainLoop(); })) {
                return;
            }
        }
        if (!transport->postToWorkerPool([self] { self->drainLoop(); })) {
            drainLoop();
        }
    }

    void drainLoop() {
        std::vector<Bridge::Detail::StreamItemPtr> batch;
        batch.reserve(mOptions.maxBatchSize);

        for (;;) {
            mDrainState.store(DrainState::Draining, std::memory_order_release);

            for (;;) {
                const auto subs = snapshotSubscribers();
                if (!subs || subs->empty()) {
                    break;
                }

                batch.clear();
                {
                    std::lock_guard   lock(mQueueMutex);
                    const std::size_t count = std::min(mCount, mOptions.maxBatchSize);
                    for (std::size_t i = 0; i < count; ++i) {
                        batch.push_back(popRingLocked());
                    }
                    if (count > 0 && mOptions.overflow == Bridge::OverflowPolicy::Block) {
                        mSpaceCv.notify_all();
                    }
                }
                if (batch.empty()) {
                    break;
                }

                deliverBatch(*subs, batch);
            }

            if (auto expected = DrainState::Draining;
                mDrainState.compare_exchange_strong(expected, DrainState::Idle, std::memory_order_acq_rel)) {
                const auto subs = snapshotSubscribers();
                if (subs && !subs->empty() && pending() > 0) {
                    if (auto idleExpected = DrainState::Idle; mDrainState.compare_exchange_strong(
                                idleExpected, DrainState::Signaled, std::memory_order_acq_rel)) {
                        continue;
                    }
                }
                break;
            }
        }
    }

    void deliverBatch(const SubscriberList& subs, const std::span<const Bridge::Detail::StreamItemPtr> batch) const {
        IBridgeTransport* transport;
        {
            std::lock_guard lock(mSubMutex);
            transport = mTransport;
        }
        const bool onJsThread = transport != nullptr && transport->isOnJsThread();

        std::vector<Bridge::Detail::StreamSubscriberPtr> deferredJsSubs;
        for (const auto& [id, subscriber]: subs) {
            if (!subscriber || !subscriber->alive()) {
                continue;
            }
            if (!subscriber->wantsJsThread() || onJsThread) {
                subscriber->onBatch(batch);
            } else {
                deferredJsSubs.push_back(subscriber);
            }
        }

        if (!deferredJsSubs.empty() && transport != nullptr) {
            std::vector batchCopy(batch.begin(), batch.end());
            (void) transport->postToJsThread([jsSubs = std::move(deferredJsSubs), items = std::move(batchCopy)] {
                for (const auto& sub: jsSubs) {
                    if (sub && sub->alive()) {
                        sub->onBatch(items);
                    }
                }
            });
        }
    }

    IBridgeTransport*     mTransport{};
    std::string           mOwnerKey;
    std::string           mName;
    Bridge::StreamOptions mOptions;

    mutable std::mutex                         mQueueMutex;
    std::condition_variable                    mSpaceCv;
    std::vector<Bridge::Detail::StreamItemPtr> mRing;
    std::size_t                                mHead{0};
    std::size_t                                mCount{0};
    std::atomic<bool>                          mClosed{false};
    std::atomic<std::uint64_t>                 mDroppedCount{0};
    std::atomic<DrainState>                    mDrainState{DrainState::Idle};

    mutable std::mutex mSubMutex;
    SubscriberSnapshot mSubscribers;
};

auto StreamHub::createStream(const std::string_view       callerOwnerKey,
                             const std::string_view       name,
                             const Bridge::StreamOptions& options)
        -> Expected<Bridge::Detail::StreamChannelBackendPtr> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    const auto owner   = EffectiveOwnerKey(callerOwnerKey);
    const auto logical = LogicalPluginOf(owner);

    auto channel = std::make_shared<StreamChannel>(&mTransport, owner, std::string(name), options);
    std::shared_ptr<StreamChannel> displaced;
    {
        std::unique_lock lock(mMutex);
        auto&            ns = mNamespaces[logical];
        if (const auto existingIt = ns.find(name); existingIt != ns.end()) {
            if (!options.overwrite) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointAlreadyExists,
                                                 "stream '" + std::string(name) + "' already exists in plugin '" +
                                                         logical + "'");
            }
            displaced = std::move(existingIt->second);
            ns.erase(existingIt);
        }
        ns.emplace(std::string(name), channel);
    }

    if (displaced) {
        if (const auto deadIds = displaced->detachTransport(); !deadIds.empty()) {
            std::unique_lock lock(mMutex);
            for (const auto id: deadIds) {
                mSubById.erase(id);
            }
        }
    }
    return channel;
}

auto StreamHub::openStream(const std::string_view callerOwnerKey,
                           const std::string_view targetPlugin,
                           const std::string_view name) const -> Expected<Bridge::Detail::StreamChannelBackendPtr> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    const auto targetLogical = ResolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "stream '" + std::string(name) + "' not found in plugin '" + targetLogical +
                                                 "'");
    }
    const auto stIt = nsIt->second.find(name);
    if (stIt == nsIt->second.end() || !stIt->second) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "stream '" + std::string(name) + "' not found in plugin '" + targetLogical +
                                                 "'");
    }
    if (!CanCallerAccess(callerOwnerKey, targetLogical, stIt->second->options().visibility)) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "stream '" + std::string(name) + "' in plugin '" + targetLogical +
                                                 "' is private");
    }
    return stIt->second;
}

bool StreamHub::closeStreamByName(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    const auto logical = LogicalPluginOf(EffectiveOwnerKey(callerOwnerKey));

    std::shared_ptr<StreamChannel> channel;
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(logical);
        if (nsIt == mNamespaces.end()) {
            return false;
        }
        const auto stIt = nsIt->second.find(name);
        if (stIt == nsIt->second.end()) {
            return false;
        }
        channel = std::move(stIt->second);
        nsIt->second.erase(stIt);
        if (nsIt->second.empty()) {
            mNamespaces.erase(nsIt);
        }
    }
    if (channel) {
        if (const auto deadIds = channel->detachTransport(); !deadIds.empty()) {
            std::unique_lock lock(mMutex);
            for (const auto id: deadIds) {
                mSubById.erase(id);
            }
        }
        return true;
    }
    return false;
}

auto StreamHub::subscribeStream(const std::string_view              callerOwnerKey,
                                const std::string_view              targetPlugin,
                                const std::string_view              name,
                                Bridge::Detail::StreamSubscriberPtr subscriber) -> Expected<Bridge::BridgeHandleId> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    if (!subscriber) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument, "stream subscriber is null");
    }
    const auto targetLogical = ResolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_ptr<StreamChannel> channel;
    const auto                     subId = mNextHandleId.fetch_add(1, std::memory_order_relaxed);
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        const auto stIt = nsIt->second.find(name);
        if (stIt == nsIt->second.end() || !stIt->second) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        if (!CanCallerAccess(callerOwnerKey, targetLogical, stIt->second->options().visibility)) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "stream '" + std::string(name) + "' in plugin '" + targetLogical +
                                                     "' is private");
        }
        channel = stIt->second;
        mSubById.emplace(subId, SubIndexEntry{.channel = channel});
    }

    channel->addSubscriber(subId, std::move(subscriber));
    return subId;
}

bool StreamHub::unsubscribeStream(const Bridge::BridgeHandleId id) noexcept {
    if (id == Bridge::kInvalidBridgeHandleId) {
        return false;
    }
    std::shared_ptr<StreamChannel> channel;
    {
        std::unique_lock lock(mMutex);
        const auto       it = mSubById.find(id);
        if (it == mSubById.end()) {
            return false;
        }
        channel = it->second.channel.lock();
        mSubById.erase(it);
    }
    return channel ? channel->removeSubscriber(id) : true;
}

auto StreamHub::subscribeFromRenderer(const std::string_view targetPlugin, const std::string_view name)
        -> Expected<Bridge::BridgeHandleId> {
    if (targetPlugin.empty()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                         "target plugin name cannot be empty");
    }
    const auto targetLogical = LogicalPluginOf(targetPlugin);
    const auto subId         = mNextHandleId.fetch_add(1, std::memory_order_relaxed);
    auto       sub           = std::make_shared<RendererSinkSubscriber>(&mTransport, subId, targetLogical);
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    std::shared_ptr<StreamChannel> channel;
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        const auto stIt = nsIt->second.find(name);
        if (stIt == nsIt->second.end() || !stIt->second) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        if (stIt->second->options().exposure != Bridge::Exposure::Renderer) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "stream '" + std::string(name) + "' in plugin '" + targetLogical +
                                                     "' is not exposed to Renderer (set Exposure::Renderer)");
        }
        channel = stIt->second;
        mSubById.emplace(subId, SubIndexEntry{.channel = channel});
    }

    channel->addSubscriber(subId, std::move(sub));
    return subId;
}

auto StreamHub::subscribeFromRendererNative(const std::string_view              targetPlugin,
                                            const std::string_view              name,
                                            Bridge::Detail::StreamSubscriberPtr subscriber)
        -> Expected<Bridge::BridgeHandleId> {
    if (targetPlugin.empty()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                         "target plugin name cannot be empty");
    }
    if (!subscriber) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument, "stream subscriber is null");
    }
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    const auto targetLogical = LogicalPluginOf(targetPlugin);

    std::shared_ptr<StreamChannel> channel;
    const auto                     subId = mNextHandleId.fetch_add(1, std::memory_order_relaxed);
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        const auto stIt = nsIt->second.find(name);
        if (stIt == nsIt->second.end() || !stIt->second) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        if (stIt->second->options().exposure != Bridge::Exposure::Renderer) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "stream '" + std::string(name) + "' in plugin '" + targetLogical +
                                                     "' is not exposed to Renderer (set Exposure::Renderer)");
        }
        channel = stIt->second;
        mSubById.emplace(subId, SubIndexEntry{.channel = channel});
    }

    channel->addSubscriber(subId, std::move(subscriber));
    return subId;
}

bool StreamHub::unsubscribeFromRenderer(const Bridge::BridgeHandleId id) noexcept {
    return unsubscribeStream(id);
}

void StreamHub::clearPlugin(const std::string_view ownerKey) {
    if (ownerKey.empty()) {
        return;
    }

    std::vector<std::shared_ptr<StreamChannel>> removedStreams;
    std::vector<std::shared_ptr<StreamChannel>> survivingStreams;
    {
        std::unique_lock lock(mMutex);
        for (auto nsIt = mNamespaces.begin(); nsIt != mNamespaces.end();) {
            auto& streams = nsIt->second;
            for (auto stIt = streams.begin(); stIt != streams.end();) {
                if (stIt->second && OwnerMatchesClearTarget(stIt->second->ownerKey(), ownerKey)) {
                    removedStreams.push_back(std::move(stIt->second));
                    stIt = streams.erase(stIt);
                } else {
                    if (stIt->second) {
                        survivingStreams.push_back(stIt->second);
                    }
                    ++stIt;
                }
            }
            if (streams.empty()) {
                nsIt = mNamespaces.erase(nsIt);
            } else {
                ++nsIt;
            }
        }
    }

    std::vector<Bridge::BridgeHandleId> purgedSubIds;
    for (const auto& ch: removedStreams) {
        auto ids = ch->detachTransport();
        purgedSubIds.insert(purgedSubIds.end(), ids.begin(), ids.end());
    }

    for (const auto& ch: survivingStreams) {
        auto ids = ch->removeSubscribersOwnedBy(ownerKey);
        purgedSubIds.insert(purgedSubIds.end(), ids.begin(), ids.end());
    }

    if (!purgedSubIds.empty()) {
        std::unique_lock lock(mMutex);
        for (const auto id: purgedSubIds) {
            mSubById.erase(id);
        }
    }
}

void StreamHub::detachAll() noexcept {
    std::vector<std::shared_ptr<StreamChannel>> channels;
    {
        std::unique_lock lock(mMutex);
        for (auto& ns: mNamespaces | std::views::values) {
            for (auto& ch: ns | std::views::values) {
                if (ch) {
                    channels.push_back(std::move(ch));
                }
            }
        }
        mNamespaces.clear();
        mSubById.clear();
    }
    for (const auto& ch: channels) {
        ch->detachTransport();
    }
}

auto StreamHub::inspect() const -> std::map<std::string, std::vector<InspectStreamEntry>, std::less<>> {
    std::shared_lock                                                    lock(mMutex);
    std::map<std::string, std::vector<InspectStreamEntry>, std::less<>> out;
    for (const auto& [plugin, streams]: mNamespaces) {
        auto& list = out[plugin];
        list.reserve(streams.size());
        for (const auto& [name, ch]: streams) {
            if (!ch) {
                continue;
            }
            const auto& opts = ch->options();
            list.push_back(InspectStreamEntry{
                    .name            = name,
                    .ownerKey        = std::string{ch->ownerKey()},
                    .visibility      = opts.visibility,
                    .exposure        = opts.exposure,
                    .capacity        = opts.capacity,
                    .maxBatchSize    = opts.maxBatchSize,
                    .overflow        = opts.overflow,
                    .subscriberCount = ch->subscriberCount(),
            });
        }
    }
    return out;
}

} // namespace CloverNT::Core::Subsystems
