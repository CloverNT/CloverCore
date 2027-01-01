#pragma once

#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Renderer/RendererPlugin.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string_view>
#include <utility>

namespace CloverNT {
class Logger;
namespace Plugin {
    struct Manifest;
} // namespace Plugin
} // namespace CloverNT

namespace CloverNT::Renderer {

class CloverNT_API RendererPluginBase {
public:
    RendererPluginBase()  = default;
    ~RendererPluginBase() = default;

    RendererPluginBase(const RendererPluginBase&)            = delete;
    RendererPluginBase& operator=(const RendererPluginBase&) = delete;
    RendererPluginBase(RendererPluginBase&&)                 = delete;
    RendererPluginBase& operator=(RendererPluginBase&&)      = delete;

    void bindSelf(RendererPlugin& plugin) noexcept;
    void clearSelf() noexcept;

protected:
    [[nodiscard]] auto self() const -> RendererPlugin&;
    [[nodiscard]] auto logger() const -> Logger&;
    [[nodiscard]] auto name() const -> std::string_view;
    [[nodiscard]] auto ownerKey() const -> std::string;
    [[nodiscard]] auto manifest() const -> Plugin::Manifest const&;
    [[nodiscard]] auto directory() const -> std::filesystem::path const&;
    [[nodiscard]] auto entryPath() const -> std::filesystem::path const&;
    [[nodiscard]] auto stagedPath() const -> std::filesystem::path const&;
    [[nodiscard]] auto dataDir() const -> std::filesystem::path;
    [[nodiscard]] auto configDir() const -> std::filesystem::path;
    [[nodiscard]] auto mainPid() const -> std::uint32_t;
    [[nodiscard]] auto rendererPid() const -> std::uint32_t;
    [[nodiscard]] auto runtimeInfo() const -> RendererRuntimeInfo const&;
    [[nodiscard]] auto env() const -> Host::EnvironmentInfo;
    [[nodiscard]] auto bridge() const -> RendererBridgeFacade;
    [[nodiscard]] auto v8() const -> RendererV8Facade;
    [[nodiscard]] bool isOnV8Thread() const;
    [[nodiscard]] bool postToV8Thread(std::function<void()> task) const;
    void               deferCleanup(std::function<void()> cleanup) const;

    template <class EventBusT = Event::EventBus>
    [[nodiscard]] auto events() const -> RendererEventsFacade<EventBusT> {
        return self().events<EventBusT>();
    }

    template <class InlineT = JsHook::Inline, class PatchT = JsHook::Patch>
    [[nodiscard]] auto jsHook() const -> RendererJsHookFacade<InlineT, PatchT> {
        return self().jsHook<InlineT, PatchT>();
    }

    template <class T>
    [[nodiscard]] auto config(T defaults = {}) const -> Expected<T> {
        return self().config<T>(std::move(defaults));
    }

private:
    RendererPlugin* mSelf{nullptr};
};

} // namespace CloverNT::Renderer
