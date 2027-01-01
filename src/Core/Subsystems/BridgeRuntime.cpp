#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

BridgeRuntime::BridgeRuntime() : mNativeIpcServer(std::make_unique<BridgeIpc::NativeBridgeServer>(this)) {}

BridgeRuntime::~BridgeRuntime() {
    stopNativeIpcServer();
}

auto BridgeRuntime::onLoad() -> Expected<void> {
    return {};
}

auto BridgeRuntime::onEnable() -> Expected<void> {
    mWorkerPool.start();
#if !defined(CloverNT_HEADLESS_MODE)
    if (auto res = startNativeIpcServer(); !res) {
        CoreLogger().warn("[BridgeRuntime] NativeBridge IPC failed to start: {}", res.error().message);
    } else {
        CoreLogger().info("[BridgeRuntime] NativeBridge IPC listening on {}", nativeIpcEndpoint());
    }
#endif
    return {};
}

auto BridgeRuntime::onDisable() -> Expected<void> {
    stopNativeIpcServer();
    clearRendererStreamSink();
    clearJsThreadDispatcher();

    mValueStore.clearAll();
    mSharedMemory.clearAll();
    mRpcRouter.revokeAll();
    mStreamHub.detachAll();
    mWorkerPool.stop();
    return {};
}

auto BridgeRuntime::onUnload() -> Expected<void> {
    return onDisable();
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
    return poster ? poster(std::move(task)) : false;
}

bool BridgeRuntime::hasJsThreadDispatcher() const noexcept {
    std::shared_lock lock(mDispatcherMutex);
    return static_cast<bool>(mIsOnJsThread);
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

bool BridgeRuntime::postToWorkerPool(std::function<void()> task) {
    return mWorkerPool.post(std::move(task));
}

auto BridgeRuntime::exposeValue(const std::string_view       callerOwnerKey,
                                const std::string_view       name,
                                Reflect::BridgeValue         value,
                                const Bridge::ExposeOptions& options) -> Expected<void> {
    return mValueStore.expose(callerOwnerKey, name, std::move(value), options);
}

bool BridgeRuntime::unexposeValue(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    return mValueStore.unexpose(callerOwnerKey, name);
}

bool BridgeRuntime::hasValue(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name) const noexcept {
    return mValueStore.has(callerOwnerKey, targetPlugin, name);
}

auto BridgeRuntime::getValue(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name) const -> Expected<Reflect::BridgeValue> {
    return mValueStore.get(callerOwnerKey, targetPlugin, name);
}

auto BridgeRuntime::registerRpc(const std::string_view         callerOwnerKey,
                                const std::string_view         name,
                                Bridge::Detail::RpcEndpointPtr endpoint) -> Expected<Bridge::BridgeHandleId> {
    return mRpcRouter.registerRpc(callerOwnerKey, name, std::move(endpoint));
}

bool BridgeRuntime::unregisterRpcById(const Bridge::BridgeHandleId id) noexcept {
    return mRpcRouter.unregisterById(id);
}

bool BridgeRuntime::unregisterRpcByName(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    return mRpcRouter.unregisterByName(callerOwnerKey, name);
}

auto BridgeRuntime::lookupRpcSchema(const std::string_view callerOwnerKey,
                                    const std::string_view targetPlugin,
                                    const std::string_view name,
                                    bool* const outNeedsSnapshot) const -> std::optional<Reflect::CallableSchema> {
    return mRpcRouter.lookupSchema(callerOwnerKey, targetPlugin, name, outNeedsSnapshot);
}

auto BridgeRuntime::lookupRendererRpcSchema(const std::string_view targetPlugin,
                                            const std::string_view name,
                                            bool* const            outNeedsSnapshot) const
        -> std::optional<Reflect::CallableSchema> {
    return mRpcRouter.lookupRendererSchema(targetPlugin, name, outNeedsSnapshot);
}

auto BridgeRuntime::callRpcSync(const std::string_view                      callerOwnerKey,
                                const std::string_view                      targetPlugin,
                                const std::string_view                      name,
                                const std::span<const Reflect::BridgeValue> args,
                                Reflect::BorrowLease* const activeLease) -> Expected<Reflect::BridgeValue> {
    return mRpcRouter.callSync(callerOwnerKey, targetPlugin, name, args, activeLease);
}

auto BridgeRuntime::callRpcAsync(const std::string_view            callerOwnerKey,
                                 const std::string_view            targetPlugin,
                                 const std::string_view            name,
                                 std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
    return mRpcRouter.callAsync(callerOwnerKey, targetPlugin, name, std::move(args));
}

auto BridgeRuntime::callRpcWire(const std::string_view              callerOwnerKey,
                                const std::string_view              targetPlugin,
                                const std::string_view              name,
                                const std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer> {
    return mRpcRouter.callWire(callerOwnerKey, targetPlugin, name, requestFrame);
}

auto BridgeRuntime::callRpcWireAsync(const std::string_view              callerOwnerKey,
                                     const std::string_view              targetPlugin,
                                     const std::string_view              name,
                                     const std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
    return mRpcRouter.callWireAsync(callerOwnerKey, targetPlugin, name, requestFrame);
}

auto BridgeRuntime::createStream(const std::string_view       callerOwnerKey,
                                 const std::string_view       name,
                                 const Bridge::StreamOptions& options)
        -> Expected<Bridge::Detail::StreamChannelBackendPtr> {
    return mStreamHub.createStream(callerOwnerKey, name, options);
}

auto BridgeRuntime::openStream(const std::string_view callerOwnerKey,
                               const std::string_view targetPlugin,
                               const std::string_view name) const -> Expected<Bridge::Detail::StreamChannelBackendPtr> {
    return mStreamHub.openStream(callerOwnerKey, targetPlugin, name);
}

bool BridgeRuntime::closeStreamByName(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    return mStreamHub.closeStreamByName(callerOwnerKey, name);
}

auto BridgeRuntime::subscribeStream(const std::string_view              callerOwnerKey,
                                    const std::string_view              targetPlugin,
                                    const std::string_view              name,
                                    Bridge::Detail::StreamSubscriberPtr subscriber)
        -> Expected<Bridge::BridgeHandleId> {
    return mStreamHub.subscribeStream(callerOwnerKey, targetPlugin, name, std::move(subscriber));
}

bool BridgeRuntime::unsubscribeStream(const Bridge::BridgeHandleId id) noexcept {
    return mStreamHub.unsubscribeStream(id);
}

auto BridgeRuntime::openSharedMemory(const std::string_view             callerOwnerKey,
                                     const std::string_view             targetPlugin,
                                     const std::string_view             name,
                                     const std::size_t                  byteLength,
                                     const Bridge::SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer> {
    return mSharedMemory.open(callerOwnerKey, targetPlugin, name, byteLength, options);
}

bool BridgeRuntime::closeSharedMemory(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    return mSharedMemory.close(callerOwnerKey, name);
}

auto BridgeRuntime::invokeFromRenderer(const std::string_view            targetPlugin,
                                       const std::string_view            name,
                                       std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
    return mRpcRouter.invokeFromRenderer(targetPlugin, name, std::move(args));
}

auto BridgeRuntime::invokeWireFromRenderer(const std::string_view    targetPlugin,
                                           const std::string_view    name,
                                           std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
    return mRpcRouter.invokeWireFromRenderer(targetPlugin, name, std::move(requestFrame));
}

auto BridgeRuntime::subscribeFromRenderer(const std::string_view targetPlugin, const std::string_view name)
        -> Expected<Bridge::BridgeHandleId> {
    return mStreamHub.subscribeFromRenderer(targetPlugin, name);
}

auto BridgeRuntime::subscribeFromRendererNative(const std::string_view              targetPlugin,
                                                const std::string_view              name,
                                                Bridge::Detail::StreamSubscriberPtr subscriber)
        -> Expected<Bridge::BridgeHandleId> {
    return mStreamHub.subscribeFromRendererNative(targetPlugin, name, std::move(subscriber));
}

bool BridgeRuntime::unsubscribeFromRenderer(const Bridge::BridgeHandleId id) noexcept {
    return mStreamHub.unsubscribeFromRenderer(id);
}

auto BridgeRuntime::startNativeIpcServer(const std::string_view endpointOverride) -> Expected<void> {
    if (!mNativeIpcServer) {
        mNativeIpcServer = std::make_unique<BridgeIpc::NativeBridgeServer>(this);
    }
    return mNativeIpcServer->start(endpointOverride);
}

void BridgeRuntime::stopNativeIpcServer() noexcept {
    if (mNativeIpcServer) {
        mNativeIpcServer->stop();
    }
}

bool BridgeRuntime::isNativeIpcServerRunning() const noexcept {
    return mNativeIpcServer && mNativeIpcServer->isRunning();
}

auto BridgeRuntime::nativeIpcEndpoint() const -> std::string {
    return mNativeIpcServer ? mNativeIpcServer->endpoint() : std::string{};
}

auto BridgeRuntime::openCrossProcessSharedMemory(const std::string_view plugin,
                                                 const std::string_view name,
                                                 const std::size_t      byteLength,
                                                 const bool             create)
        -> Expected<std::shared_ptr<BridgeIpc::NativeSharedMemory>> {
    if (!mNativeIpcServer) {
        mNativeIpcServer = std::make_unique<BridgeIpc::NativeBridgeServer>(this);
    }
    return mNativeIpcServer->openSharedMemory(plugin, name, byteLength, create);
}

void BridgeRuntime::broadcastRendererPluginSync(const std::uint64_t generation) const {
    if (mNativeIpcServer && mNativeIpcServer->isRunning()) {
        mNativeIpcServer->broadcastRendererPluginSync(generation);
    }
}

auto BridgeRuntime::clearPlugin(const std::string_view ownerKey) -> Expected<void> {
    if (ownerKey.empty()) {
        return {};
    }
    mValueStore.clearPlugin(ownerKey);
    mRpcRouter.clearPlugin(ownerKey);
    mStreamHub.clearPlugin(ownerKey);
    mSharedMemory.clearPlugin(ownerKey);
    if (mNativeIpcServer) {
        mNativeIpcServer->clearPluginSharedMemory(ownerKey);
    }
    return {};
}

auto BridgeRuntime::inspect() const -> std::vector<InspectPluginNamespace> {
    std::map<std::string, InspectPluginNamespace, std::less<>> merged;
    for (auto& [plugin, entries]: mValueStore.inspect()) {
        auto& item   = merged[plugin];
        item.plugin  = plugin;
        item.exposed = std::move(entries);
    }
    for (auto& [plugin, entries]: mRpcRouter.inspect()) {
        auto& item  = merged[plugin];
        item.plugin = plugin;
        item.rpcs   = std::move(entries);
    }
    for (auto& [plugin, entries]: mStreamHub.inspect()) {
        auto& item   = merged[plugin];
        item.plugin  = plugin;
        item.streams = std::move(entries);
    }
    for (auto& [plugin, entries]: mSharedMemory.inspect()) {
        auto& item          = merged[plugin];
        item.plugin         = plugin;
        item.sharedMemories = std::move(entries);
    }

    std::vector<InspectPluginNamespace> out;
    out.reserve(merged.size());
    for (auto& [_, item]: merged) {
        out.push_back(std::move(item));
    }
    return out;
}

auto BridgeRuntime::waitPluginIdle(const std::string_view ownerKey) -> Expected<void> {
    if (ownerKey.empty()) {
        return {};
    }
    if (auto eventIdle = Event::EventBus::waitPluginIdle(ownerKey); !eventIdle) {
        if (eventIdle.error().category != ErrorCategory::Module) {
            return Unexpected(ErrorCategory::Bridge, CommonErrorCode::OperationFailed, eventIdle.error().message);
        }
        const auto activity = Plugin::AcquirePluginActivity(ownerKey);
        if (!Utils::System::IsProcessShuttingDown() && activity && !activity->waitIdleFor(5000)) {
            return Unexpected(ErrorCategory::Bridge,
                              CommonErrorCode::OperationFailed,
                              "timed out waiting for active Bridge callbacks of plugin '" + std::string(ownerKey) +
                                      "' to finish");
        }
    }
    Reflect::Detail::RevokePluginBufferBlocks(ownerKey);
    return {};
}

} // namespace CloverNT::Core::Subsystems
