#pragma once

#include <CloverNT/API/Expected.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace CloverNT::Core::Utils {

inline constexpr std::size_t kDefaultMaxDecompressedBytes = 64ULL * 1024ULL * 1024ULL;

[[nodiscard]] auto GzipCompress(std::span<const std::uint8_t> data) -> std::vector<std::uint8_t>;

[[nodiscard]] auto DeflateDecompress(std::span<const std::uint8_t> data,
                                     std::size_t                   maxOutputBytes = kDefaultMaxDecompressedBytes)
        -> Expected<std::vector<std::uint8_t>>;

[[nodiscard]] auto ZlibDecompress(std::span<const std::uint8_t> data,
                                  std::size_t                   maxOutputBytes = kDefaultMaxDecompressedBytes)
        -> Expected<std::vector<std::uint8_t>>;

[[nodiscard]] auto GzipDecompress(std::span<const std::uint8_t> data,
                                  std::size_t                   maxOutputBytes = kDefaultMaxDecompressedBytes)
        -> Expected<std::vector<std::uint8_t>>;

} // namespace CloverNT::Core::Utils
