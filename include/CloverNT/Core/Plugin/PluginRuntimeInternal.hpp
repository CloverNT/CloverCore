#pragma once

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Command/CommandRegistry.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/MixedPlugin.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/JsHost/JsRuntime.hpp>
#include <CloverNT/Core/Platform/NativeImage.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Core/Plugin/PluginAccess.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Plugin/PluginResolver.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace CloverNT::Core::Plugin::Internal {

using CloverNT::Plugin::Detail::PluginAccess;
using CloverNT::Utils::Detail::DynamicLibraryAccess;
using Resolver::kCorePluginName;

[[nodiscard]] auto CurrentPluginTls() noexcept -> std::weak_ptr<CloverNT::Plugin::Plugin>&;

class CurrentPluginScope final {
public:
    explicit CurrentPluginScope(const std::shared_ptr<CloverNT::Plugin::Plugin>& plugin)
        : mPrevious(CurrentPluginTls()) {
        CurrentPluginTls() = plugin;
    }

    CurrentPluginScope(CurrentPluginScope const&)                    = delete;
    auto operator=(CurrentPluginScope const&) -> CurrentPluginScope& = delete;

    ~CurrentPluginScope() {
        CurrentPluginTls() = mPrevious;
    }

private:
    std::weak_ptr<CloverNT::Plugin::Plugin> mPrevious;
};

[[nodiscard]] inline auto GetLogger() -> Logger& {
    return CoreLogger();
}

inline void LogInfo(std::string const& message) {
    GetLogger().info("{}", message);
}

inline void LogError(std::string const& message) {
    GetLogger().error("{}", message);
}

inline void AppendError(std::vector<std::string>& errors, std::string message) {
    errors.emplace_back(std::move(message));
}

[[nodiscard]] auto           SplitNamespace(std::string_view full) -> std::pair<std::string_view, std::string_view>;
[[nodiscard]] auto           CategoryOf(std::string_view type) -> std::string_view;
[[nodiscard]] constexpr bool IsBuiltinCategory(const std::string_view category) noexcept {
    return category == "clover" || category == "cloverjs" || category == "clovermixed";
}
[[nodiscard]] constexpr bool IsReservedLoaderId(const std::string_view id) noexcept {
    return id == "raw" || id == "native" || id == "js" || id == "mixed" || IsBuiltinCategory(id);
}

[[nodiscard]] auto JoinErrors(std::vector<std::string> const& errors) -> std::string;
[[nodiscard]] auto RequireHookRuntime() -> Expected<Subsystems::SubsystemRef<Subsystems::HookRuntime>>;
[[nodiscard]] auto PluginLabel(std::string_view name, std::optional<CloverNT::Plugin::Version> const& version)
        -> std::string;
[[nodiscard]] bool RunsInModuleOf(const void* addressInModule);

[[nodiscard]] auto ValidateNativeEntry(std::string const& relative, std::filesystem::path const& directory)
        -> Expected<std::filesystem::path>;
[[nodiscard]] auto MakeJsPlugin(CloverNT::Plugin::Manifest manifest, std::filesystem::path const& pluginDirectory)
        -> Expected<std::shared_ptr<CloverNT::Plugin::JsPlugin>>;
[[nodiscard]] auto MakeUnitManifest(CloverNT::Plugin::Manifest const&   rootManifest,
                                    PluginRuntime::SubPluginSpec const& spec) -> CloverNT::Plugin::Manifest;
[[nodiscard]] auto MakeUnitDescriptor(std::string_view                    pluginName,
                                      std::string_view                    ownerKey,
                                      std::filesystem::path const&        directory,
                                      CloverNT::Plugin::Manifest const&   unitManifest,
                                      PluginRuntime::SubPluginSpec const& spec)
        -> CloverNT::Plugin::PluginUnitDescriptor;
[[nodiscard]] auto ActivePlatformUnits(std::vector<PluginRuntime::SubPluginSpec> const& specs)
        -> std::vector<PluginRuntime::SubPluginSpec>;
[[nodiscard]] auto
ValidateHotManifest(CloverNT::Plugin::Manifest const&                                                    manifest,
                    std::map<std::string, std::shared_ptr<CloverNT::Plugin::Plugin>, std::less<>> const& loadedPlugins,
                    std::string_view ignoreSelf = {}) -> Expected<void>;

} // namespace CloverNT::Core::Plugin::Internal
