#pragma once

#include <concepts>

#include <CloverNT/API/LibraryEntrypoint.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/PluginBase.hpp>

namespace CloverNT::Plugin::Detail {

template <class T>
concept LoadablePlugin = requires(T value) {
    { value.load() } -> std::same_as<bool>;
};

template <class T>
concept UnloadablePlugin = requires(T value) {
    { value.unload() } -> std::same_as<bool>;
};

template <class T>
void BindPlugin(T& plugin, NativePlugin& self) {
    if constexpr (std::derived_from<T, PluginBase>) {
        plugin.bindSelf(self);
    } else {
        (void) self;
    }
}

template <class T>
void UnbindPlugin(T& plugin) {
    if constexpr (std::derived_from<T, PluginBase>) {
        plugin.clearSelf();
    } else {
        (void) plugin;
    }
}

template <class T>
bool InvokeUnload(T& plugin) {
    if constexpr (UnloadablePlugin<T>) {
        return plugin.unload();
    } else {
        (void) plugin;
        return true;
    }
}

} // namespace CloverNT::Plugin::Detail

#define CloverNT_REGISTER_PLUGIN(TYPE)                                                                                 \
    CloverNT_PLUGIN_DSO_ATEXIT() namespace {                                                                           \
        TYPE& CloverNtPluginInstance() {                                                                               \
            static TYPE instance{};                                                                                    \
            return instance;                                                                                           \
        }                                                                                                              \
        [[maybe_unused]] bool CloverNtPluginUnloadThunk() {                                                            \
            auto&      instance = CloverNtPluginInstance();                                                            \
            const bool ok       = ::CloverNT::Plugin::Detail::InvokeUnload(instance);                                  \
            if (ok) {                                                                                                  \
                ::CloverNT::Plugin::Detail::UnbindPlugin(instance);                                                    \
            }                                                                                                          \
            return ok;                                                                                                 \
        }                                                                                                              \
    }                                                                                                                  \
    extern "C" CloverNT_EXPORT bool clovernt_plugin_load(::CloverNT::Plugin::NativePlugin& self) {                     \
        static_assert(::CloverNT::Plugin::Detail::LoadablePlugin<TYPE>,                                                \
                      "CloverNT_REGISTER_PLUGIN requires the plugin type to define `bool load()`");                    \
        auto& instance = CloverNtPluginInstance();                                                                     \
        ::CloverNT::Plugin::Detail::BindPlugin(instance, self);                                                        \
        bool clovernt_plugin_loaded = false;                                                                           \
        try {                                                                                                          \
            clovernt_plugin_loaded = instance.load();                                                                  \
        } catch (...) {                                                                                                \
            ::CloverNT::Plugin::Detail::UnbindPlugin(instance);                                                        \
            throw;                                                                                                     \
        }                                                                                                              \
        if (!clovernt_plugin_loaded) {                                                                                 \
            ::CloverNT::Plugin::Detail::UnbindPlugin(instance);                                                        \
            return false;                                                                                              \
        }                                                                                                              \
        if constexpr (::CloverNT::Plugin::Detail::UnloadablePlugin<TYPE>) {                                            \
            ::CloverNT::Plugin::Detail::SetUnloadHandler(self, &CloverNtPluginUnloadThunk);                            \
        }                                                                                                              \
        return true;                                                                                                   \
    }
