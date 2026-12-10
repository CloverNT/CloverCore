#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Modules/BridgeRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
#include <CloverNT/Core/PluginOwner.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules {

namespace {

    auto bridgeLogger() -> Logger& {
        return Core::coreLogger();
    }

    [[nodiscard]] auto effectiveOwnerKey(const std::string_view rawOwner) -> std::string {
        return rawOwner.empty() ? std::string("CloverCore") : std::string(rawOwner);
    }

    [[nodiscard]] auto logicalPluginOf(const std::string_view ownerOrPlugin) -> std::string {
        if (ownerOrPlugin.empty()) {
            return "CloverCore";
        }
        return std::string(Plugin::Detail::logicalNameOf(ownerOrPlugin));
    }

    [[nodiscard]] auto resolveTargetLogicalPlugin(const std::string_view callerOwnerKey,
                                                  const std::string_view targetPlugin) -> std::string {
        if (!targetPlugin.empty()) {
            return logicalPluginOf(targetPlugin);
        }
        return logicalPluginOf(effectiveOwnerKey(callerOwnerKey));
    }

    [[nodiscard]] bool canCallerAccess(const std::string_view   callerOwnerKey,
                                       const std::string_view   targetLogicalPlugin,
                                       const Bridge::Visibility visibility) noexcept {
        const auto callerLogical =
                Plugin::Detail::logicalNameOf(callerOwnerKey.empty() ? std::string_view{"CloverCore"} : callerOwnerKey);
        if (callerLogical == "CloverCore" || callerLogical == targetLogicalPlugin) {
            return true;
        }
        return visibility == Bridge::Visibility::Public;
    }

    [[nodiscard]] bool ownerMatchesClearTarget(const std::string_view entryOwnerKey,
                                               const std::string_view clearKey) noexcept {
        if (clearKey.empty()) {
            return false;
        }
        if (entryOwnerKey == clearKey) {
            return true;
        }
        if (clearKey.find(Plugin::Detail::kSubUnitSeparator) == std::string_view::npos) {
            return Plugin::Detail::logicalNameOf(entryOwnerKey) == clearKey;
        }
        return false;
    }

    [[nodiscard]] auto validateEndpointName(const std::string_view name) -> Expected<void> {
        if (name.empty()) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                             "bridge endpoint name cannot be empty");
        }
        return {};
    }

    class RendererSinkSubscriber final : public Bridge::Detail::StreamSubscriberImpl {
    public:
        RendererSinkSubscriber(BridgeRuntime* runtime, Bridge::BridgeHandleId subId, std::string ownerKey) noexcept
            : mRuntime(runtime), mSubId(subId), mOwnerKey(std::move(ownerKey)) {}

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
            if (!alive() || mRuntime == nullptr || batch.empty()) {
                return;
            }
            mRuntime->dispatchRendererBatch(mSubId, batch);
        }

        void setSubId(const Bridge::BridgeHandleId id) noexcept {
            mSubId = id;
        }

    private:
        BridgeRuntime*         mRuntime{};
        Bridge::BridgeHandleId mSubId{Bridge::kInvalidBridgeHandleId};
        std::string            mOwnerKey;
        std::atomic<bool>      mAlive{true};
    };

} // namespace

class BridgeRuntime::StreamChannel final : public Bridge::Detail::StreamChannelBackend,
                                           public std::enable_shared_from_this<StreamChannel> {
public:
    struct SubscriberEntry {
        Bridge::BridgeHandleId              id{Bridge::kInvalidBridgeHandleId};
        Bridge::Detail::StreamSubscriberPtr subscriber;
    };

    using SubscriberList     = std::vector<SubscriberEntry>;
    using SubscriberSnapshot = std::shared_ptr<const SubscriberList>;

    StreamChannel(BridgeRuntime* runtime, std::string ownerKey, std::string name, const Bridge::StreamOptions& options)
        : mRuntime(runtime),
          mOwnerKey(std::move(ownerKey)),
          mName(std::move(name)),
          mOptions(sanitizeOptions(options)),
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

    void detachRuntime() noexcept {
        close();
        std::lock_guard subLock(mSubMutex);
        mRuntime     = nullptr;
        mSubscribers = std::make_shared<const SubscriberList>();
    }

    [[nodiscard]] auto pushItem(Bridge::Detail::StreamItemPtr item) -> Expected<void> override {
        if (!item) {
            return {};
        }
        if (mClosed.load(std::memory_order_acquire)) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::StreamClosed,
                                             "stream '" + mName + "' is closed");
        }

        {
            std::unique_lock lock(mQueueMutex);
            if (mClosed.load(std::memory_order_relaxed)) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::StreamClosed,
                                                 "stream '" + mName + "' is closed");
            }

            if (mOptions.overflow == Bridge::OverflowPolicy::CoalesceLatest) {
                if (!mQueue.empty()) {
                    mDroppedCount.fetch_add(mQueue.size(), std::memory_order_relaxed);
                    mQueue.clear();
                }
                mQueue.push_back(std::move(item));
            } else if (mQueue.size() < mOptions.capacity) {
                mQueue.push_back(std::move(item));
            } else {
                switch (mOptions.overflow) {
                case Bridge::OverflowPolicy::DropOldest:
                    mQueue.pop_front();
                    mDroppedCount.fetch_add(1, std::memory_order_relaxed);
                    mQueue.push_back(std::move(item));
                    break;

                case Bridge::OverflowPolicy::DropNewest:
                    mDroppedCount.fetch_add(1, std::memory_order_relaxed);
                    return {};

                case Bridge::OverflowPolicy::CoalesceLatest:
                    mQueue.clear();
                    mQueue.push_back(std::move(item));
                    break;

                case Bridge::OverflowPolicy::Block: {
                    if (mRuntime != nullptr && mRuntime->isOnJsThread()) {
                        mDroppedCount.fetch_add(1, std::memory_order_relaxed);
                        return Reflect::bridgeUnexpected(
                                Reflect::BridgeErrorCode::StreamFull,
                                "stream '" + mName +
                                        "' is full (OverflowPolicy::Block cannot block the JS main thread)");
                    }
                    mSpaceCv.wait(lock, [&] {
                        return mClosed.load(std::memory_order_relaxed) || mQueue.size() < mOptions.capacity;
                    });
                    if (mClosed.load(std::memory_order_relaxed)) {
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::StreamClosed,
                                                         "stream '" + mName + "' was closed while waiting");
                    }
                    mQueue.push_back(std::move(item));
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
        return mQueue.size();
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
                if (entry.subscriber && ownerMatchesClearTarget(entry.subscriber->ownerKey(), clearKey)) {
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

    [[nodiscard]] static auto sanitizeOptions(Bridge::StreamOptions opts) noexcept -> Bridge::StreamOptions {
        if (opts.capacity == 0) {
            opts.capacity = 1;
        }
        if (opts.maxBatchSize == 0) {
            opts.maxBatchSize = 1;
        }
        return opts;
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
            // state == Idle
            if (mDrainState.compare_exchange_weak(
                        state, DrainState::Signaled, std::memory_order_acq_rel, std::memory_order_acquire)) {
                scheduleDrain(*subs);
                return;
            }
        }
    }

    void scheduleDrain(const SubscriberList& subsHint) {
        BridgeRuntime* runtime;
        {
            std::lock_guard lock(mSubMutex);
            runtime = mRuntime;
        }
        if (runtime == nullptr) {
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
            if (runtime->postToJsThread([self] { self->drainLoop(); })) {
                return;
            }
        }
        if (!runtime->postToWorkerPool([self] { self->drainLoop(); })) {
            // Fallback inline if worker pool is shutting down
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
                    const std::size_t count = std::min(mQueue.size(), mOptions.maxBatchSize);
                    for (std::size_t i = 0; i < count; ++i) {
                        batch.push_back(std::move(mQueue.front()));
                        mQueue.pop_front();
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
            // Another push occurred during draining (state == Signaled) -> repeat loop
        }
    }

    void deliverBatch(const SubscriberList& subs, const std::span<const Bridge::Detail::StreamItemPtr> batch) {
        BridgeRuntime* runtime;
        {
            std::lock_guard lock(mSubMutex);
            runtime = mRuntime;
        }
        const bool onJsThread = runtime != nullptr && runtime->isOnJsThread();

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

        if (!deferredJsSubs.empty() && runtime != nullptr) {
            std::vector batchCopy(batch.begin(), batch.end());
            (void) runtime->postToJsThread([jsSubs = std::move(deferredJsSubs), items = std::move(batchCopy)] {
                for (const auto& sub: jsSubs) {
                    if (sub && sub->alive()) {
                        sub->onBatch(items);
                    }
                }
            });
        }
    }

    BridgeRuntime*        mRuntime{};
    std::string           mOwnerKey;
    std::string           mName;
    Bridge::StreamOptions mOptions;

    mutable std::mutex                        mQueueMutex;
    std::condition_variable                   mSpaceCv;
    std::deque<Bridge::Detail::StreamItemPtr> mQueue;
    std::atomic<bool>                         mClosed{false};
    std::atomic<std::uint64_t>                mDroppedCount{0};
    std::atomic<DrainState>                   mDrainState{DrainState::Idle};

    mutable std::mutex mSubMutex;
    SubscriberSnapshot mSubscribers;
};

auto BridgeRuntime::onLoad() -> Expected<void> {
    return {};
}

auto BridgeRuntime::onEnable() -> Expected<void> {
    startWorkerPool();
    return {};
}

auto BridgeRuntime::onDisable() -> Expected<void> {
    clearRendererStreamSink();
    clearJsThreadDispatcher();

    std::vector<Bridge::Detail::RpcEndpointPtr> endpoints;
    std::vector<std::shared_ptr<StreamChannel>> channels;
    {
        std::unique_lock lock(mMutex);
        for (auto& ns: mNamespaces | std::views::values) {
            for (auto& rpc: ns.rpcs | std::views::values) {
                if (rpc.endpoint) {
                    endpoints.push_back(std::move(rpc.endpoint));
                }
            }
            for (auto& ch: ns.streams | std::views::values) {
                if (ch) {
                    channels.push_back(std::move(ch));
                }
            }
        }
        mNamespaces.clear();
        mRpcById.clear();
        mStreamSubById.clear();
    }

    for (const auto& ep: endpoints) {
        ep->revoke();
    }
    for (const auto& ch: channels) {
        ch->detachRuntime();
    }

    stopWorkerPool();
    return {};
}

auto BridgeRuntime::onUnload() -> Expected<void> {
    return onDisable();
}

void BridgeRuntime::startWorkerPool() {
    std::lock_guard lifecycleLock(mWorkerLifecycleMutex);
    if (!mWorkerPool) {
        mWorkerPool = std::make_shared<WorkerPoolState>();
    }
    std::lock_guard poolLock(mWorkerPool->mutex);
    if (mWorkerPool->running) {
        return;
    }
    mWorkerPool->running = true;
    const unsigned hc    = std::thread::hardware_concurrency();
    const unsigned count = std::clamp(hc > 0 ? hc / 2 : 2u, 2u, 8u);
    mWorkers.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        mWorkers.emplace_back([pool = mWorkerPool] { workerLoop(pool); });
    }
}

void BridgeRuntime::stopWorkerPool() noexcept {
    std::shared_ptr<WorkerPoolState> pool;
    std::vector<std::thread>         workers;
    const bool                       shuttingDown = Utils::System::isProcessShuttingDown();
    {
        std::lock_guard lifecycleLock(mWorkerLifecycleMutex);
        pool    = mWorkerPool;
        workers = std::move(mWorkers);
        if (shuttingDown) {
            mWorkerPool = std::make_shared<WorkerPoolState>();
        }
    }
    if (!pool) {
        return;
    }

    if (shuttingDown) {
        if (std::unique_lock poolLock(pool->mutex, std::try_to_lock); poolLock.owns_lock()) {
            pool->running = false;
            pool->tasks.clear();
        }
        for (auto& worker: workers) {
            if (worker.joinable()) {
                worker.detach();
            }
        }
        return;
    }

    {
        std::lock_guard poolLock(pool->mutex);
        if (!pool->running && workers.empty()) {
            return;
        }
        pool->running = false;
    }
    pool->cv.notify_all();
    const auto selfId = std::this_thread::get_id();
    for (auto& worker: workers) {
        if (!worker.joinable()) {
            continue;
        }
        if (worker.get_id() == selfId) {
            worker.detach();
        } else {
            worker.join();
        }
    }
    std::lock_guard poolLock(pool->mutex);
    pool->tasks.clear();
}

void BridgeRuntime::workerLoop(std::shared_ptr<WorkerPoolState> pool) {
    if (!pool) {
        return;
    }
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock lock(pool->mutex);
            pool->cv.wait(lock, [&pool] { return !pool->running || !pool->tasks.empty(); });
            if (pool->tasks.empty()) {
                if (!pool->running) {
                    return;
                }
                continue;
            }
            task = std::move(pool->tasks.front());
            pool->tasks.pop_front();
        }
        try {
            if (task) {
                task();
            }
        } catch (const std::exception& ex) {
            bridgeLogger().error("Unhandled exception in BridgeRuntime worker task: {}", ex.what());
        } catch (...) {
            bridgeLogger().error("Unhandled unknown exception in BridgeRuntime worker task");
        }
    }
}

bool BridgeRuntime::postToWorkerPool(std::function<void()> task) {
    if (!task) {
        return false;
    }
    std::shared_ptr<WorkerPoolState> pool;
    {
        std::lock_guard lifecycleLock(mWorkerLifecycleMutex);
        pool = mWorkerPool;
    }
    if (!pool) {
        return false;
    }
    {
        std::lock_guard poolLock(pool->mutex);
        if (!pool->running) {
            return false;
        }
        pool->tasks.push_back(std::move(task));
    }
    pool->cv.notify_one();
    return true;
}

void BridgeRuntime::setJsThreadDispatcher(JsThreadPoster poster, IsOnJsThreadFn isOnJsThread) {
    std::unique_lock lock(mDispatcherMutex);
    mJsPoster     = std::move(poster);
    mIsOnJsThread = std::move(isOnJsThread);
}

void BridgeRuntime::clearJsThreadDispatcher() noexcept {
    std::unique_lock lock(mDispatcherMutex);
    mJsPoster     = {};
    mIsOnJsThread = {};
}

bool BridgeRuntime::postToJsThread(std::function<void()> task) const {
    JsThreadPoster poster;
    {
        std::shared_lock lock(mDispatcherMutex);
        poster = mJsPoster;
    }
    if (!poster) {
        return false;
    }
    return poster(std::move(task));
}

bool BridgeRuntime::isOnJsThread() const noexcept {
    IsOnJsThreadFn fn;
    {
        std::shared_lock lock(mDispatcherMutex);
        fn = mIsOnJsThread;
    }
    return fn ? fn() : false;
}

void BridgeRuntime::setRendererStreamSink(RendererStreamSink sink) {
    std::unique_lock lock(mDispatcherMutex);
    mRendererSink = std::move(sink);
}

void BridgeRuntime::clearRendererStreamSink() noexcept {
    std::unique_lock lock(mDispatcherMutex);
    mRendererSink = {};
}

void BridgeRuntime::dispatchRendererBatch(const Bridge::BridgeHandleId                         subId,
                                          const std::span<const Bridge::Detail::StreamItemPtr> batch) const {
    RendererStreamSink sink;
    {
        std::shared_lock lock(mDispatcherMutex);
        sink = mRendererSink;
    }
    if (sink) {
        sink(subId, batch);
    }
}

auto BridgeRuntime::exposeValue(const std::string_view       callerOwnerKey,
                                const std::string_view       name,
                                Reflect::BridgeValue         value,
                                const Bridge::ExposeOptions& options) -> Expected<void> {
    if (auto valid = validateEndpointName(name); !valid) {
        return valid;
    }
    const auto owner   = effectiveOwnerKey(callerOwnerKey);
    const auto logical = logicalPluginOf(owner);

    std::unique_lock lock(mMutex);
    auto&            ns = mNamespaces[logical];
    if (!options.overwrite && ns.exposed.contains(name)) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointAlreadyExists,
                                         "exposed value '" + std::string(name) + "' already exists in plugin '" +
                                                 logical + "'");
    }
    ns.exposed.insert_or_assign(std::string(name),
                                ExposedEntry{
                                        .ownerKey   = owner,
                                        .visibility = options.visibility,
                                        .value      = std::move(value),
                                });
    return {};
}

bool BridgeRuntime::unexposeValue(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    const auto logical = logicalPluginOf(effectiveOwnerKey(callerOwnerKey));

    std::unique_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(logical);
    if (nsIt == mNamespaces.end()) {
        return false;
    }
    const auto it = nsIt->second.exposed.find(name);
    if (it == nsIt->second.exposed.end()) {
        return false;
    }
    nsIt->second.exposed.erase(it);
    return true;
}

bool BridgeRuntime::hasValue(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name) const noexcept {
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return false;
    }
    const auto it = nsIt->second.exposed.find(name);
    if (it == nsIt->second.exposed.end()) {
        return false;
    }
    return canCallerAccess(callerOwnerKey, targetLogical, it->second.visibility);
}

auto BridgeRuntime::getValue(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name) const -> Expected<Reflect::BridgeValue> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "exposed value '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    const auto it = nsIt->second.exposed.find(name);
    if (it == nsIt->second.exposed.end()) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "exposed value '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    if (!canCallerAccess(callerOwnerKey, targetLogical, it->second.visibility)) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "exposed value '" + std::string(name) + "' in plugin '" + targetLogical +
                                                 "' is private");
    }
    return it->second.value;
}

auto BridgeRuntime::registerRpc(const std::string_view         callerOwnerKey,
                                const std::string_view         name,
                                Bridge::Detail::RpcEndpointPtr endpoint) -> Expected<Bridge::BridgeHandleId> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    if (!endpoint) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument, "RPC endpoint is null");
    }

    const auto owner   = effectiveOwnerKey(callerOwnerKey);
    const auto logical = logicalPluginOf(owner);
    const auto id      = mNextHandleId.fetch_add(1, std::memory_order_relaxed);

    Bridge::Detail::RpcEndpointPtr displaced;
    {
        std::unique_lock lock(mMutex);
        auto&            ns = mNamespaces[logical];
        if (const auto existingIt = ns.rpcs.find(name); existingIt != ns.rpcs.end()) {
            if (!endpoint->options().overwrite) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointAlreadyExists,
                                                 "RPC endpoint '" + std::string(name) + "' already exists in plugin '" +
                                                         logical + "'");
            }
            mRpcById.erase(existingIt->second.id);
            displaced = std::move(existingIt->second.endpoint);
            ns.rpcs.erase(existingIt);
        }

        ns.rpcs.emplace(std::string(name),
                        RpcEntry{
                                .id       = id,
                                .ownerKey = owner,
                                .endpoint = std::move(endpoint),
                        });
        mRpcById.emplace(id, RpcIdIndexEntry{.logicalPlugin = logical, .name = std::string(name)});
    }

    if (displaced) {
        displaced->revoke();
    }
    return id;
}

bool BridgeRuntime::unregisterRpcById(const Bridge::BridgeHandleId id) noexcept {
    if (id == Bridge::kInvalidBridgeHandleId) {
        return false;
    }
    Bridge::Detail::RpcEndpointPtr removed;
    {
        std::unique_lock lock(mMutex);
        const auto       idxIt = mRpcById.find(id);
        if (idxIt == mRpcById.end()) {
            return false;
        }
        if (const auto nsIt = mNamespaces.find(idxIt->second.logicalPlugin); nsIt != mNamespaces.end()) {
            if (const auto epIt = nsIt->second.rpcs.find(idxIt->second.name);
                epIt != nsIt->second.rpcs.end() && epIt->second.id == id) {
                removed = std::move(epIt->second.endpoint);
                nsIt->second.rpcs.erase(epIt);
            }
        }
        mRpcById.erase(idxIt);
    }
    if (removed) {
        removed->revoke();
        return true;
    }
    return false;
}

bool BridgeRuntime::unregisterRpcByName(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    const auto logical = logicalPluginOf(effectiveOwnerKey(callerOwnerKey));

    Bridge::Detail::RpcEndpointPtr removed;
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(logical);
        if (nsIt == mNamespaces.end()) {
            return false;
        }
        const auto epIt = nsIt->second.rpcs.find(name);
        if (epIt == nsIt->second.rpcs.end()) {
            return false;
        }
        mRpcById.erase(epIt->second.id);
        removed = std::move(epIt->second.endpoint);
        nsIt->second.rpcs.erase(epIt);
    }
    if (removed) {
        removed->revoke();
    }
    return true;
}

auto BridgeRuntime::lookupRpcSchema(const std::string_view callerOwnerKey,
                                    const std::string_view targetPlugin,
                                    const std::string_view name,
                                    bool* const outNeedsSnapshot) const noexcept -> const Reflect::CallableSchema* {
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = false;
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return nullptr;
    }
    const auto epIt = nsIt->second.rpcs.find(name);
    if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
        return nullptr;
    }
    if (!canCallerAccess(callerOwnerKey, targetLogical, epIt->second.endpoint->options().visibility)) {
        return nullptr;
    }
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = epIt->second.endpoint->options().execution == Bridge::ExecutionPolicy::WorkerPool;
    }
    return epIt->second.endpoint->callableSchema();
}

auto BridgeRuntime::lookupRendererRpcSchema(const std::string_view targetPlugin,
                                            const std::string_view name,
                                            bool* const            outNeedsSnapshot) const noexcept
        -> const Reflect::CallableSchema* {
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = false;
    }
    const auto targetLogical = logicalPluginOf(targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return nullptr;
    }
    const auto epIt = nsIt->second.rpcs.find(name);
    if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
        return nullptr;
    }
    if (epIt->second.endpoint->options().exposure != Bridge::Exposure::Renderer) {
        return nullptr;
    }
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = epIt->second.endpoint->options().execution == Bridge::ExecutionPolicy::WorkerPool;
    }
    return epIt->second.endpoint->callableSchema();
}

auto BridgeRuntime::callRpcSync(const std::string_view                      callerOwnerKey,
                                const std::string_view                      targetPlugin,
                                const std::string_view                      name,
                                const std::span<const Reflect::BridgeValue> args,
                                Reflect::BorrowLease* const activeLease) -> Expected<Reflect::BridgeValue> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    Bridge::Detail::RpcEndpointPtr endpoint;
    {
        std::shared_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        const auto epIt = nsIt->second.rpcs.find(name);
        if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        if (!canCallerAccess(callerOwnerKey, targetLogical, epIt->second.endpoint->options().visibility)) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "RPC endpoint '" + std::string(name) + "' in plugin '" + targetLogical +
                                                     "' is private");
        }
        endpoint = epIt->second.endpoint;
    }

    if (endpoint->options().execution == Bridge::ExecutionPolicy::JsThread) {
        IsOnJsThreadFn checkFn;
        {
            std::shared_lock lock(mDispatcherMutex);
            checkFn = mIsOnJsThread;
        }
        if (checkFn && !checkFn()) {
            return Reflect::bridgeUnexpected(
                    Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                    "RPC endpoint '" + std::string(name) +
                            "' requires JS thread execution; use callAsync() from background threads");
        }
    }

    return endpoint->invokeSync(args, activeLease);
}

auto BridgeRuntime::callRpcAsync(const std::string_view            callerOwnerKey,
                                 const std::string_view            targetPlugin,
                                 const std::string_view            name,
                                 std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
    auto outState = Reflect::BridgeAsyncState::create();
    if (auto valid = validateEndpointName(name); !valid) {
        outState->reject(std::move(valid).error());
        return outState;
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    Bridge::Detail::RpcEndpointPtr endpoint;
    {
        std::shared_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        const auto epIt = nsIt->second.rpcs.find(name);
        if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        if (!canCallerAccess(callerOwnerKey, targetLogical, epIt->second.endpoint->options().visibility)) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PermissionDenied,
                                                  "RPC endpoint '" + std::string(name) + "' in plugin '" +
                                                          targetLogical + "' is private"));
            return outState;
        }
        endpoint = epIt->second.endpoint;
    }

    const auto exec = endpoint->options().execution;
    if (exec == Bridge::ExecutionPolicy::WorkerPool) {
        auto runWorker = [endpoint, movedArgs = std::move(args), outState]() mutable {
            const auto inner = endpoint->invokeAsync(std::move(movedArgs));
            if (!inner) {
                outState->resolve(Reflect::BridgeValue{nullptr});
                return;
            }
            inner->then([outState](const Expected<Reflect::BridgeValue>& res) { outState->settle(res); });
        };
        if (!postToWorkerPool(std::move(runWorker))) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PluginUnloading,
                                                  "BridgeRuntime worker pool is not running"));
        }
        return outState;
    }

    if (exec == Bridge::ExecutionPolicy::JsThread && !isOnJsThread()) {
        auto runJs = [endpoint, movedArgs = std::move(args), outState]() mutable {
            const auto inner = endpoint->invokeAsync(std::move(movedArgs));
            if (!inner) {
                outState->resolve(Reflect::BridgeValue{nullptr});
                return;
            }
            inner->then([outState](const Expected<Reflect::BridgeValue>& res) { outState->settle(res); });
        };
        if (!postToJsThread(std::move(runJs))) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                  "JavaScript main thread is not available"));
        }
        return outState;
    }

    return endpoint->invokeAsync(std::move(args));
}

auto BridgeRuntime::callRpcWire(const std::string_view              callerOwnerKey,
                                const std::string_view              targetPlugin,
                                const std::string_view              name,
                                const std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    Bridge::Detail::RpcEndpointPtr endpoint;
    {
        std::shared_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        const auto epIt = nsIt->second.rpcs.find(name);
        if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        if (!canCallerAccess(callerOwnerKey, targetLogical, epIt->second.endpoint->options().visibility)) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "RPC endpoint '" + std::string(name) + "' in plugin '" + targetLogical +
                                                     "' is private");
        }
        endpoint = epIt->second.endpoint;
    }

    return endpoint->invokeWire(requestFrame);
}

auto BridgeRuntime::callRpcWireAsync(const std::string_view              callerOwnerKey,
                                     const std::string_view              targetPlugin,
                                     const std::string_view              name,
                                     const std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
    auto outState = Reflect::BridgeAsyncState::create();
    if (auto valid = validateEndpointName(name); !valid) {
        outState->reject(std::move(valid).error());
        return outState;
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    Bridge::Detail::RpcEndpointPtr endpoint;
    {
        std::shared_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        const auto epIt = nsIt->second.rpcs.find(name);
        if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        if (!canCallerAccess(callerOwnerKey, targetLogical, epIt->second.endpoint->options().visibility)) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PermissionDenied,
                                                  "RPC endpoint '" + std::string(name) + "' in plugin '" +
                                                          targetLogical + "' is private"));
            return outState;
        }
        endpoint = epIt->second.endpoint;
    }

    std::vector ownedFrame(requestFrame.begin(), requestFrame.end());
    if (endpoint->options().execution == Bridge::ExecutionPolicy::WorkerPool) {
        auto runWorker = [endpoint, frame = std::move(ownedFrame), outState]() mutable {
            const auto inner = endpoint->invokeWireAsync(std::move(frame));
            if (!inner) {
                outState->resolve(Reflect::BridgeValue{nullptr});
                return;
            }
            inner->then([outState](const Expected<Reflect::BridgeValue>& res) { outState->settle(res); });
        };
        if (!postToWorkerPool(std::move(runWorker))) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PluginUnloading,
                                                  "BridgeRuntime worker pool is not running"));
        }
        return outState;
    }

    return endpoint->invokeWireAsync(std::move(ownedFrame));
}

auto BridgeRuntime::createStream(const std::string_view       callerOwnerKey,
                                 const std::string_view       name,
                                 const Bridge::StreamOptions& options)
        -> Expected<Bridge::Detail::StreamChannelBackendPtr> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    const auto owner   = effectiveOwnerKey(callerOwnerKey);
    const auto logical = logicalPluginOf(owner);

    auto                           channel = std::make_shared<StreamChannel>(this, owner, std::string(name), options);
    std::shared_ptr<StreamChannel> displaced;
    {
        std::unique_lock lock(mMutex);
        auto&            ns = mNamespaces[logical];
        if (const auto existingIt = ns.streams.find(name); existingIt != ns.streams.end()) {
            if (!options.overwrite) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointAlreadyExists,
                                                 "stream '" + std::string(name) + "' already exists in plugin '" +
                                                         logical + "'");
            }
            displaced = std::move(existingIt->second);
            ns.streams.erase(existingIt);
        }
        ns.streams.emplace(std::string(name), channel);
    }

    if (displaced) {
        displaced->detachRuntime();
    }
    return channel;
}

auto BridgeRuntime::openStream(const std::string_view callerOwnerKey,
                               const std::string_view targetPlugin,
                               const std::string_view name) const -> Expected<Bridge::Detail::StreamChannelBackendPtr> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "stream '" + std::string(name) + "' not found in plugin '" + targetLogical +
                                                 "'");
    }
    const auto stIt = nsIt->second.streams.find(name);
    if (stIt == nsIt->second.streams.end() || !stIt->second) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "stream '" + std::string(name) + "' not found in plugin '" + targetLogical +
                                                 "'");
    }
    if (!canCallerAccess(callerOwnerKey, targetLogical, stIt->second->options().visibility)) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "stream '" + std::string(name) + "' in plugin '" + targetLogical +
                                                 "' is private");
    }
    return stIt->second;
}

bool BridgeRuntime::closeStreamByName(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    const auto logical = logicalPluginOf(effectiveOwnerKey(callerOwnerKey));

    std::shared_ptr<StreamChannel> channel;
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(logical);
        if (nsIt == mNamespaces.end()) {
            return false;
        }
        const auto stIt = nsIt->second.streams.find(name);
        if (stIt == nsIt->second.streams.end()) {
            return false;
        }
        channel = std::move(stIt->second);
        nsIt->second.streams.erase(stIt);
    }
    if (channel) {
        channel->close();
        return true;
    }
    return false;
}

auto BridgeRuntime::subscribeStream(const std::string_view              callerOwnerKey,
                                    const std::string_view              targetPlugin,
                                    const std::string_view              name,
                                    Bridge::Detail::StreamSubscriberPtr subscriber)
        -> Expected<Bridge::BridgeHandleId> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    if (!subscriber) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument, "stream subscriber is null");
    }
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_ptr<StreamChannel> channel;
    const auto                     subId = mNextHandleId.fetch_add(1, std::memory_order_relaxed);
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        const auto stIt = nsIt->second.streams.find(name);
        if (stIt == nsIt->second.streams.end() || !stIt->second) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        if (!canCallerAccess(callerOwnerKey, targetLogical, stIt->second->options().visibility)) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "stream '" + std::string(name) + "' in plugin '" + targetLogical +
                                                     "' is private");
        }
        channel = stIt->second;
        mStreamSubById.emplace(subId, StreamSubIndexEntry{.channel = channel});
    }

    channel->addSubscriber(subId, std::move(subscriber));
    return subId;
}

bool BridgeRuntime::unsubscribeStream(const Bridge::BridgeHandleId id) noexcept {
    if (id == Bridge::kInvalidBridgeHandleId) {
        return false;
    }
    std::shared_ptr<StreamChannel> channel;
    {
        std::unique_lock lock(mMutex);
        const auto       it = mStreamSubById.find(id);
        if (it == mStreamSubById.end()) {
            return false;
        }
        channel = it->second.channel.lock();
        mStreamSubById.erase(it);
    }
    return channel ? channel->removeSubscriber(id) : true;
}

auto BridgeRuntime::openSharedMemory(const std::string_view             callerOwnerKey,
                                     const std::string_view             targetPlugin,
                                     const std::string_view             name,
                                     const std::size_t                  byteLength,
                                     const Bridge::SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer> {
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    const auto owner         = effectiveOwnerKey(callerOwnerKey);
    const auto callerLogical = logicalPluginOf(owner);
    const auto targetLogical = resolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    {
        std::shared_lock lock(mMutex);
        if (const auto nsIt = mNamespaces.find(targetLogical); nsIt != mNamespaces.end()) {
            if (const auto shmIt = nsIt->second.sharedMemories.find(name); shmIt != nsIt->second.sharedMemories.end()) {
                if (!canCallerAccess(callerOwnerKey, targetLogical, shmIt->second.visibility)) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                                     "shared memory '" + std::string(name) + "' in plugin '" +
                                                             targetLogical + "' is private");
                }
                if (byteLength != 0 && shmIt->second.buffer.size() != byteLength) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                                     "shared memory '" + std::string(name) +
                                                             "' already exists with size " +
                                                             std::to_string(shmIt->second.buffer.size()) +
                                                             " (requested " + std::to_string(byteLength) + ")");
                }
                return shmIt->second.buffer;
            }
        }
    }

    if (!options.create) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "shared memory '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    if (callerLogical != "CloverCore" && callerLogical != targetLogical) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "plugin '" + callerLogical + "' cannot create shared memory inside peer '" +
                                                 targetLogical + "'");
    }

    auto allocated = Reflect::ByteBuffer::allocateShared(byteLength);
    if (byteLength > 0 && !allocated.valid()) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                         "failed to allocate shared memory '" + std::string(name) + "'");
    }

    std::unique_lock lock(mMutex);
    auto&            ns = mNamespaces[targetLogical];
    if (const auto raceIt = ns.sharedMemories.find(name); raceIt != ns.sharedMemories.end()) {
        if (byteLength != 0 && raceIt->second.buffer.size() != byteLength) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                             "shared memory '" + std::string(name) + "' size mismatch");
        }
        return raceIt->second.buffer;
    }

    ns.sharedMemories.emplace(std::string(name),
                              SharedMemoryEntry{
                                      .ownerKey   = owner,
                                      .visibility = options.visibility,
                                      .buffer     = allocated,
                              });
    return allocated;
}

bool BridgeRuntime::closeSharedMemory(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    const auto logical = logicalPluginOf(effectiveOwnerKey(callerOwnerKey));

    std::unique_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(logical);
    if (nsIt == mNamespaces.end()) {
        return false;
    }
    const auto it = nsIt->second.sharedMemories.find(name);
    if (it == nsIt->second.sharedMemories.end()) {
        return false;
    }
    nsIt->second.sharedMemories.erase(it);
    return true;
}

auto BridgeRuntime::invokeFromRenderer(const std::string_view            targetPlugin,
                                       const std::string_view            name,
                                       std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
    auto outState = Reflect::BridgeAsyncState::create();
    if (targetPlugin.empty()) {
        outState->reject(
                Reflect::bridgeError(Reflect::BridgeErrorCode::InvalidArgument, "target plugin name cannot be empty"));
        return outState;
    }
    if (auto valid = validateEndpointName(name); !valid) {
        outState->reject(std::move(valid).error());
        return outState;
    }
    const auto targetLogical = logicalPluginOf(targetPlugin);

    Bridge::Detail::RpcEndpointPtr endpoint;
    {
        std::shared_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        const auto epIt = nsIt->second.rpcs.find(name);
        if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        if (epIt->second.endpoint->options().exposure != Bridge::Exposure::Renderer) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PermissionDenied,
                                                  "RPC endpoint '" + std::string(name) + "' in plugin '" +
                                                          targetLogical +
                                                          "' is not exposed to Renderer (set Exposure::Renderer)"));
            return outState;
        }
        endpoint = epIt->second.endpoint;
    }

    if (endpoint->options().execution == Bridge::ExecutionPolicy::WorkerPool) {
        auto runWorker = [endpoint, movedArgs = std::move(args), outState]() mutable {
            const auto inner = endpoint->invokeAsync(std::move(movedArgs));
            if (!inner) {
                outState->resolve(Reflect::BridgeValue{nullptr});
                return;
            }
            inner->then([outState](const Expected<Reflect::BridgeValue>& res) { outState->settle(res); });
        };
        if (!postToWorkerPool(std::move(runWorker))) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PluginUnloading,
                                                  "BridgeRuntime worker pool is not running"));
        }
        return outState;
    }

    return endpoint->invokeAsync(std::move(args));
}

auto BridgeRuntime::invokeWireFromRenderer(const std::string_view    targetPlugin,
                                           const std::string_view    name,
                                           std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
    auto outState = Reflect::BridgeAsyncState::create();
    if (targetPlugin.empty()) {
        outState->reject(
                Reflect::bridgeError(Reflect::BridgeErrorCode::InvalidArgument, "target plugin name cannot be empty"));
        return outState;
    }
    if (auto valid = validateEndpointName(name); !valid) {
        outState->reject(std::move(valid).error());
        return outState;
    }
    const auto targetLogical = logicalPluginOf(targetPlugin);

    Bridge::Detail::RpcEndpointPtr endpoint;
    {
        std::shared_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        const auto epIt = nsIt->second.rpcs.find(name);
        if (epIt == nsIt->second.rpcs.end() || !epIt->second.endpoint) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::EndpointNotFound,
                                                  "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                          targetLogical + "'"));
            return outState;
        }
        if (epIt->second.endpoint->options().exposure != Bridge::Exposure::Renderer) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PermissionDenied,
                                                  "RPC endpoint '" + std::string(name) + "' in plugin '" +
                                                          targetLogical +
                                                          "' is not exposed to Renderer (set Exposure::Renderer)"));
            return outState;
        }
        endpoint = epIt->second.endpoint;
    }

    if (endpoint->options().execution == Bridge::ExecutionPolicy::WorkerPool) {
        auto runWorker = [endpoint, frame = std::move(requestFrame), outState]() mutable {
            const auto inner = endpoint->invokeWireAsync(std::move(frame));
            if (!inner) {
                outState->resolve(Reflect::BridgeValue{nullptr});
                return;
            }
            inner->then([outState](const Expected<Reflect::BridgeValue>& res) { outState->settle(res); });
        };
        if (!postToWorkerPool(std::move(runWorker))) {
            outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::PluginUnloading,
                                                  "BridgeRuntime worker pool is not running"));
        }
        return outState;
    }

    return endpoint->invokeWireAsync(std::move(requestFrame));
}

auto BridgeRuntime::subscribeFromRenderer(const std::string_view targetPlugin, const std::string_view name)
        -> Expected<Bridge::BridgeHandleId> {
    if (targetPlugin.empty()) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                         "target plugin name cannot be empty");
    }
    if (auto valid = validateEndpointName(name); !valid) {
        return unexpected(std::move(valid).error());
    }
    const auto targetLogical = logicalPluginOf(targetPlugin);

    std::shared_ptr<StreamChannel> channel;
    const auto                     subId = mNextHandleId.fetch_add(1, std::memory_order_relaxed);
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(targetLogical);
        if (nsIt == mNamespaces.end()) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        const auto stIt = nsIt->second.streams.find(name);
        if (stIt == nsIt->second.streams.end() || !stIt->second) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                             "stream '" + std::string(name) + "' not found in plugin '" +
                                                     targetLogical + "'");
        }
        if (stIt->second->options().exposure != Bridge::Exposure::Renderer) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                             "stream '" + std::string(name) + "' in plugin '" + targetLogical +
                                                     "' is not exposed to Renderer (set Exposure::Renderer)");
        }
        channel = stIt->second;
        mStreamSubById.emplace(subId, StreamSubIndexEntry{.channel = channel});
    }

    auto sub = std::make_shared<RendererSinkSubscriber>(this, subId, targetLogical);
    channel->addSubscriber(subId, std::move(sub));
    return subId;
}

bool BridgeRuntime::unsubscribeFromRenderer(const Bridge::BridgeHandleId id) noexcept {
    return unsubscribeStream(id);
}

auto BridgeRuntime::clearPlugin(const std::string_view ownerKey) -> Expected<void> {
    if (ownerKey.empty()) {
        return {};
    }

    std::vector<Bridge::Detail::RpcEndpointPtr> removedRpcs;
    std::vector<std::shared_ptr<StreamChannel>> removedStreams;
    std::vector<std::shared_ptr<StreamChannel>> survivingStreams;

    {
        std::unique_lock lock(mMutex);
        for (auto nsIt = mNamespaces.begin(); nsIt != mNamespaces.end();) {
            auto& [exposed, rpcs, streams, sharedMemories] = nsIt->second;

            std::erase_if(exposed,
                          [&](const auto& kv) { return ownerMatchesClearTarget(kv.second.ownerKey, ownerKey); });

            for (auto rpIt = rpcs.begin(); rpIt != rpcs.end();) {
                if (ownerMatchesClearTarget(rpIt->second.ownerKey, ownerKey)) {
                    mRpcById.erase(rpIt->second.id);
                    if (rpIt->second.endpoint) {
                        removedRpcs.push_back(std::move(rpIt->second.endpoint));
                    }
                    rpIt = rpcs.erase(rpIt);
                } else {
                    ++rpIt;
                }
            }

            for (auto stIt = streams.begin(); stIt != streams.end();) {
                if (stIt->second && ownerMatchesClearTarget(stIt->second->ownerKey(), ownerKey)) {
                    removedStreams.push_back(std::move(stIt->second));
                    stIt = streams.erase(stIt);
                } else {
                    if (stIt->second) {
                        survivingStreams.push_back(stIt->second);
                    }
                    ++stIt;
                }
            }

            std::erase_if(sharedMemories,
                          [&](const auto& kv) { return ownerMatchesClearTarget(kv.second.ownerKey, ownerKey); });

            if (exposed.empty() && rpcs.empty() && streams.empty() && sharedMemories.empty()) {
                nsIt = mNamespaces.erase(nsIt);
            } else {
                ++nsIt;
            }
        }
    }

    for (const auto& ep: removedRpcs) {
        ep->revoke();
    }
    for (const auto& ch: removedStreams) {
        ch->detachRuntime();
    }

    std::vector<Bridge::BridgeHandleId> purgedSubIds;
    for (const auto& ch: survivingStreams) {
        auto ids = ch->removeSubscribersOwnedBy(ownerKey);
        purgedSubIds.insert(purgedSubIds.end(), ids.begin(), ids.end());
    }

    if (!purgedSubIds.empty()) {
        std::unique_lock lock(mMutex);
        for (const auto id: purgedSubIds) {
            mStreamSubById.erase(id);
        }
    }

    return {};
}

auto BridgeRuntime::inspect() const -> std::vector<InspectPluginNamespace> {
    std::shared_lock                    lock(mMutex);
    std::vector<InspectPluginNamespace> out;
    out.reserve(mNamespaces.size());
    for (const auto& [plugin, ns]: mNamespaces) {
        InspectPluginNamespace item;
        item.plugin = plugin;
        item.exposed.reserve(ns.exposed.size());
        for (const auto& [name, entry]: ns.exposed) {
            item.exposed.push_back(InspectExposed{
                    .name       = name,
                    .ownerKey   = entry.ownerKey,
                    .visibility = entry.visibility,
            });
        }
        item.rpcs.reserve(ns.rpcs.size());
        for (const auto& [name, entry]: ns.rpcs) {
            Bridge::HandleOptions opts{};
            bool                  wire = false;
            if (entry.endpoint) {
                opts = entry.endpoint->options();
                wire = entry.endpoint->supportsWire();
            }
            item.rpcs.push_back(InspectRpc{
                    .name         = name,
                    .ownerKey     = entry.ownerKey,
                    .visibility   = opts.visibility,
                    .exposure     = opts.exposure,
                    .execution    = opts.execution,
                    .supportsWire = wire,
            });
        }
        item.streams.reserve(ns.streams.size());
        for (const auto& [name, ch]: ns.streams) {
            if (!ch) {
                continue;
            }
            const auto& opts = ch->options();
            item.streams.push_back(InspectStream{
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
        item.sharedMemories.reserve(ns.sharedMemories.size());
        for (const auto& [name, entry]: ns.sharedMemories) {
            item.sharedMemories.push_back(InspectSharedMemory{
                    .name       = name,
                    .ownerKey   = entry.ownerKey,
                    .visibility = entry.visibility,
                    .byteLength = entry.buffer.size(),
            });
        }
        out.push_back(std::move(item));
    }
    return out;
}

auto BridgeRuntime::waitPluginIdle(const std::string_view ownerKey) -> Expected<void> {
    if (ownerKey.empty()) {
        return {};
    }
    if (auto eventIdle = CloverNT::Event::EventBus::waitPluginIdle(ownerKey); !eventIdle) {
        if (eventIdle.error().category != ErrorCategory::Module) {
            return unexpected(ErrorCategory::Bridge, CommonErrorCode::OperationFailed, eventIdle.error().message);
        }
        const auto activity = Reflect::acquirePluginActivity(ownerKey);
        if (!Utils::System::isProcessShuttingDown() && activity && !activity->waitIdleFor(5000)) {
            return unexpected(ErrorCategory::Bridge,
                              CommonErrorCode::OperationFailed,
                              "timed out waiting for active Bridge callbacks of plugin '" + std::string(ownerKey) +
                                      "' to finish");
        }
    }
    Reflect::Detail::revokePluginBufferBlocks(ownerKey);
    return {};
}

} // namespace CloverNT::Core::Modules

namespace CloverNT::Bridge {

namespace {

    [[nodiscard]] auto requireBridgeRuntime() -> Expected<Core::Modules::ModuleRef<Core::Modules::BridgeRuntime>> {
        return Core::Modules::Manager::getInstance().requireModule<Core::Modules::BridgeRuntime>();
    }

} // namespace

void ScopedHandle::reset() noexcept {
    if (mId == kInvalidBridgeHandleId || mKind == ScopedHandleKind::None) {
        mId   = kInvalidBridgeHandleId;
        mKind = ScopedHandleKind::None;
        return;
    }
    const auto id = std::exchange(mId, kInvalidBridgeHandleId);
    if (const auto kind = std::exchange(mKind, ScopedHandleKind::None); kind == ScopedHandleKind::RpcHandler) {
        (void) Detail::unregisterRpcByIdImpl(id);
    } else if (kind == ScopedHandleKind::StreamSubscription) {
        (void) Detail::unsubscribeStreamImpl(id);
    }
}

namespace Detail {

    auto exposeValueImpl(const std::string_view callerOwnerKey,
                         const std::string_view name,
                         Reflect::BridgeValue   value,
                         const ExposeOptions&   options) -> Expected<void> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().exposeValue(callerOwnerKey, name, std::move(value), options);
    }

    bool unexposeValueImpl(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
        const auto runtime = requireBridgeRuntime();
        return runtime && runtime->get().unexposeValue(callerOwnerKey, name);
    }

    bool hasValueImpl(const std::string_view callerOwnerKey,
                      const std::string_view targetPlugin,
                      const std::string_view name) noexcept {
        const auto runtime = requireBridgeRuntime();
        return runtime && runtime->get().hasValue(callerOwnerKey, targetPlugin, name);
    }

    auto getValueImpl(const std::string_view callerOwnerKey,
                      const std::string_view targetPlugin,
                      const std::string_view name) -> Expected<Reflect::BridgeValue> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().getValue(callerOwnerKey, targetPlugin, name);
    }

    auto registerRpcImpl(const std::string_view callerOwnerKey, const std::string_view name, RpcEndpointPtr endpoint)
            -> Expected<BridgeHandleId> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().registerRpc(callerOwnerKey, name, std::move(endpoint));
    }

    bool unregisterRpcByIdImpl(const BridgeHandleId id) noexcept {
        const auto runtime = requireBridgeRuntime();
        return runtime && runtime->get().unregisterRpcById(id);
    }

    bool unregisterRpcByNameImpl(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
        const auto runtime = requireBridgeRuntime();
        return runtime && runtime->get().unregisterRpcByName(callerOwnerKey, name);
    }

    auto lookupRpcSchemaImpl(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name,
                             bool* const            outNeedsSnapshot) noexcept -> const Reflect::CallableSchema* {
        const auto runtime = requireBridgeRuntime();
        if (!runtime) {
            if (outNeedsSnapshot != nullptr) {
                *outNeedsSnapshot = false;
            }
            return nullptr;
        }
        return runtime->get().lookupRpcSchema(callerOwnerKey, targetPlugin, name, outNeedsSnapshot);
    }

    auto callRpcSyncImpl(const std::string_view                      callerOwnerKey,
                         const std::string_view                      targetPlugin,
                         const std::string_view                      name,
                         const std::span<const Reflect::BridgeValue> args,
                         Reflect::BorrowLease* const                 activeLease) -> Expected<Reflect::BridgeValue> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().callRpcSync(callerOwnerKey, targetPlugin, name, args, activeLease);
    }

    auto callRpcAsyncImpl(const std::string_view            callerOwnerKey,
                          const std::string_view            targetPlugin,
                          const std::string_view            name,
                          std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            auto state = Reflect::BridgeAsyncState::create();
            state->reject(runtime.error());
            return state;
        }
        return runtime->get().callRpcAsync(callerOwnerKey, targetPlugin, name, std::move(args));
    }

    auto callRpcWireImpl(const std::string_view              callerOwnerKey,
                         const std::string_view              targetPlugin,
                         const std::string_view              name,
                         const std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().callRpcWire(callerOwnerKey, targetPlugin, name, requestFrame);
    }

    auto callRpcWireAsyncImpl(const std::string_view              callerOwnerKey,
                              const std::string_view              targetPlugin,
                              const std::string_view              name,
                              const std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            auto state = Reflect::BridgeAsyncState::create();
            state->reject(runtime.error());
            return state;
        }
        return runtime->get().callRpcWireAsync(callerOwnerKey, targetPlugin, name, requestFrame);
    }

    auto createStreamImpl(const std::string_view callerOwnerKey,
                          const std::string_view name,
                          const StreamOptions&   options) -> Expected<StreamChannelBackendPtr> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().createStream(callerOwnerKey, name, options);
    }

    auto openStreamImpl(const std::string_view callerOwnerKey,
                        const std::string_view targetPlugin,
                        const std::string_view name) -> Expected<StreamChannelBackendPtr> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().openStream(callerOwnerKey, targetPlugin, name);
    }

    auto subscribeStreamImpl(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name,
                             StreamSubscriberPtr    subscriber) -> Expected<BridgeHandleId> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().subscribeStream(callerOwnerKey, targetPlugin, name, std::move(subscriber));
    }

    bool unsubscribeStreamImpl(const BridgeHandleId id) noexcept {
        const auto runtime = requireBridgeRuntime();
        return runtime && runtime->get().unsubscribeStream(id);
    }

    auto openSharedMemoryImpl(const std::string_view     callerOwnerKey,
                              const std::string_view     targetPlugin,
                              const std::string_view     name,
                              const std::size_t          byteLength,
                              const SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer> {
        auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return unexpected(runtime.error());
        }
        return runtime->get().openSharedMemory(callerOwnerKey, targetPlugin, name, byteLength, options);
    }

    bool closeSharedMemoryImpl(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
        const auto runtime = requireBridgeRuntime();
        return runtime && runtime->get().closeSharedMemory(callerOwnerKey, name);
    }

    auto clearPluginImpl(const std::string_view ownerKey) -> Expected<void> {
        const auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return {};
        }
        return runtime->get().clearPlugin(ownerKey);
    }

    auto waitPluginIdleImpl(const std::string_view ownerKey) -> Expected<void> {
        const auto runtime = requireBridgeRuntime();
        if (!runtime) {
            return {};
        }
        return runtime->get().waitPluginIdle(ownerKey);
    }

} // namespace Detail

} // namespace CloverNT::Bridge
