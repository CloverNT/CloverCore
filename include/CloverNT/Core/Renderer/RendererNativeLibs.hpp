#pragma once

#include <CloverNT/API/Macros.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Renderer {

inline constexpr std::size_t kRendererNativeLibsShmSize = std::size_t{256} * 1024u;

enum class RendererLoadStage : std::uint8_t {
    Early = 0,
    Ready = 1,
};

inline constexpr std::uint32_t kRendererPluginFlagBindShim = 1u << 0;

struct RendererHostSnapshot {
    std::uint32_t mainPid{0};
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

struct RendererPluginRecord {
    std::string           name;
    std::string           ownerKey;
    std::string           version;
    std::filesystem::path entryPath;
    std::filesystem::path stagedPath;
    std::filesystem::path pluginDir;
    RendererLoadStage     loadStage{RendererLoadStage::Ready};
    std::uint32_t         flags{kRendererPluginFlagBindShim};
    std::uint64_t         generation{1};
};

struct RendererNativeManifest {
    std::uint64_t                     generation{0};
    RendererHostSnapshot              host;
    std::vector<RendererPluginRecord> plugins;
};

[[nodiscard]] CloverNT_API auto RendererNativeLibsShmName(std::uint32_t mainPid) -> std::string;

CloverNT_API auto PublishRendererNativeManifest(const RendererNativeManifest& manifest) -> std::uint64_t;

CloverNT_API void ClearRendererNativeManifest() noexcept;

[[nodiscard]] CloverNT_API auto ReadRendererNativeManifest(std::uint32_t mainPidOverride = 0)
        -> std::optional<RendererNativeManifest>;

} // namespace CloverNT::Core::Renderer
