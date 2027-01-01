#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Utils/DynamicLibrary.hpp>

#include <filesystem>
#include <string_view>

namespace CloverNT::Core::Platform {

struct StagedRendererImage {
    std::filesystem::path entryPath;
    std::filesystem::path imageDirectory;
};

[[nodiscard]] auto LoadNativeImage(Utils::DynamicLibrary&       library,
                                   std::string_view             pluginName,
                                   std::filesystem::path const& entryPath,
                                   std::filesystem::path const& pluginDirectory) -> Expected<std::filesystem::path>;

void DiscardNativeImage(std::filesystem::path const& imageDirectory) noexcept;

[[nodiscard]] auto StageRendererNativeImage(std::string_view             pluginName,
                                            std::filesystem::path const& rendererEntryPath,
                                            std::filesystem::path const& pluginDirectory)
        -> Expected<StagedRendererImage>;

void DiscardRendererNativeImage(std::filesystem::path const& imageDirectory) noexcept;

} // namespace CloverNT::Core::Platform
