#pragma once
#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/Core/Modules/ModuleBase.hpp>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::Modules {

class BridgeRuntime final : public ModuleBase {
public:
    using JsThreadPoster = std::function<bool(std::function<void()>)>;
    using IsOnJsThreadFn = std::function<bool()>;
    using RendererStreamSink =
            std::function<void(Bridge::BridgeHandleId, std::span<const Bridge::Detail::StreamItemPtr>)>;

    [[nodiscard]] auto onLoad() -> Expected<void> override;
    [[nodiscard]] auto onUnload() -> Expected<void> override;
    [[nodiscard]] auto onEnable() -> Expected<void> override;
    [[nodiscard]] auto onDisable() -> Expected<void> override;

    void               setJsThreadDispatcher(JsThreadPoster poster, IsOnJsThreadFn isOnJsThread);
    void               clearJsThreadDispatcher() noexcept;
    [[nodiscard]] bool postToJsThread(std::function<void()> task) const;
    [[nodiscard]] bool isOnJsThread() const noexcept;

    void setRendererStreamSink(RendererStreamSink sink);
    void clearRendererStreamSink() noexcept;

    [[nodiscard]] bool postToWorkerPool(std::function<void()> task);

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

    bool unregisterRpcById(CloverNT::Bridge::BridgeHandleId id) noexcept;
    bool unregisterRpcByName(std::string_view callerOwnerKey, std::string_view name) noexcept;

    [[nodiscard]] auto lookupRpcSchema(std::string_view callerOwnerKey,
                                       std::string_view targetPlugin,
                                       std::string_view name,
                                       bool*            outNeedsSnapshot = nullptr) const noexcept
            -> const Reflect::CallableSchema*;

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
                                               bool*            outNeedsSnapshot = nullptr) const noexcept
            -> const Reflect::CallableSchema*;

    [[nodiscard]] auto subscribeFromRenderer(std::string_view targetPlugin, std::string_view name)
            -> Expected<Bridge::BridgeHandleId>;

    bool unsubscribeFromRenderer(Bridge::BridgeHandleId id) noexcept;

    struct InspectExposed {
        std::string        name;
        std::string        ownerKey;
        Bridge::Visibility visibility{Bridge::Visibility::Private};
    };

    struct InspectRpc {
        std::string             name;
        std::string             ownerKey;
        Bridge::Visibility      visibility{Bridge::Visibility::Private};
        Bridge::Exposure        exposure{Bridge::Exposure::MainOnly};
        Bridge::ExecutionPolicy execution{Bridge::ExecutionPolicy::Inline};
        bool                    supportsWire{false};
    };

    struct InspectStream {
        std::string            name;
        std::string            ownerKey;
        Bridge::Visibility     visibility{Bridge::Visibility::Private};
        Bridge::Exposure       exposure{Bridge::Exposure::MainOnly};
        std::size_t            capacity{0};
        std::size_t            maxBatchSize{0};
        Bridge::OverflowPolicy overflow{Bridge::OverflowPolicy::DropOldest};
        std::size_t            subscriberCount{0};
    };

    struct InspectSharedMemory {
        std::string        name;
        std::string        ownerKey;
        Bridge::Visibility visibility{Bridge::Visibility::Private};
        std::size_t        byteLength{0};
    };

    struct InspectPluginNamespace {
        std::string                      plugin;
        std::vector<InspectExposed>      exposed;
        std::vector<InspectRpc>          rpcs;
        std::vector<InspectStream>       streams;
        std::vector<InspectSharedMemory> sharedMemories;
    };

    [[nodiscard]] auto inspect() const -> std::vector<InspectPluginNamespace>;

    [[nodiscard]] auto clearPlugin(std::string_view ownerKey) -> Expected<void>;
    [[nodiscard]] auto waitPluginIdle(std::string_view ownerKey) -> Expected<void>;

    void dispatchRendererBatch(Bridge::BridgeHandleId                         subId,
                               std::span<const Bridge::Detail::StreamItemPtr> batch) const;

private:
    class StreamChannel;

    struct ExposedEntry {
        std::string          ownerKey;
        Bridge::Visibility   visibility{Bridge::Visibility::Private};
        Reflect::BridgeValue value;
    };

    struct RpcEntry {
        Bridge::BridgeHandleId         id{Bridge::kInvalidBridgeHandleId};
        std::string                    ownerKey;
        Bridge::Detail::RpcEndpointPtr endpoint;
    };

    struct SharedMemoryEntry {
        std::string         ownerKey;
        Bridge::Visibility  visibility{Bridge::Visibility::Private};
        Reflect::ByteBuffer buffer;
    };

    struct PluginNamespace {
        std::map<std::string, ExposedEntry, std::less<>>                   exposed;
        std::map<std::string, RpcEntry, std::less<>>                       rpcs;
        std::map<std::string, std::shared_ptr<StreamChannel>, std::less<>> streams;
        std::map<std::string, SharedMemoryEntry, std::less<>>              sharedMemories;
    };

    struct RpcIdIndexEntry {
        std::string logicalPlugin;
        std::string name;
    };

    struct StreamSubIndexEntry {
        std::weak_ptr<StreamChannel> channel;
    };

    struct WorkerPoolState {
        std::mutex                        mutex;
        std::condition_variable           cv;
        std::deque<std::function<void()>> tasks;
        bool                              running{false};
    };

    void        startWorkerPool();
    void        stopWorkerPool() noexcept;
    static void workerLoop(std::shared_ptr<WorkerPoolState> pool);

    mutable std::shared_mutex                                       mMutex;
    std::map<std::string, PluginNamespace, std::less<>>             mNamespaces;
    std::unordered_map<Bridge::BridgeHandleId, RpcIdIndexEntry>     mRpcById;
    std::unordered_map<Bridge::BridgeHandleId, StreamSubIndexEntry> mStreamSubById;
    std::atomic<Bridge::BridgeHandleId>                             mNextHandleId{1};

    mutable std::shared_mutex mDispatcherMutex;
    JsThreadPoster            mJsPoster;
    IsOnJsThreadFn            mIsOnJsThread;
    RendererStreamSink        mRendererSink;

    std::mutex                       mWorkerLifecycleMutex;
    std::shared_ptr<WorkerPoolState> mWorkerPool{std::make_shared<WorkerPoolState>()};
    std::vector<std::thread>         mWorkers;
};

} // namespace CloverNT::Core::Modules
