#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace CloverNT::Core::Renderer {

inline constexpr std::size_t kRendererNativeLibsShmSize = std::size_t{64} * 1024u;

[[nodiscard]] auto RendererNativeLibsShmName(std::uint32_t mainPid) -> std::string;

void PublishRendererNativeLibs(std::span<const std::filesystem::path> paths);

void ClearRendererNativeLibs() noexcept;

[[nodiscard]] auto ReadRendererNativeLibs(std::uint32_t mainPidOverride = 0) -> std::vector<std::filesystem::path>;

} // namespace CloverNT::Core::Renderer
