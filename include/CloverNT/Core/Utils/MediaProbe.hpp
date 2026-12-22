#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace CloverNT::Core::Utils {

struct ImageInspection {
    std::int32_t width{};
    std::int32_t height{};
    std::int32_t ntPicType{1000}; // 1000=JPEG, 1001=PNG, 1002=WebP, 1005=BMP, 2000=GIF, 2001=APNG
    std::string  extension{"jpg"};
    bool         isAnimated{false};
    bool         valid{false};
};

struct AudioInspection {
    std::int32_t                 durationSeconds{};
    std::string                  format; // "silk" | "amr" | "wav" | "ogg" | "mp3"
    std::array<std::int32_t, 16> waveAmplitudes{};
    bool                         valid{false};
};

struct VideoInspection {
    std::int32_t durationSeconds{};
    std::int32_t width{};
    std::int32_t height{};
    bool         valid{false};
};

[[nodiscard]] auto InspectImage(std::span<const std::uint8_t> data) -> ImageInspection;
[[nodiscard]] auto InspectImageFile(const std::filesystem::path& path) -> ImageInspection;

[[nodiscard]] auto InspectAudio(std::span<const std::uint8_t> data) -> AudioInspection;
[[nodiscard]] auto InspectAudioFile(const std::filesystem::path& path) -> AudioInspection;

[[nodiscard]] auto InspectVideo(std::span<const std::uint8_t> data) -> VideoInspection;
[[nodiscard]] auto InspectVideoFile(const std::filesystem::path& path) -> VideoInspection;

} // namespace CloverNT::Core::Utils
