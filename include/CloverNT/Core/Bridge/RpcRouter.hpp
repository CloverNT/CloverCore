#pragma once

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/Core/Bridge/BridgeCommon.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::Subsystems {

struct InspectRpcEntry {
    std::string             name;
    std::string             ownerKey;
    Bridge::Visibility      visibility{Bridge::Visibility::Private};
    Bridge::Exposure        exposure{Bridge::Exposure::MainOnly};
    Bridge::ExecutionPolicy execution{Bridge::ExecutionPolicy::Inline};
    bool                    supportsWire{false};
};

class RpcRouter final {
public:
    explicit RpcRouter(IBridgeTransport& transport, std::atomic<Bridge::BridgeHandleId>& nextHandleId) noexcept
        : mTransport(transport), mNextHandleId(nextHandleId) {}

    [[nodiscard]] auto registerRpc(std::string_view               callerOwnerKey,
                                   std::string_view               name,
                                   Bridge::Detail::RpcEndpointPtr endpoint) -> Expected<Bridge::BridgeHandleId>;

    bool unregisterById(Bridge::BridgeHandleId id) noexcept;
    bool unregisterByName(std::string_view callerOwnerKey, std::string_view name) noexcept;

    [[nodiscard]] auto lookupSchema(std::string_view callerOwnerKey,
                                    std::string_view targetPlugin,
                                    std::string_view name,
                                    bool* outNeedsSnapshot = nullptr) const -> std::optional<Reflect::CallableSchema>;

    [[nodiscard]] auto
    lookupRendererSchema(std::string_view targetPlugin, std::string_view name, bool* outNeedsSnapshot = nullptr) const
            -> std::optional<Reflect::CallableSchema>;

    [[nodiscard]] auto callSync(std::string_view                      callerOwnerKey,
                                std::string_view                      targetPlugin,
                                std::string_view                      name,
                                std::span<const Reflect::BridgeValue> args,
                                Reflect::BorrowLease*                 activeLease) -> Expected<Reflect::BridgeValue>;

    [[nodiscard]] auto callAsync(std::string_view                  callerOwnerKey,
                                 std::string_view                  targetPlugin,
                                 std::string_view                  name,
                                 std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync;

    [[nodiscard]] auto callWire(std::string_view              callerOwnerKey,
                                std::string_view              targetPlugin,
                                std::string_view              name,
                                std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer>;

    [[nodiscard]] auto callWireAsync(std::string_view              callerOwnerKey,
                                     std::string_view              targetPlugin,
                                     std::string_view              name,
                                     std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync;

    [[nodiscard]] auto invokeFromRenderer(std::string_view                  targetPlugin,
                                          std::string_view                  name,
                                          std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync;

    [[nodiscard]] auto invokeWireFromRenderer(std::string_view          targetPlugin,
                                              std::string_view          name,
                                              std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync;

    void clearPlugin(std::string_view ownerKey);
    void revokeAll() noexcept;

    [[nodiscard]] auto inspect() const -> std::map<std::string, std::vector<InspectRpcEntry>, std::less<>>;

private:
    struct RpcEntry {
        Bridge::BridgeHandleId         id{Bridge::kInvalidBridgeHandleId};
        std::string                    ownerKey;
        Bridge::Detail::RpcEndpointPtr endpoint;
    };

    struct RpcIdIndexEntry {
        std::string logicalPlugin;
        std::string name;
    };

    using RpcMap = std::map<std::string, RpcEntry, std::less<>>;

    [[nodiscard]] auto resolveEndpoint(std::string_view callerOwnerKey,
                                       std::string_view targetPlugin,
                                       std::string_view name) const -> Expected<Bridge::Detail::RpcEndpointPtr>;

    [[nodiscard]] auto resolveRendererEndpoint(std::string_view targetPlugin, std::string_view name) const
            -> Expected<Bridge::Detail::RpcEndpointPtr>;

    [[nodiscard]] auto checkSyncJsThreadPolicy(const Bridge::Detail::RpcEndpointImpl& endpoint,
                                               std::string_view                       name) const -> Expected<void>;

    [[nodiscard]] auto dispatchAsyncByPolicy(Bridge::ExecutionPolicy exec, std::function<Reflect::BridgeAsync()> invoke)
            -> Reflect::BridgeAsync;

    IBridgeTransport&                                           mTransport;
    std::atomic<Bridge::BridgeHandleId>&                        mNextHandleId;
    mutable std::shared_mutex                                   mMutex;
    std::map<std::string, RpcMap, std::less<>>                  mNamespaces;
    std::unordered_map<Bridge::BridgeHandleId, RpcIdIndexEntry> mRpcById;
};

} // namespace CloverNT::Core::Subsystems
