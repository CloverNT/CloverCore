#include <CloverNT/Core/Utils/Archive.hpp>

#include <algorithm>
#include <ranges>

namespace CloverNT::Core::Utils {

namespace {

    [[nodiscard]] constexpr auto ReadLe16(const std::uint8_t* p) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
    }

    [[nodiscard]] constexpr auto ReadLe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    }

    [[nodiscard]] auto SanitizeEntryName(std::string_view raw) -> std::string {
        std::string name{raw};
        std::ranges::replace(name, '\\', '/');
        while (name.starts_with("./")) {
            name.erase(0, 2);
        }
        while (!name.empty() && name.front() == '/') {
            name.erase(name.begin());
        }
        if (name.empty() || name.back() == '/' || name.find('\0') != std::string::npos) {
            return {};
        }
        // Reject parent-directory traversal segments.
        std::size_t pos = 0;
        while (pos <= name.size()) {
            const auto slash = name.find('/', pos);
            const auto seg   = slash == std::string::npos ? std::string_view{name}.substr(pos)
                                                          : std::string_view{name}.substr(pos, slash - pos);
            if (seg == "..") {
                return {};
            }
            if (slash == std::string::npos) {
                break;
            }
            pos = slash + 1;
        }
        return name;
    }

} // namespace

auto UnwrapOuterCompression(const std::span<const std::uint8_t> raw,
                            std::vector<std::uint8_t>&          scratch,
                            const std::size_t                   maxOutputBytes) -> std::span<const std::uint8_t> {
    std::span<const std::uint8_t> cur = raw;
    for (int depth = 0; depth < 2; ++depth) {
        if (cur.size() >= 18 && cur[0] == 0x1Fu && cur[1] == 0x8Bu) {
            if (auto ungz = GzipDecompress(cur, maxOutputBytes); ungz) {
                scratch = std::move(*ungz);
                cur     = scratch;
                continue;
            }
            break;
        }
        if (cur.size() >= 6 && cur[0] == 0x78u &&
            (cur[1] == 0x01u || cur[1] == 0x5Eu || cur[1] == 0x9Cu || cur[1] == 0xDAu)) {
            if (auto unz = ZlibDecompress(cur, maxOutputBytes); unz) {
                scratch = std::move(*unz);
                cur     = scratch;
                continue;
            }
            break;
        }
        break;
    }
    return cur;
}

auto ParseZipEntries(const std::span<const std::uint8_t> raw,
                     const std::size_t                   maxEntries,
                     const std::size_t                   maxTotalBytes) -> ArchiveEntryMap {
    ArchiveEntryMap files;
    if (raw.size() < 22 || raw[0] != 0x50u || raw[1] != 0x4Bu) {
        return files;
    }

    std::size_t       eocdPos   = std::string::npos;
    const std::size_t minSearch = raw.size() > 65558 ? (raw.size() - 65558) : 0;
    for (std::size_t i = raw.size() - 22; i >= minSearch; --i) {
        if (ReadLe32(raw.data() + i) == 0x06054B50u) {
            eocdPos = i;
            break;
        }
        if (i == minSearch) {
            break;
        }
    }
    if (eocdPos == std::string::npos) {
        return files;
    }

    const auto        totalEntries = ReadLe16(raw.data() + eocdPos + 10);
    const std::size_t cdSize       = ReadLe32(raw.data() + eocdPos + 12);
    const std::size_t cdOffset     = ReadLe32(raw.data() + eocdPos + 16);
    if (cdOffset > raw.size() || cdSize > raw.size() - cdOffset) {
        return files;
    }

    std::size_t pos          = cdOffset;
    std::size_t totalDecoded = 0;
    for (std::uint16_t idx = 0; idx < totalEntries && files.size() < maxEntries && pos + 46 <= raw.size(); ++idx) {
        if (ReadLe32(raw.data() + pos) != 0x02014B50u) {
            break;
        }
        const auto        method      = ReadLe16(raw.data() + pos + 10);
        const std::size_t compSize    = ReadLe32(raw.data() + pos + 20);
        const std::size_t nameLen     = ReadLe16(raw.data() + pos + 28);
        const std::size_t extraLen    = ReadLe16(raw.data() + pos + 30);
        const std::size_t commentLen  = ReadLe16(raw.data() + pos + 32);
        const std::size_t localOffset = ReadLe32(raw.data() + pos + 42);
        if (pos + 46 + nameLen + extraLen + commentLen > raw.size()) {
            break;
        }

        auto entryName =
                SanitizeEntryName(std::string_view{reinterpret_cast<const char*>(raw.data() + pos + 46), nameLen});
        pos += 46 + nameLen + extraLen + commentLen;

        if (entryName.empty() || localOffset + 30 > raw.size()) {
            continue;
        }
        if (ReadLe32(raw.data() + localOffset) != 0x04034B50u) {
            continue;
        }
        const std::size_t localNameLen  = ReadLe16(raw.data() + localOffset + 26);
        const std::size_t localExtraLen = ReadLe16(raw.data() + localOffset + 28);
        const std::size_t dataStart     = localOffset + 30 + localNameLen + localExtraLen;
        if (dataStart > raw.size() || compSize > raw.size() - dataStart) {
            continue;
        }

        const std::size_t budget = maxTotalBytes > totalDecoded ? (maxTotalBytes - totalDecoded) : 0;
        if (budget == 0) {
            break;
        }
        const auto compSpan = raw.subspan(dataStart, compSize);
        if (method == 0u) {
            if (compSpan.size() <= budget) {
                totalDecoded += compSpan.size();
                files.emplace(std::move(entryName), std::vector<std::uint8_t>{compSpan.begin(), compSpan.end()});
            }
        } else if (method == 8u) {
            if (auto inflated = DeflateDecompress(compSpan, budget); inflated) {
                totalDecoded += inflated->size();
                files.emplace(std::move(entryName), std::move(*inflated));
            }
        }
    }
    return files;
}

auto ParseTarEntries(const std::span<const std::uint8_t> raw,
                     const std::size_t                   maxEntries,
                     const std::size_t                   maxTotalBytes) -> ArchiveEntryMap {
    ArchiveEntryMap files;
    if (raw.size() < 512 || raw.size() % 512 != 0) {
        return files;
    }
    std::size_t pos          = 0;
    std::size_t totalDecoded = 0;
    while (pos + 512 <= raw.size() && files.size() < maxEntries) {
        const auto header  = raw.subspan(pos, 512);
        bool       allZero = true;
        for (const auto b: header) {
            if (b != 0) {
                allZero = false;
                break;
            }
        }
        if (allZero) {
            break;
        }

        std::size_t nameEnd = 0;
        while (nameEnd < 100 && header[nameEnd] != 0) {
            ++nameEnd;
        }
        auto entryName = SanitizeEntryName(std::string_view{reinterpret_cast<const char*>(header.data()), nameEnd});

        std::size_t fileSize = 0;
        bool        sawDigit = false;
        for (std::size_t i = 124; i < 136; ++i) {
            const auto ch = header[i];
            if (ch == 0 || ch == ' ') {
                if (sawDigit) {
                    break;
                }
                continue;
            }
            if (ch < '0' || ch > '7') {
                return {};
            }
            sawDigit = true;
            fileSize = (fileSize << 3) | static_cast<std::size_t>(ch - '0');
        }
        const std::uint8_t typeFlag = header[156];
        const std::size_t  dataPos  = pos + 512;
        if (dataPos > raw.size() || fileSize > raw.size() - dataPos) {
            break;
        }
        if (!entryName.empty() && (typeFlag == 0 || typeFlag == '0')) {
            if (fileSize <= maxTotalBytes && totalDecoded <= maxTotalBytes - fileSize) {
                totalDecoded += fileSize;
                const auto span = raw.subspan(dataPos, fileSize);
                files.emplace(std::move(entryName), std::vector<std::uint8_t>{span.begin(), span.end()});
            }
        }
        const std::size_t blocks = (fileSize + 511u) / 512u;
        pos                      = dataPos + blocks * 512u;
    }
    return files;
}

auto ParseArchiveEntries(const std::span<const std::uint8_t> raw,
                         const std::size_t                   maxEntries,
                         const std::size_t                   maxTotalBytes) -> ArchiveEntryMap {
    std::vector<std::uint8_t> scratch;
    const auto                unwrapped = UnwrapOuterCompression(raw, scratch, maxTotalBytes);
    if (unwrapped.size() >= 22 && unwrapped[0] == 0x50u && unwrapped[1] == 0x4Bu) {
        return ParseZipEntries(unwrapped, maxEntries, maxTotalBytes);
    }
    if (unwrapped.size() >= 512 && unwrapped.size() % 512 == 0) {
        return ParseTarEntries(unwrapped, maxEntries, maxTotalBytes);
    }
    return {};
}

} // namespace CloverNT::Core::Utils
