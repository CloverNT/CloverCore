#pragma once

#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/MixedPlugin.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Utils/DynamicLibrary.hpp>

#include <filesystem>
#include <vector>

namespace CloverNT::Utils::Detail {

struct DynamicLibraryAccess {
    static void releaseWithoutClose(DynamicLibrary& library) noexcept {
        library.releaseWithoutClose();
    }
};

} // namespace CloverNT::Utils::Detail

namespace CloverNT::Plugin::Detail {

struct PluginAccess {
    static void setState(Plugin& plugin, const PluginState state) noexcept {
        plugin.setState(state);
    }

    static void setUnloadable(Plugin& plugin, const bool unloadable) noexcept {
        plugin.setUnloadable(unloadable);
    }

    [[nodiscard]] static auto subPlugins(MixedPlugin& mixed) noexcept -> std::vector<PluginPtr>& {
        return mixed.mSubPlugins;
    }

    [[nodiscard]] static auto subPlugins(const MixedPlugin& mixed) noexcept -> const std::vector<PluginPtr>& {
        return mixed.mSubPlugins;
    }

    [[nodiscard]] static auto library(NativePlugin& plugin) noexcept -> Utils::DynamicLibrary& {
        return plugin.mLibrary;
    }

    [[nodiscard]] static auto loadCallback(NativePlugin& plugin) noexcept -> NativePlugin::Callback& {
        return plugin.mLoadCallback;
    }

    [[nodiscard]] static auto loadCallback(const NativePlugin& plugin) noexcept -> NativePlugin::Callback {
        return plugin.mLoadCallback;
    }

    [[nodiscard]] static auto imageDirectory(NativePlugin& plugin) noexcept -> std::filesystem::path& {
        return plugin.mImageDirectory;
    }

    [[nodiscard]] static auto rendererEntryPath(NativePlugin& plugin) noexcept
            -> std::optional<std::filesystem::path>& {
        return plugin.mRendererEntryPath;
    }

    [[nodiscard]] static auto rendererStagedPath(NativePlugin& plugin) noexcept
            -> std::optional<std::filesystem::path>& {
        return plugin.mRendererStagedPath;
    }

    [[nodiscard]] static auto rendererImageDirectory(NativePlugin& plugin) noexcept -> std::filesystem::path& {
        return plugin.mRendererImageDirectory;
    }

    [[nodiscard]] static auto rendererGeneration(NativePlugin& plugin) noexcept -> std::uint64_t& {
        return plugin.mRendererGeneration;
    }

    static void setRegistrationOpen(NativePlugin& plugin, const bool open) noexcept {
        plugin.mRegistrationOpen = open;
    }
};

} // namespace CloverNT::Plugin::Detail
