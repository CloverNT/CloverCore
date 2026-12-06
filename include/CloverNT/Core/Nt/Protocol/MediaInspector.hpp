#pragma once

#include <CloverNT/API/Expected.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::NtEngine {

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

struct FileHashSummary {
    std::int64_t fileSize{};
    std::string  md5Hex;
    std::string  sha1Hex;
};

[[nodiscard]] inline auto nowUnixSeconds() noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
}

[[nodiscard]] inline auto nowEpochMillis() noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
}

[[nodiscard]] inline auto formatUserAvatarUrl(const std::int64_t userUin, const std::int32_t size = 640)
        -> std::string {
    return std::format("https://q1.qlogo.cn/g?b=qq&nk={}&s={}", userUin, size);
}

[[nodiscard]] inline auto formatGroupAvatarUrl(const std::int64_t groupId, const std::int32_t size = 640)
        -> std::string {
    return std::format("https://p.qlogo.cn/gh/{}/{}/{}/", groupId, groupId, size);
}

[[nodiscard]] auto md5Bytes(std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 16>;
[[nodiscard]] auto md5Hex(std::span<const std::uint8_t> data) -> std::string;
[[nodiscard]] auto md5StringHex(std::string_view text) -> std::string;
[[nodiscard]] auto md5FileHex(const std::filesystem::path& path) -> Expected<std::string>;

[[nodiscard]] auto sha1Bytes(std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 20>;
[[nodiscard]] auto sha1Hex(std::span<const std::uint8_t> data) -> std::string;
[[nodiscard]] auto sha1FileHex(const std::filesystem::path& path) -> Expected<std::string>;

[[nodiscard]] auto hashFileStream(const std::filesystem::path& path) -> Expected<FileHashSummary>;

[[nodiscard]] auto bytesToHex(std::span<const std::uint8_t> bytes, bool upper = false) -> std::string;
[[nodiscard]] auto hexToBytes(std::string_view hex) -> std::vector<std::uint8_t>;

[[nodiscard]] auto base64Encode(std::span<const std::uint8_t> bytes) -> std::string;
[[nodiscard]] auto base64Decode(std::string_view encoded) -> Expected<std::vector<std::uint8_t>>;

[[nodiscard]] auto computeBkn(std::string_view skey) noexcept -> std::int64_t;

[[nodiscard]] auto inspectImage(std::span<const std::uint8_t> data) -> ImageInspection;
[[nodiscard]] auto inspectImageFile(const std::filesystem::path& path) -> ImageInspection;

[[nodiscard]] auto inspectAudio(std::span<const std::uint8_t> data) -> AudioInspection;
[[nodiscard]] auto inspectAudioFile(const std::filesystem::path& path) -> AudioInspection;

[[nodiscard]] auto inspectVideo(std::span<const std::uint8_t> data) -> VideoInspection;
[[nodiscard]] auto inspectVideoFile(const std::filesystem::path& path) -> VideoInspection;

[[nodiscard]] auto renderPngQrToTerminal(std::span<const std::uint8_t> pngBytes) -> Expected<std::string>;

} // namespace CloverNT::Core::NtEngine
