#pragma once

#include <CloverNT/API/Events/EventTopic.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Renderer/ContextView.hpp>
#include <CloverNT/API/Renderer/RendererBridge.hpp>
#include <CloverNT/API/Renderer/RendererV8.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT {
class Logger;
namespace Event {
    class EventBus;
} // namespace Event
namespace JsHook {
    struct Inline;
    struct Patch;
} // namespace JsHook
} // namespace CloverNT

namespace CloverNT::Renderer {

inline constexpr std::uint32_t kRendererAbiVersion = 1u;

struct RendererRuntimeInfo {
    std::uint32_t mainPid{};
    std::uint32_t rendererPid{};
    std::string   mode;
    std::string   platform;
    std::string   arch;
    std::string   qqVersion;
    std::string   buildId;
    std::string   appId;
    std::string   qua;
    std::string   coreDir;
    std::string   pluginsDir;
    std::string   configDir;
    std::string   dataDir;
    std::string   logsDir;
    std::string   appDir;
};

template <class EventBusT>
class RendererEventsFacade final {
public:
    explicit RendererEventsFacade(std::string ownerKey) noexcept : mOwnerKey(std::move(ownerKey)) {}

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto on(Callback&&                 callback,
                          const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template on<Topic>(std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    auto listen(Callback&& callback, const Event::EventPriority priority = Event::EventPriority::Normal) const
            -> Expected<std::uint64_t> {
        auto sub = on<Topic>(std::forward<Callback>(callback), priority);
        if (!sub) {
            return Unexpected(std::move(sub).error());
        }
        return sub->release();
    }

    template <class Callback>
    [[nodiscard]] auto on(const std::string_view     topic,
                          Callback&&                 callback,
                          const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::on(topic, std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto once(Callback&&                 callback,
                            const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template once<Topic>(std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto monitor(Callback&& callback) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template monitor<Topic>(std::forward<Callback>(callback), mOwnerKey);
    }

    template <class... Args>
    auto emit(const std::string_view topic, Args&&... args) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::emit(topic, std::forward<Args>(args)...);
    }

private:
    std::string mOwnerKey;
};

template <class InlineT, class PatchT>
class RendererJsHookFacade final {
public:
    explicit RendererJsHookFacade(std::string ownerKey) noexcept : mOwnerKey(std::move(ownerKey)) {}

    template <class... Args>
    [[nodiscard]] auto inlineHook(Args&&... args) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return InlineT::Create(std::forward<Args>(args)...);
    }

    template <class Sig, class... Args>
    [[nodiscard]] auto inlineHook(Args&&... args) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return InlineT::template Create<Sig>(std::forward<Args>(args)...);
    }

    template <class... Args>
    [[nodiscard]] auto patch(Args&&... args) const {
        const Plugin::ScopedOwnerPlugin guard(mOwnerKey);
        return PatchT::Create(std::forward<Args>(args)...);
    }

private:
    std::string mOwnerKey;
};

namespace Detail {
    struct RendererPluginAccess;
} // namespace Detail

class CloverNT_API RendererPlugin : public Plugin::Plugin {
public:
    using EntryCallback   = bool (*)(RendererPlugin&, std::uint32_t);
    using ContextCallback = std::function<void(ContextView&)>;
    using UnloadCallback  = std::function<bool(UnloadReason)>;

    RendererPlugin(::CloverNT::Plugin::Manifest manifest,
                   std::filesystem::path        directory,
                   std::filesystem::path        entryPath,
                   std::filesystem::path        stagedPath,
                   RendererRuntimeInfo          runtimeInfo,
                   std::uint64_t                generation,
                   void*                        nativeHandle);
    ~RendererPlugin() override;

    [[nodiscard]] static auto current() -> std::shared_ptr<RendererPlugin>;

    [[nodiscard]] auto  directory() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] auto  entryPath() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] auto  stagedPath() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] auto  dataDir() const -> std::filesystem::path;
    [[nodiscard]] auto  configDir() const -> std::filesystem::path;
    [[nodiscard]] void* nativeHandle() const noexcept;
    [[nodiscard]] auto  mainPid() const noexcept -> std::uint32_t;
    [[nodiscard]] auto  rendererPid() const noexcept -> std::uint32_t;
    [[nodiscard]] auto  runtimeInfo() const noexcept -> RendererRuntimeInfo const&;
    [[nodiscard]] auto  env() const -> Host::EnvironmentInfo;
    [[nodiscard]] auto  generation() const noexcept -> std::uint64_t;

    [[nodiscard]] auto logger() const -> Logger&;

    [[nodiscard]] auto bridge() const -> RendererBridgeFacade {
        return RendererBridgeFacade{ownerKey(), std::string(name())};
    }

    [[nodiscard]] auto v8() const -> RendererV8Facade {
        return RendererV8Facade{ownerKey(), std::string(name())};
    }

    template <class EventBusT = Event::EventBus>
    [[nodiscard]] auto events() const -> RendererEventsFacade<EventBusT> {
        return RendererEventsFacade<EventBusT>{ownerKey()};
    }

    template <class InlineT = JsHook::Inline, class PatchT = JsHook::Patch>
    [[nodiscard]] auto jsHook() const -> RendererJsHookFacade<InlineT, PatchT> {
        return RendererJsHookFacade<InlineT, PatchT>{ownerKey()};
    }

    template <class T>
    [[nodiscard]] auto config(T defaults = {}) const -> Expected<T> {
        return bridge().fetchConfig<T>(std::move(defaults));
    }

    [[nodiscard]] bool isOnV8Thread() const noexcept;
    [[nodiscard]] bool postToV8Thread(std::function<void()> task) const;

    void deferCleanup(std::function<void()> cleanup) const;
    void onContextReady(ContextCallback callback) const;
    void onContextUnload(ContextCallback callback) const;
    void onUnload(UnloadCallback callback) const;
    void onUnload(std::function<bool()> callback) const;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;

    friend struct Detail::RendererPluginAccess;
};

using RendererPluginPtr = std::shared_ptr<RendererPlugin>;

} // namespace CloverNT::Renderer
