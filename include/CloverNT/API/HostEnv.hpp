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
    std::string platform;   // "windows" | "linux"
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

[[nodiscard]] CloverNT_API auto resolveHostSymbol(const char* name) noexcept -> void*;
[[nodiscard]] CloverNT_API auto runtimeMode() noexcept -> RuntimeMode;
[[nodiscard]] CloverNT_API auto runtimeModeName() noexcept -> std::string_view;
[[nodiscard]] CloverNT_API bool isHeadless() noexcept;
[[nodiscard]] CloverNT_API bool hasUI() noexcept;
[[nodiscard]] CloverNT_API auto capabilities() noexcept -> std::uint32_t;
[[nodiscard]] CloverNT_API bool eventLogEnabled() noexcept;

[[nodiscard]] CloverNT_API auto phase() -> std::string;
CloverNT_API void               setPhase(std::string_view newPhase) noexcept;

[[nodiscard]] CloverNT_API auto appId() -> std::string;
[[nodiscard]] CloverNT_API auto qua() -> std::string;
[[nodiscard]] CloverNT_API auto configDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto dataDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto logsDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto pluginsDirectory() -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto pluginConfigDirectory(std::string_view pluginName) -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto pluginDataDirectory(std::string_view pluginName) -> std::filesystem::path;
[[nodiscard]] CloverNT_API auto environment(std::string_view coreDirOverride = {}) -> EnvironmentInfo;

} // namespace CloverNT::Host
