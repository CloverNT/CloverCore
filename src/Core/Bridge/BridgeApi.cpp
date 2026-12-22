#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Bridge {

namespace {

    [[nodiscard]] auto RequireBridgeRuntime()
            -> Expected<Core::Subsystems::SubsystemRef<Core::Subsystems::BridgeRuntime>> {
        return Core::Subsystems::SubsystemManager::getInstance().requireSubsystem<Core::Subsystems::BridgeRuntime>();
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
        (void) Detail::UnregisterRpcByIdImpl(id);
    } else if (kind == ScopedHandleKind::StreamSubscription) {
        (void) Detail::UnsubscribeStreamImpl(id);
    }
}

namespace Detail {

    auto ExposeValueImpl(const std::string_view callerOwnerKey,
                         const std::string_view name,
                         Reflect::BridgeValue   value,
                         const ExposeOptions&   options) -> Expected<void> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().exposeValue(callerOwnerKey, name, std::move(value), options);
    }

    bool UnexposeValueImpl(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
        const auto runtime = RequireBridgeRuntime();
        return runtime && runtime->get().unexposeValue(callerOwnerKey, name);
    }

    bool HasValueImpl(const std::string_view callerOwnerKey,
                      const std::string_view targetPlugin,
                      const std::string_view name) noexcept {
        const auto runtime = RequireBridgeRuntime();
        return runtime && runtime->get().hasValue(callerOwnerKey, targetPlugin, name);
    }

    auto GetValueImpl(const std::string_view callerOwnerKey,
                      const std::string_view targetPlugin,
                      const std::string_view name) -> Expected<Reflect::BridgeValue> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().getValue(callerOwnerKey, targetPlugin, name);
    }

    auto RegisterRpcImpl(const std::string_view callerOwnerKey, const std::string_view name, RpcEndpointPtr endpoint)
            -> Expected<BridgeHandleId> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().registerRpc(callerOwnerKey, name, std::move(endpoint));
    }

    bool UnregisterRpcByIdImpl(const BridgeHandleId id) noexcept {
        const auto runtime = RequireBridgeRuntime();
        return runtime && runtime->get().unregisterRpcById(id);
    }

    bool UnregisterRpcByNameImpl(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
        const auto runtime = RequireBridgeRuntime();
        return runtime && runtime->get().unregisterRpcByName(callerOwnerKey, name);
    }

    auto LookupRpcSchemaImpl(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name,
                             bool* const            outNeedsSnapshot) -> std::optional<Reflect::CallableSchema> {
        const auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            if (outNeedsSnapshot != nullptr) {
                *outNeedsSnapshot = false;
            }
            return std::nullopt;
        }
        return runtime->get().lookupRpcSchema(callerOwnerKey, targetPlugin, name, outNeedsSnapshot);
    }

    auto CallRpcSyncImpl(const std::string_view                      callerOwnerKey,
                         const std::string_view                      targetPlugin,
                         const std::string_view                      name,
                         const std::span<const Reflect::BridgeValue> args,
                         Reflect::BorrowLease* const                 activeLease) -> Expected<Reflect::BridgeValue> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().callRpcSync(callerOwnerKey, targetPlugin, name, args, activeLease);
    }

    auto CallRpcAsyncImpl(const std::string_view            callerOwnerKey,
                          const std::string_view            targetPlugin,
                          const std::string_view            name,
                          std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            auto state = Reflect::BridgeAsyncState::create();
            state->reject(runtime.error());
            return state;
        }
        return runtime->get().callRpcAsync(callerOwnerKey, targetPlugin, name, std::move(args));
    }

    auto CallRpcWireImpl(const std::string_view              callerOwnerKey,
                         const std::string_view              targetPlugin,
                         const std::string_view              name,
                         const std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().callRpcWire(callerOwnerKey, targetPlugin, name, requestFrame);
    }

    auto CallRpcWireAsyncImpl(const std::string_view              callerOwnerKey,
                              const std::string_view              targetPlugin,
                              const std::string_view              name,
                              const std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            auto state = Reflect::BridgeAsyncState::create();
            state->reject(runtime.error());
            return state;
        }
        return runtime->get().callRpcWireAsync(callerOwnerKey, targetPlugin, name, requestFrame);
    }

    auto CreateStreamImpl(const std::string_view callerOwnerKey,
                          const std::string_view name,
                          const StreamOptions&   options) -> Expected<StreamChannelBackendPtr> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().createStream(callerOwnerKey, name, options);
    }

    auto OpenStreamImpl(const std::string_view callerOwnerKey,
                        const std::string_view targetPlugin,
                        const std::string_view name) -> Expected<StreamChannelBackendPtr> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().openStream(callerOwnerKey, targetPlugin, name);
    }

    auto SubscribeStreamImpl(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name,
                             StreamSubscriberPtr    subscriber) -> Expected<BridgeHandleId> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().subscribeStream(callerOwnerKey, targetPlugin, name, std::move(subscriber));
    }

    bool UnsubscribeStreamImpl(const BridgeHandleId id) noexcept {
        const auto runtime = RequireBridgeRuntime();
        return runtime && runtime->get().unsubscribeStream(id);
    }

    auto OpenSharedMemoryImpl(const std::string_view     callerOwnerKey,
                              const std::string_view     targetPlugin,
                              const std::string_view     name,
                              const std::size_t          byteLength,
                              const SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer> {
        auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().openSharedMemory(callerOwnerKey, targetPlugin, name, byteLength, options);
    }

    bool CloseSharedMemoryImpl(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
        const auto runtime = RequireBridgeRuntime();
        return runtime && runtime->get().closeSharedMemory(callerOwnerKey, name);
    }

    auto ClearPluginImpl(const std::string_view ownerKey) -> Expected<void> {
        const auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return {};
        }
        return runtime->get().clearPlugin(ownerKey);
    }

    auto WaitPluginIdleImpl(const std::string_view ownerKey) -> Expected<void> {
        const auto runtime = RequireBridgeRuntime();
        if (!runtime) {
            return {};
        }
        return runtime->get().waitPluginIdle(ownerKey);
    }

} // namespace Detail

} // namespace CloverNT::Bridge
