#pragma once

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>

#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace CloverNT::Core::Subsystems {

using JsThreadPoster     = std::function<bool(std::function<void()>)>;
using IsOnJsThreadFn     = std::function<bool()>;
using RendererStreamSink = std::function<void(Bridge::BridgeHandleId, std::span<const Bridge::Detail::StreamItemPtr>)>;

class CloverNT_TYPE_VISIBLE IBridgeTransport {
public:
    virtual ~IBridgeTransport() = default;

    [[nodiscard]] virtual bool postToJsThread(std::function<void()> task) const                                  = 0;
    [[nodiscard]] virtual bool hasJsThreadDispatcher() const noexcept                                            = 0;
    [[nodiscard]] virtual bool isOnJsThread() const noexcept                                                     = 0;
    [[nodiscard]] virtual bool postToWorkerPool(std::function<void()> task)                                      = 0;
    virtual void               dispatchRendererBatch(Bridge::BridgeHandleId                         subId,
                                                     std::span<const Bridge::Detail::StreamItemPtr> batch) const = 0;
};

[[nodiscard]] inline auto EffectiveOwnerKey(const std::string_view rawOwner) -> std::string {
    return rawOwner.empty() ? std::string("CloverCore") : std::string(rawOwner);
}

[[nodiscard]] inline auto LogicalPluginOf(const std::string_view ownerOrPlugin) -> std::string {
    if (ownerOrPlugin.empty()) {
        return "CloverCore";
    }
    return std::string(CloverNT::Plugin::Detail::LogicalNameOf(ownerOrPlugin));
}

[[nodiscard]] inline auto ResolveTargetLogicalPlugin(const std::string_view callerOwnerKey,
                                                     const std::string_view targetPlugin) -> std::string {
    if (!targetPlugin.empty()) {
        return LogicalPluginOf(targetPlugin);
    }
    return LogicalPluginOf(EffectiveOwnerKey(callerOwnerKey));
}

[[nodiscard]] inline bool CanCallerAccess(const std::string_view   callerOwnerKey,
                                          const std::string_view   targetLogicalPlugin,
                                          const Bridge::Visibility visibility) noexcept {
    const auto callerLogical = CloverNT::Plugin::Detail::LogicalNameOf(
            callerOwnerKey.empty() ? std::string_view{"CloverCore"} : callerOwnerKey);
    if (callerLogical == "CloverCore" || callerLogical == targetLogicalPlugin) {
        return true;
    }
    return visibility == Bridge::Visibility::Public;
}

[[nodiscard]] inline bool OwnerMatchesClearTarget(const std::string_view entryOwnerKey,
                                                  const std::string_view clearKey) noexcept {
    if (clearKey.empty()) {
        return false;
    }
    if (entryOwnerKey == clearKey) {
        return true;
    }
    if (!clearKey.contains(CloverNT::Plugin::Detail::kSubUnitSeparator)) {
        return CloverNT::Plugin::Detail::LogicalNameOf(entryOwnerKey) == clearKey;
    }
    return false;
}

[[nodiscard]] inline auto ValidateEndpointName(const std::string_view name) -> Expected<void> {
    if (name.empty()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                         "bridge endpoint name cannot be empty");
    }
    return {};
}

} // namespace CloverNT::Core::Subsystems
