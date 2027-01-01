#pragma once

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/Core/Bridge/BoundedWorkerPool.hpp>
#include <CloverNT/Core/Bridge/BridgeCommon.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Bridge/RpcRouter.hpp>
#include <CloverNT/Core/Bridge/SharedMemoryTable.hpp>
#include <CloverNT/Core/Bridge/StreamHub.hpp>
#include <CloverNT/Core/Bridge/ValueStore.hpp>
#include <CloverNT/Core/Subsystems/ISubsystem.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Subsystems {

class CloverNT_TYPE_VISIBLE BridgeRuntime final : public ISubsystem, public IBridgeTransport {
public:
    using JsThreadPoster     = JsThreadPoster;
    using IsOnJsThreadFn     = IsOnJsThreadFn;
    using RendererStreamSink = RendererStreamSink;

    static constexpr std::size_t kMaxWorkerQueueTasks = BoundedWorkerPool::kMaxWorkerQueueTasks;

    using InspectExposed      = InspectExposedValue;
    using InspectRpc          = InspectRpcEntry;
    using InspectStream       = InspectStreamEntry;
    using InspectSharedMemory = InspectSharedMemoryEntry;

    struct InspectPluginNamespace {
        std::string                      plugin;
        std::vector<InspectExposed>      exposed;
        std::vector<InspectRpc>          rpcs;
        std::vector<InspectStream>       streams;
        std::vector<InspectSharedMemory> sharedMemories;
    };

    CloverNT_API BridgeRuntime();
    CloverNT_API ~BridgeRuntime() override;
    BridgeRuntime(const BridgeRuntime&)            = delete;
    BridgeRuntime& operator=(const BridgeRuntime&) = delete;

    [[nodiscard]] CloverNT_API auto onLoad() -> Expected<void> override;
    [[nodiscard]] CloverNT_API auto onUnload() -> Expected<void> override;
    [[nodiscard]] CloverNT_API auto onEnable() -> Expected<void> override;
    [[nodiscard]] CloverNT_API auto onDisable() -> Expected<void> override;

    void               setJsThreadDispatcher(JsThreadPoster poster, IsOnJsThreadFn isOnJsThread);
    void               clearJsThreadDispatcher() noexcept;
    [[nodiscard]] bool postToJsThread(std::function<void()> task) const override;
    [[nodiscard]] bool hasJsThreadDispatcher() const noexcept override;
    [[nodiscard]] bool isOnJsThread() const noexcept override;

    void setRendererStreamSink(RendererStreamSink sink);
    void clearRendererStreamSink() noexcept;
    void dispatchRendererBatch(Bridge::BridgeHandleId                         subId,
                               std::span<const Bridge::Detail::StreamItemPtr> batch) const override;

    [[nodiscard]] bool postToWorkerPool(std::function<void()> task) override;

    [[nodiscard]] auto exposeValue(std::string_view             callerOwnerKey,
                                   std::string_view             name,
                                   Reflect::BridgeValue         value,
                                   const Bridge::ExposeOptions& options) -> Expected<void>;

    bool unexposeValue(std::string_view callerOwnerKey, std::string_view name) noexcept;
    [[nodiscard]] bool
    hasValue(std::string_view callerOwnerKey, std::string_view targetPlugin, std::string_view name) const noexcept;
    [[nodiscard]] auto getValue(std::string_view callerOwnerKey,
                                std::string_view targetPlugin,
                                std::string_view name) const -> Expected<Reflect::BridgeValue>;

    [[nodiscard]] auto registerRpc(std::string_view               callerOwnerKey,
                                   std::string_view               name,
                                   Bridge::Detail::RpcEndpointPtr endpoint) -> Expected<Bridge::BridgeHandleId>;

    bool unregisterRpcById(Bridge::BridgeHandleId id) noexcept;
    bool unregisterRpcByName(std::string_view callerOwnerKey, std::string_view name) noexcept;

    [[nodiscard]] auto lookupRpcSchema(std::string_view callerOwnerKey,
                                       std::string_view targetPlugin,
                                       std::string_view name,
                                       bool*            outNeedsSnapshot = nullptr) const
            -> std::optional<Reflect::CallableSchema>;

    [[nodiscard]] auto callRpcSync(std::string_view                      callerOwnerKey,
                                   std::string_view                      targetPlugin,
                                   std::string_view                      name,
                                   std::span<const Reflect::BridgeValue> args,
                                   Reflect::BorrowLease*                 activeLease) -> Expected<Reflect::BridgeValue>;

    [[nodiscard]] auto callRpcAsync(std::string_view                  callerOwnerKey,
                                    std::string_view                  targetPlugin,
                                    std::string_view                  name,
                                    std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync;

    [[nodiscard]] auto callRpcWire(std::string_view              callerOwnerKey,
                                   std::string_view              targetPlugin,
                                   std::string_view              name,
                                   std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer>;

    [[nodiscard]] auto callRpcWireAsync(std::string_view              callerOwnerKey,
                                        std::string_view              targetPlugin,
                                        std::string_view              name,
                                        std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync;

    [[nodiscard]] auto
    createStream(std::string_view callerOwnerKey, std::string_view name, const Bridge::StreamOptions& options)
            -> Expected<Bridge::Detail::StreamChannelBackendPtr>;

    [[nodiscard]] auto openStream(std::string_view callerOwnerKey,
                                  std::string_view targetPlugin,
                                  std::string_view name) const -> Expected<Bridge::Detail::StreamChannelBackendPtr>;

    bool closeStreamByName(std::string_view callerOwnerKey, std::string_view name) noexcept;

    [[nodiscard]] auto subscribeStream(std::string_view                    callerOwnerKey,
                                       std::string_view                    targetPlugin,
                                       std::string_view                    name,
                                       Bridge::Detail::StreamSubscriberPtr subscriber)
            -> Expected<Bridge::BridgeHandleId>;

    bool unsubscribeStream(Bridge::BridgeHandleId id) noexcept;

    [[nodiscard]] auto openSharedMemory(std::string_view                   callerOwnerKey,
                                        std::string_view                   targetPlugin,
                                        std::string_view                   name,
                                        std::size_t                        byteLength,
                                        const Bridge::SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer>;

    bool closeSharedMemory(std::string_view callerOwnerKey, std::string_view name) noexcept;

    [[nodiscard]] auto invokeFromRenderer(std::string_view                  targetPlugin,
                                          std::string_view                  name,
                                          std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync;

    [[nodiscard]] auto invokeWireFromRenderer(std::string_view          targetPlugin,
                                              std::string_view          name,
                                              std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync;

    [[nodiscard]] auto lookupRendererRpcSchema(std::string_view targetPlugin,
                                               std::string_view name,
                                               bool*            outNeedsSnapshot = nullptr) const
            -> std::optional<Reflect::CallableSchema>;

    [[nodiscard]] auto subscribeFromRenderer(std::string_view targetPlugin, std::string_view name)
            -> Expected<Bridge::BridgeHandleId>;

    [[nodiscard]] auto subscribeFromRendererNative(std::string_view                    targetPlugin,
                                                   std::string_view                    name,
                                                   Bridge::Detail::StreamSubscriberPtr subscriber)
            -> Expected<Bridge::BridgeHandleId>;

    bool unsubscribeFromRenderer(Bridge::BridgeHandleId id) noexcept;

    [[nodiscard]] CloverNT_API auto startNativeIpcServer(std::string_view endpointOverride = {}) -> Expected<void>;
    CloverNT_API void               stopNativeIpcServer() noexcept;
    [[nodiscard]] CloverNT_API bool isNativeIpcServerRunning() const noexcept;
    [[nodiscard]] CloverNT_API auto nativeIpcEndpoint() const -> std::string;

    [[nodiscard]] CloverNT_API auto openCrossProcessSharedMemory(std::string_view plugin,
                                                                 std::string_view name,
                                                                 std::size_t      byteLength,
                                                                 bool             create = true)
            -> Expected<std::shared_ptr<BridgeIpc::NativeSharedMemory>>;

    CloverNT_API void broadcastRendererPluginSync(std::uint64_t generation) const;

    [[nodiscard]] auto inspect() const -> std::vector<InspectPluginNamespace>;

    [[nodiscard]] auto clearPlugin(std::string_view ownerKey) -> Expected<void>;
    [[nodiscard]] auto waitPluginIdle(std::string_view ownerKey) -> Expected<void>;

private:
    std::atomic<Bridge::BridgeHandleId> mNextHandleId{1};
    BoundedWorkerPool                   mWorkerPool;
    ValueStore                          mValueStore;
    SharedMemoryTable                   mSharedMemory;
    RpcRouter                           mRpcRouter{*this, mNextHandleId};
    StreamHub                           mStreamHub{*this, mNextHandleId};

    mutable std::shared_mutex mDispatcherMutex;
    JsThreadPoster            mJsPoster;
    IsOnJsThreadFn            mIsOnJsThread;
    RendererStreamSink        mRendererSink;

    std::unique_ptr<BridgeIpc::NativeBridgeServer> mNativeIpcServer;
};

} // namespace CloverNT::Core::Subsystems
