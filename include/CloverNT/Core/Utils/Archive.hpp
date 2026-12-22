#pragma once

#include <CloverNT/Core/Utils/Compression.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Utils {

inline constexpr std::size_t kDefaultMaxArchiveEntries    = 4096;
inline constexpr std::size_t kDefaultMaxArchiveTotalBytes = 128ULL * 1024ULL * 1024ULL;

using ArchiveEntryMap = std::map<std::string, std::vector<std::uint8_t>>;

[[nodiscard]] auto UnwrapOuterCompression(std::span<const std::uint8_t> raw,
                                          std::vector<std::uint8_t>&    scratch,
                                          std::size_t                   maxOutputBytes = kDefaultMaxDecompressedBytes)
        -> std::span<const std::uint8_t>;

[[nodiscard]] auto ParseZipEntries(std::span<const std::uint8_t> raw,
                                   std::size_t                   maxEntries    = kDefaultMaxArchiveEntries,
                                   std::size_t                   maxTotalBytes = kDefaultMaxArchiveTotalBytes)
        -> ArchiveEntryMap;

[[nodiscard]] auto ParseTarEntries(std::span<const std::uint8_t> raw,
                                   std::size_t                   maxEntries    = kDefaultMaxArchiveEntries,
                                   std::size_t                   maxTotalBytes = kDefaultMaxArchiveTotalBytes)
        -> ArchiveEntryMap;

[[nodiscard]] auto ParseArchiveEntries(std::span<const std::uint8_t> raw,
                                       std::size_t                   maxEntries    = kDefaultMaxArchiveEntries,
                                       std::size_t                   maxTotalBytes = kDefaultMaxArchiveTotalBytes)
        -> ArchiveEntryMap;

} // namespace CloverNT::Core::Utils
