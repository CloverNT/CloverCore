#include <CloverNT/Core/Bridge/RpcRouter.hpp>

#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

auto RpcRouter::registerRpc(const std::string_view                   callerOwnerKey,
                            const std::string_view                   name,
                            Bridge::Detail::RpcEndpointPtr endpoint)
        -> Expected<Bridge::BridgeHandleId> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    if (!endpoint) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument, "RPC endpoint is null");
    }

    const auto owner   = EffectiveOwnerKey(callerOwnerKey);
    const auto logical = LogicalPluginOf(owner);
    const auto id      = mNextHandleId.fetch_add(1, std::memory_order_relaxed);

    Bridge::Detail::RpcEndpointPtr displaced;
    {
        std::unique_lock lock(mMutex);
        auto&            rpcs = mNamespaces[logical];
        if (const auto existingIt = rpcs.find(name); existingIt != rpcs.end()) {
            if (!endpoint->options().overwrite) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointAlreadyExists,
                                                 "RPC endpoint '" + std::string(name) + "' already exists in plugin '" +
                                                         logical + "'");
            }
            mRpcById.erase(existingIt->second.id);
            displaced = std::move(existingIt->second.endpoint);
            rpcs.erase(existingIt);
        }

        rpcs.emplace(std::string(name),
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

bool RpcRouter::unregisterById(const Bridge::BridgeHandleId id) noexcept {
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
            if (const auto epIt = nsIt->second.find(idxIt->second.name);
                epIt != nsIt->second.end() && epIt->second.id == id) {
                removed = std::move(epIt->second.endpoint);
                nsIt->second.erase(epIt);
                if (nsIt->second.empty()) {
                    mNamespaces.erase(nsIt);
                }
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

bool RpcRouter::unregisterByName(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    const auto logical = LogicalPluginOf(EffectiveOwnerKey(callerOwnerKey));

    Bridge::Detail::RpcEndpointPtr removed;
    {
        std::unique_lock lock(mMutex);
        const auto       nsIt = mNamespaces.find(logical);
        if (nsIt == mNamespaces.end()) {
            return false;
        }
        const auto epIt = nsIt->second.find(name);
        if (epIt == nsIt->second.end()) {
            return false;
        }
        mRpcById.erase(epIt->second.id);
        removed = std::move(epIt->second.endpoint);
        nsIt->second.erase(epIt);
        if (nsIt->second.empty()) {
            mNamespaces.erase(nsIt);
        }
    }
    if (removed) {
        removed->revoke();
    }
    return true;
}

auto RpcRouter::resolveEndpoint(const std::string_view callerOwnerKey,
                                const std::string_view targetPlugin,
                                const std::string_view name) const
        -> Expected<Bridge::Detail::RpcEndpointPtr> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    const auto targetLogical = ResolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    const auto epIt = nsIt->second.find(name);
    if (epIt == nsIt->second.end() || !epIt->second.endpoint) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    if (!CanCallerAccess(callerOwnerKey, targetLogical, epIt->second.endpoint->options().visibility)) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "RPC endpoint '" + std::string(name) + "' in plugin '" + targetLogical +
                                                 "' is private");
    }
    return epIt->second.endpoint;
}

auto RpcRouter::resolveRendererEndpoint(const std::string_view targetPlugin, const std::string_view name) const
        -> Expected<Bridge::Detail::RpcEndpointPtr> {
    if (targetPlugin.empty()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                         "target plugin name cannot be empty");
    }
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    const auto targetLogical = LogicalPluginOf(targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    const auto epIt = nsIt->second.find(name);
    if (epIt == nsIt->second.end() || !epIt->second.endpoint) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "RPC endpoint '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    if (epIt->second.endpoint->options().exposure != Bridge::Exposure::Renderer) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "RPC endpoint '" + std::string(name) + "' in plugin '" + targetLogical +
                                                 "' is not exposed to Renderer (set Exposure::Renderer)");
    }
    return epIt->second.endpoint;
}

auto RpcRouter::checkSyncJsThreadPolicy(const Bridge::Detail::RpcEndpointImpl& endpoint,
                                        const std::string_view                           name) const -> Expected<void> {
    if (endpoint.options().execution != Bridge::ExecutionPolicy::JsThread) {
        return {};
    }
    if (mTransport.hasJsThreadDispatcher() && !mTransport.isOnJsThread()) {
        return Reflect::BridgeUnexpected(
                Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                "RPC endpoint '" + std::string(name) +
                        "' requires JS thread execution; use callAsync()/callWireAsync() from background threads");
    }
    return {};
}

auto RpcRouter::dispatchAsyncByPolicy(const Bridge::ExecutionPolicy exec,
                                      std::function<Reflect::BridgeAsync()>   invoke) -> Reflect::BridgeAsync {
    if (exec == Bridge::ExecutionPolicy::WorkerPool) {
        auto outState  = Reflect::BridgeAsyncState::create();
        auto runWorker = [invoke = std::move(invoke), outState]() mutable {
            const auto inner = invoke();
            if (!inner) {
                outState->resolve(Reflect::BridgeValue{nullptr});
                return;
            }
            inner->then([outState](const Expected<Reflect::BridgeValue>& res) { outState->settle(res); });
        };
        if (!mTransport.postToWorkerPool(std::move(runWorker))) {
            outState->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::PluginUnloading,
                                                  "BridgeRuntime worker pool is unavailable or saturated"));
        }
        return outState;
    }

    if (exec == Bridge::ExecutionPolicy::JsThread && !mTransport.isOnJsThread()) {
        auto outState = Reflect::BridgeAsyncState::create();
        auto runJs    = [invoke = std::move(invoke), outState]() mutable {
            const auto inner = invoke();
            if (!inner) {
                outState->resolve(Reflect::BridgeValue{nullptr});
                return;
            }
            inner->then([outState](const Expected<Reflect::BridgeValue>& res) { outState->settle(res); });
        };
        if (!mTransport.postToJsThread(std::move(runJs))) {
            outState->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                  "JavaScript main thread is not available"));
        }
        return outState;
    }

    return invoke();
}

auto RpcRouter::lookupSchema(const std::string_view callerOwnerKey,
                             const std::string_view targetPlugin,
                             const std::string_view name,
                             bool* const            outNeedsSnapshot) const -> std::optional<Reflect::CallableSchema> {
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = false;
    }
    const auto targetLogical = ResolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return std::nullopt;
    }
    const auto epIt = nsIt->second.find(name);
    if (epIt == nsIt->second.end() || !epIt->second.endpoint) {
        return std::nullopt;
    }
    if (!CanCallerAccess(callerOwnerKey, targetLogical, epIt->second.endpoint->options().visibility)) {
        return std::nullopt;
    }
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = epIt->second.endpoint->options().execution == Bridge::ExecutionPolicy::WorkerPool;
    }
    const auto* schema = epIt->second.endpoint->callableSchema();
    return schema != nullptr ? std::optional{*schema} : std::nullopt;
}

auto RpcRouter::lookupRendererSchema(const std::string_view targetPlugin,
                                     const std::string_view name,
                                     bool* const            outNeedsSnapshot) const
        -> std::optional<Reflect::CallableSchema> {
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = false;
    }
    const auto targetLogical = LogicalPluginOf(targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return std::nullopt;
    }
    const auto epIt = nsIt->second.find(name);
    if (epIt == nsIt->second.end() || !epIt->second.endpoint) {
        return std::nullopt;
    }
    if (epIt->second.endpoint->options().exposure != Bridge::Exposure::Renderer) {
        return std::nullopt;
    }
    if (outNeedsSnapshot != nullptr) {
        *outNeedsSnapshot = epIt->second.endpoint->options().execution == Bridge::ExecutionPolicy::WorkerPool;
    }
    const auto* schema = epIt->second.endpoint->callableSchema();
    return schema != nullptr ? std::optional{*schema} : std::nullopt;
}

auto RpcRouter::callSync(const std::string_view                      callerOwnerKey,
                         const std::string_view                      targetPlugin,
                         const std::string_view                      name,
                         const std::span<const Reflect::BridgeValue> args,
                         Reflect::BorrowLease* const                 activeLease) -> Expected<Reflect::BridgeValue> {
    auto endpoint = resolveEndpoint(callerOwnerKey, targetPlugin, name);
    if (!endpoint) {
        return Unexpected(std::move(endpoint).error());
    }
    if (auto allowed = checkSyncJsThreadPolicy(**endpoint, name); !allowed) {
        return Unexpected(std::move(allowed).error());
    }
    return (*endpoint)->invokeSync(args, activeLease);
}

auto RpcRouter::callAsync(const std::string_view            callerOwnerKey,
                          const std::string_view            targetPlugin,
                          const std::string_view            name,
                          std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
    auto endpoint = resolveEndpoint(callerOwnerKey, targetPlugin, name);
    if (!endpoint) {
        auto outState = Reflect::BridgeAsyncState::create();
        outState->reject(std::move(endpoint).error());
        return outState;
    }
    auto ep = std::move(*endpoint);
    return dispatchAsyncByPolicy(
            ep->options().execution,
            [ep, movedArgs = std::move(args)]() mutable { return ep->invokeAsync(std::move(movedArgs)); });
}

auto RpcRouter::callWire(const std::string_view              callerOwnerKey,
                         const std::string_view              targetPlugin,
                         const std::string_view              name,
                         const std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer> {
    auto endpoint = resolveEndpoint(callerOwnerKey, targetPlugin, name);
    if (!endpoint) {
        return Unexpected(std::move(endpoint).error());
    }
    if (auto allowed = checkSyncJsThreadPolicy(**endpoint, name); !allowed) {
        return Unexpected(std::move(allowed).error());
    }
    return (*endpoint)->invokeWire(requestFrame);
}

auto RpcRouter::callWireAsync(const std::string_view              callerOwnerKey,
                              const std::string_view              targetPlugin,
                              const std::string_view              name,
                              const std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
    auto endpoint = resolveEndpoint(callerOwnerKey, targetPlugin, name);
    if (!endpoint) {
        auto outState = Reflect::BridgeAsyncState::create();
        outState->reject(std::move(endpoint).error());
        return outState;
    }
    auto                      ep = std::move(*endpoint);
    std::vector<std::uint8_t> ownedFrame(requestFrame.begin(), requestFrame.end());
    return dispatchAsyncByPolicy(
            ep->options().execution,
            [ep, frame = std::move(ownedFrame)]() mutable { return ep->invokeWireAsync(std::move(frame)); });
}

auto RpcRouter::invokeFromRenderer(const std::string_view            targetPlugin,
                                   const std::string_view            name,
                                   std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync {
    auto endpoint = resolveRendererEndpoint(targetPlugin, name);
    if (!endpoint) {
        auto outState = Reflect::BridgeAsyncState::create();
        outState->reject(std::move(endpoint).error());
        return outState;
    }
    auto ep = std::move(*endpoint);
    return dispatchAsyncByPolicy(
            ep->options().execution,
            [ep, movedArgs = std::move(args)]() mutable { return ep->invokeAsync(std::move(movedArgs)); });
}

auto RpcRouter::invokeWireFromRenderer(const std::string_view    targetPlugin,
                                       const std::string_view    name,
                                       std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync {
    auto endpoint = resolveRendererEndpoint(targetPlugin, name);
    if (!endpoint) {
        auto outState = Reflect::BridgeAsyncState::create();
        outState->reject(std::move(endpoint).error());
        return outState;
    }
    auto ep = std::move(*endpoint);
    return dispatchAsyncByPolicy(
            ep->options().execution,
            [ep, frame = std::move(requestFrame)]() mutable { return ep->invokeWireAsync(std::move(frame)); });
}

void RpcRouter::clearPlugin(const std::string_view ownerKey) {
    if (ownerKey.empty()) {
        return;
    }
    std::vector<Bridge::Detail::RpcEndpointPtr> removedRpcs;
    {
        std::unique_lock lock(mMutex);
        for (auto nsIt = mNamespaces.begin(); nsIt != mNamespaces.end();) {
            auto& rpcs = nsIt->second;
            for (auto rpIt = rpcs.begin(); rpIt != rpcs.end();) {
                if (OwnerMatchesClearTarget(rpIt->second.ownerKey, ownerKey)) {
                    mRpcById.erase(rpIt->second.id);
                    if (rpIt->second.endpoint) {
                        removedRpcs.push_back(std::move(rpIt->second.endpoint));
                    }
                    rpIt = rpcs.erase(rpIt);
                } else {
                    ++rpIt;
                }
            }
            if (rpcs.empty()) {
                nsIt = mNamespaces.erase(nsIt);
            } else {
                ++nsIt;
            }
        }
    }
    for (const auto& ep: removedRpcs) {
        ep->revoke();
    }
}

void RpcRouter::revokeAll() noexcept {
    std::vector<Bridge::Detail::RpcEndpointPtr> endpoints;
    {
        std::unique_lock lock(mMutex);
        for (auto& rpcs: mNamespaces | std::views::values) {
            for (auto& rpc: rpcs | std::views::values) {
                if (rpc.endpoint) {
                    endpoints.push_back(std::move(rpc.endpoint));
                }
            }
        }
        mNamespaces.clear();
        mRpcById.clear();
    }
    for (const auto& ep: endpoints) {
        ep->revoke();
    }
}

auto RpcRouter::inspect() const -> std::map<std::string, std::vector<InspectRpcEntry>, std::less<>> {
    std::shared_lock                                              lock(mMutex);
    std::map<std::string, std::vector<InspectRpcEntry>, std::less<>> out;
    for (const auto& [plugin, rpcs]: mNamespaces) {
        auto& list = out[plugin];
        list.reserve(rpcs.size());
        for (const auto& [name, entry]: rpcs) {
            Bridge::HandleOptions opts{};
            bool                            wire = false;
            if (entry.endpoint) {
                opts = entry.endpoint->options();
                wire = entry.endpoint->supportsWire();
            }
            list.push_back(InspectRpcEntry{
                    .name         = name,
                    .ownerKey     = entry.ownerKey,
                    .visibility   = opts.visibility,
                    .exposure     = opts.exposure,
                    .execution    = opts.execution,
                    .supportsWire = wire,
            });
        }
    }
    return out;
}

} // namespace CloverNT::Core::Subsystems
