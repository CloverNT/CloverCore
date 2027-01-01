#pragma once

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Subsystems {
class BridgeRuntime;
}

namespace CloverNT::Core::BridgeIpc {

class CloverNT_API NativeSharedMemory final {
public:
    NativeSharedMemory() = default;
    ~NativeSharedMemory() noexcept;

    NativeSharedMemory(const NativeSharedMemory&)            = delete;
    NativeSharedMemory& operator=(const NativeSharedMemory&) = delete;

    [[nodiscard]] static auto create(std::string_view osName, std::size_t byteLength)
            -> Expected<std::shared_ptr<NativeSharedMemory>>;

    [[nodiscard]] static auto open(std::string_view osName, std::size_t byteLength)
            -> Expected<std::shared_ptr<NativeSharedMemory>>;

    [[nodiscard]] auto data() noexcept -> std::uint8_t* {
        return mData;
    }

    [[nodiscard]] auto data() const noexcept -> const std::uint8_t* {
        return mData;
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return mSize;
    }

    [[nodiscard]] auto osName() const noexcept -> std::string_view {
        return mOsName;
    }

    [[nodiscard]] bool valid() const noexcept {
        return mData != nullptr && mSize > 0;
    }

private:
    std::string   mOsName;
    std::uint8_t* mData{nullptr};
    std::size_t   mSize{0};
    bool          mOwner{false};
#if defined(_WIN32)
    void* mMappingHandle{nullptr};
#else
    int mFd{-1};
#endif
};

[[nodiscard]] CloverNT_API auto EncodeBridgeValue(const Reflect::BridgeValue& value)
        -> Expected<std::vector<std::uint8_t>>;
[[nodiscard]] CloverNT_API auto DecodeBridgeValue(std::span<const std::uint8_t> bytes)
        -> Expected<Reflect::BridgeValue>;

[[nodiscard]] CloverNT_API auto DefaultEndpointForPid(std::uint32_t mainPid) -> std::string;
[[nodiscard]] CloverNT_API auto CurrentProcessId() noexcept -> std::uint32_t;
[[nodiscard]] CloverNT_API auto ParentProcessId() noexcept -> std::uint32_t;
[[nodiscard]] CloverNT_API auto AncestorProcessIds(std::size_t maxDepth = 4) -> std::vector<std::uint32_t>;

struct NativeBridgeStats {
    bool          connected{false};
    std::uint32_t mainPid{0};
    std::uint32_t protocolVersion{2};
    std::uint64_t callsCompleted{0};
    std::uint64_t wireCallsCompleted{0};
    std::uint64_t bytesSent{0};
    std::uint64_t bytesReceived{0};
    std::uint64_t streamBatchesReceived{0};
    std::uint64_t shmSegmentsMapped{0};
    std::string   endpoint;
};

class CloverNT_API NativeBridgeServer final {
public:
    explicit NativeBridgeServer(Subsystems::BridgeRuntime* runtime);
    ~NativeBridgeServer() noexcept;

    NativeBridgeServer(const NativeBridgeServer&)            = delete;
    NativeBridgeServer& operator=(const NativeBridgeServer&) = delete;

    [[nodiscard]] auto start(std::string_view endpointOverride = {}) -> Expected<void>;
    void               stop() noexcept;

    [[nodiscard]] bool isRunning() const noexcept;
    [[nodiscard]] auto endpoint() const -> std::string;

    [[nodiscard]] auto
    openSharedMemory(std::string_view plugin, std::string_view name, std::size_t byteLength, bool create) const
            -> Expected<std::shared_ptr<NativeSharedMemory>>;

    void clearPluginSharedMemory(std::string_view ownerKey) const;
    void broadcastRendererPluginSync(std::uint64_t generation) const;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

class CloverNT_API NativeBridgeClient final {
public:
    using WireCallback               = std::function<void(Expected<std::vector<std::uint8_t>>)>;
    using ValueCallback              = std::function<void(Expected<Reflect::BridgeValue>)>;
    using StreamBatchCallback        = std::function<void(std::vector<Reflect::BridgeValue>)>;
    using RendererPluginSyncCallback = std::function<void(std::uint64_t)>;
    using ConnectionStateCallback    = std::function<void(bool)>;

    NativeBridgeClient();
    ~NativeBridgeClient() noexcept;

    NativeBridgeClient(const NativeBridgeClient&)            = delete;
    NativeBridgeClient& operator=(const NativeBridgeClient&) = delete;

    [[nodiscard]] auto connect(std::string_view endpointOverride = {}, std::uint32_t timeoutMs = 1500)
            -> Expected<void>;
    void disconnect() noexcept;

    [[nodiscard]] bool isConnected() const noexcept;
    [[nodiscard]] auto mainPid() const noexcept -> std::uint32_t;
    [[nodiscard]] auto stats() const -> NativeBridgeStats;

    void setRendererPluginSyncCallback(RendererPluginSyncCallback callback);
    void setConnectionStateCallback(ConnectionStateCallback callback);

    [[nodiscard]] auto ping() const -> Expected<std::uint32_t>;

    [[nodiscard]] auto callWireSync(std::string_view              targetPlugin,
                                    std::string_view              name,
                                    std::span<const std::uint8_t> requestFrame) -> Expected<std::vector<std::uint8_t>>;

    [[nodiscard]] auto callValueSync(std::string_view                      targetPlugin,
                                     std::string_view                      name,
                                     std::span<const Reflect::BridgeValue> args) -> Expected<Reflect::BridgeValue>;

    void callWireAsync(std::string_view              targetPlugin,
                       std::string_view              name,
                       std::span<const std::uint8_t> requestFrame,
                       WireCallback                  onComplete) const;

    void callValueAsync(std::string_view                      targetPlugin,
                        std::string_view                      name,
                        std::span<const Reflect::BridgeValue> args,
                        ValueCallback                         onComplete) const;

    [[nodiscard]] auto getValueSync(std::string_view callerOwnerKey,
                                    std::string_view targetPlugin,
                                    std::string_view name) const -> Expected<Reflect::BridgeValue>;

    void getValueAsync(std::string_view callerOwnerKey,
                       std::string_view targetPlugin,
                       std::string_view name,
                       ValueCallback    onComplete) const;

    [[nodiscard]] auto hasValueSync(std::string_view callerOwnerKey,
                                    std::string_view targetPlugin,
                                    std::string_view name) const -> Expected<bool>;

    [[nodiscard]] bool sendLog(LogLevel level, std::string_view title, std::string_view text) const;

    [[nodiscard]] auto subscribeStream(std::string_view    targetPlugin,
                                       std::string_view    name,
                                       StreamBatchCallback onBatch) const -> Expected<std::uint64_t>;

    bool unsubscribeStream(std::uint64_t subscriptionId) const;
    void unsubscribeStreamAsync(std::uint64_t subscriptionId) const;

    [[nodiscard]] auto openSharedMemory(std::string_view targetPlugin,
                                        std::string_view name,
                                        std::size_t      byteLength = 0,
                                        bool create = false) const -> Expected<std::shared_ptr<NativeSharedMemory>>;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Core::BridgeIpc
