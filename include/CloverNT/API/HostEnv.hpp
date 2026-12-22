#pragma once

#include <CloverNT/API/Macros.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace CloverNT::Host {

enum class RuntimeMode : std::uint8_t {
    Desktop  = 0,
    Headless = 1,
};

struct EnvironmentInfo {
    std::string mode;       // "desktop" | "headless"
    bool        hasUI{};    // true in desktop mode
    std::string platform;   // "windows" | "linux" | "macos"
    std::string arch;       // "x64" | "arm64"
    std::string qqVersion;  // extracted runtime QQNT version
    std::string buildId;    // extracted runtime QQNT build identifier
    std::string appId;      // extracted runtime QQNT desktop AppID
    std::string qua;        // extracted runtime QQNT desktop QUA
    std::string coreDir;    // CloverCore directory
    std::string pluginsDir; // plugins root directory
    std::string configDir;  // unified configuration root directory (<root>/config)
    std::string dataDir;    // persistent data root directory (<root>/data)
    std::string logsDir;    // logs root directory (<root>/logs)
    std::string appDir;     // QQNT app directory
    std::string nodeVersion;
    std::string uvVersion;
};

CloverNT_API void               RegisterHostModule(ModuleHandle module) noexcept;
[[nodiscard]] CloverNT_API auto ResolveHostSymbol(const char* name) noexcept -> void*;
[[nodiscard]] CloverNT_API auto GetRuntimeMode() noexcept -> RuntimeMode;
[[nodiscard]] CloverNT_API auto GetRuntimeModeName() noexcept -> std::string_view;
[[nodiscard]] CloverNT_API bool IsHeadless() noexcept;
[[nodiscard]] CloverNT_API bool HasUI() noexcept;
[[nodiscard]] CloverNT_API auto GetCapabilities() noexcept -> std::uint32_t;
[[nodiscard]] CloverNT_API bool IsEventLogEnabled() noexcept;

[[nodiscard]] CloverNT_API auto GetPhase() -> std::string;
CloverNT_API void               SetPhase(std::string_view newPhase) noexcept;

[[nodiscard]] CloverNT_API auto GetAppId() -> std::string;
[[nodiscard]] CloverNT_API auto GetQua() -> std::string;
[[nodiscard]] CloverNT_API auto GetConfigDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto GetDataDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto GetLogsDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto GetPluginsDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto GetPluginConfigDirectory(std::string_view pluginName) -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto GetPluginDataDirectory(std::string_view pluginName) -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto GetEnvironment(std::string_view coreDirOverride = {}) -> EnvironmentInfo;

} // namespace CloverNT::Host
