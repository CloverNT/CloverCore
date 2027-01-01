#pragma once

#include <CloverNT/API/LibraryEntrypoint.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Renderer/ContextView.hpp>
#include <CloverNT/API/Renderer/RendererPlugin.hpp>
#include <CloverNT/API/Renderer/RendererPluginBase.hpp>

#include <concepts>
#include <cstdint>

namespace CloverNT::Renderer::Detail {

template <class T>
concept LoadableRendererPlugin = requires(T value) {
    { value.load() } -> std::same_as<bool>;
};

template <class T>
concept ContextReadyAwareRendererPlugin = requires(T value, ContextView& ctx) {
    { value.onContextReady(ctx) } -> std::same_as<void>;
};

template <class T>
concept ContextUnloadAwareRendererPlugin = requires(T value, ContextView& ctx) {
    { value.onContextUnload(ctx) } -> std::same_as<void>;
};

template <class T>
concept UnloadableWithReasonRendererPlugin = requires(T value, UnloadReason reason) {
    { value.unload(reason) } -> std::same_as<bool>;
};

template <class T>
concept UnloadableRendererPlugin = requires(T value) {
    { value.unload() } -> std::same_as<bool>;
};

template <class T>
void BindRendererPlugin(T& plugin, RendererPlugin& self) noexcept {
    if constexpr (std::derived_from<T, RendererPluginBase>) {
        plugin.bindSelf(self);
    } else {
        (void) plugin;
        (void) self;
    }
}

template <class T>
void UnbindRendererPlugin(T& plugin) noexcept {
    if constexpr (std::derived_from<T, RendererPluginBase>) {
        plugin.clearSelf();
    } else {
        (void) plugin;
    }
}

template <class T>
bool InvokeRendererUnload(T& plugin, const UnloadReason reason) {
    if constexpr (UnloadableWithReasonRendererPlugin<T>) {
        return plugin.unload(reason);
    } else if constexpr (UnloadableRendererPlugin<T>) {
        (void) reason;
        return plugin.unload();
    } else {
        (void) plugin;
        (void) reason;
        return true;
    }
}

template <class T>
void WireRendererLifecycleHooks(T& plugin, RendererPlugin& self) {
    if constexpr (ContextReadyAwareRendererPlugin<T>) {
        self.onContextReady([&plugin](ContextView& ctx) { plugin.onContextReady(ctx); });
    }
    if constexpr (ContextUnloadAwareRendererPlugin<T>) {
        self.onContextUnload([&plugin](ContextView& ctx) { plugin.onContextUnload(ctx); });
    }
    self.onUnload([&plugin](const UnloadReason reason) -> bool { return InvokeRendererUnload(plugin, reason); });
}

} // namespace CloverNT::Renderer::Detail

// NOLINTBEGIN(bugprone-macro-parentheses)
#define CloverNT_REGISTER_RENDERER_PLUGIN(TYPE)                                                                        \
    CloverNT_PLUGIN_DSO_ATEXIT() namespace {                                                                           \
        TYPE& CloverNtRendererPluginInstance() {                                                                       \
            static TYPE instance{};                                                                                    \
            return instance;                                                                                           \
        }                                                                                                              \
    }                                                                                                                  \
    extern "C" CloverNT_EXPORT bool clovernt_renderer_plugin_load(::CloverNT::Renderer::RendererPlugin& self,          \
                                                                  const ::std::uint32_t                 abiVersion) {  \
        static_assert(::CloverNT::Renderer::Detail::LoadableRendererPlugin<TYPE>,                                      \
                      "CloverNT_REGISTER_RENDERER_PLUGIN requires the plugin type to define `bool load()`");           \
        if (abiVersion != ::CloverNT::Renderer::kRendererAbiVersion) {                                                 \
            return false;                                                                                              \
        }                                                                                                              \
        auto& instance = CloverNtRendererPluginInstance();                                                             \
        ::CloverNT::Renderer::Detail::BindRendererPlugin(instance, self);                                              \
        self.deferCleanup([&instance]() noexcept { ::CloverNT::Renderer::Detail::UnbindRendererPlugin(instance); });   \
        ::CloverNT::Renderer::Detail::WireRendererLifecycleHooks(instance, self);                                      \
        return instance.load();                                                                                        \
    }

#define CloverNT_REGISTER_RENDERER_ENTRYPOINT(SELF_PARAM)                                                              \
    CloverNT_PLUGIN_DSO_ATEXIT() static bool CloverNtRendererPluginEntry(                                              \
            ::CloverNT::Renderer::RendererPlugin& SELF_PARAM);                                                         \
    extern "C" CloverNT_EXPORT bool clovernt_renderer_plugin_load(::CloverNT::Renderer::RendererPlugin& self,          \
                                                                  const ::std::uint32_t                 abiVersion) {  \
        if (abiVersion != ::CloverNT::Renderer::kRendererAbiVersion) {                                                 \
            return false;                                                                                              \
        }                                                                                                              \
        return CloverNtRendererPluginEntry(self);                                                                      \
    }                                                                                                                  \
    static bool CloverNtRendererPluginEntry(::CloverNT::Renderer::RendererPlugin& SELF_PARAM)
// NOLINTEND(bugprone-macro-parentheses)
