#pragma once

#include <CloverNT/API/Expected.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Utils {

struct FileHashSummary {
    std::int64_t fileSize{};
    std::string  md5Hex;
    std::string  sha1Hex;
};

[[nodiscard]] auto Crc32(std::span<const std::uint8_t> data) noexcept -> std::uint32_t;

[[nodiscard]] auto Md5Bytes(std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 16>;
[[nodiscard]] auto Md5Hex(std::span<const std::uint8_t> data) -> std::string;
[[nodiscard]] auto Md5StringHex(std::string_view text) -> std::string;
[[nodiscard]] auto Md5FileHex(const std::filesystem::path& path) -> Expected<std::string>;

[[nodiscard]] auto Sha1Bytes(std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 20>;
[[nodiscard]] auto Sha1Hex(std::span<const std::uint8_t> data) -> std::string;
[[nodiscard]] auto Sha1FileHex(const std::filesystem::path& path) -> Expected<std::string>;

[[nodiscard]] auto HashFileStream(const std::filesystem::path& path) -> Expected<FileHashSummary>;

[[nodiscard]] auto BytesToHex(std::span<const std::uint8_t> bytes, bool upper = false) -> std::string;
[[nodiscard]] auto HexToBytes(std::string_view hex) -> std::vector<std::uint8_t>;

[[nodiscard]] auto Base64Encode(std::span<const std::uint8_t> bytes) -> std::string;
[[nodiscard]] auto Base64Decode(std::string_view encoded) -> Expected<std::vector<std::uint8_t>>;

} // namespace CloverNT::Core::Utils
