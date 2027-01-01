#include <CloverNT/Core/Platform/NativeImage.hpp>

#include <filesystem>
#include <string_view>

namespace CloverNT::Core::Platform {

auto LoadNativeImage(Utils::DynamicLibrary& library,
                     std::string_view,
                     std::filesystem::path const& entryPath,
                     std::filesystem::path const& pluginDirectory) -> Expected<std::filesystem::path> {
    if (auto loaded = library.load(entryPath, pluginDirectory); !loaded) {
        return Unexpected(loaded.error());
    }
    return std::filesystem::path{};
}

void DiscardNativeImage(std::filesystem::path const&) noexcept {}

auto StageRendererNativeImage(std::string_view,
                              std::filesystem::path const& rendererEntryPath,
                              std::filesystem::path const&) -> Expected<StagedRendererImage> {
    std::error_code ec;
    auto            canonical = std::filesystem::weakly_canonical(rendererEntryPath, ec);
    return StagedRendererImage{
            .entryPath      = !ec && !canonical.empty() ? std::move(canonical) : rendererEntryPath,
            .imageDirectory = {},
    };
}

void DiscardRendererNativeImage(std::filesystem::path const&) noexcept {}

} // namespace CloverNT::Core::Platform
