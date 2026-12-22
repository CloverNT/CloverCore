#include <CloverNT/Core/Utils/Compression.hpp>
#include <CloverNT/Core/Utils/QrRenderer.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace CloverNT::Core::Utils {

namespace {

    [[nodiscard]] constexpr auto ReadBe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
    }

    [[nodiscard]] auto PaethPredictor(const int a, const int b, const int c) noexcept -> std::uint8_t {
        const int p  = a + b - c;
        const int pa = std::abs(p - a);
        const int pb = std::abs(p - b);
        const int pc = std::abs(p - c);
        if (pa <= pb && pa <= pc) {
            return static_cast<std::uint8_t>(a);
        }
        if (pb <= pc) {
            return static_cast<std::uint8_t>(b);
        }
        return static_cast<std::uint8_t>(c);
    }

} // namespace

auto RenderPngQrToTerminal(const std::span<const std::uint8_t> pngBytes) -> Expected<std::string> {
    if (pngBytes.size() < 33 || pngBytes[0] != 0x89 || pngBytes[1] != 0x50 || pngBytes[2] != 0x4E ||
        pngBytes[3] != 0x47) {
        return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "invalid PNG signature"));
    }

    std::uint32_t             width           = 0;
    std::uint32_t             height          = 0;
    std::uint8_t              bitDepth        = 0;
    std::uint8_t              colorType       = 0;
    std::uint8_t              interlaceMethod = 0;
    std::vector<std::uint8_t> palette;
    std::vector<std::uint8_t> trns;
    std::vector<std::uint8_t> idatCompressed;

    std::size_t pos = 8;
    while (pos + 12u <= pngBytes.size()) {
        const std::uint32_t len = ReadBe32(pngBytes.data() + pos);
        if (len > pngBytes.size() - pos - 12u) {
            break;
        }
        const std::uint8_t* typePtr  = pngBytes.data() + pos + 4;
        const std::uint8_t* chunkPtr = pngBytes.data() + pos + 8;

        if (std::memcmp(typePtr, "IHDR", 4) == 0 && len >= 13) {
            width           = ReadBe32(chunkPtr);
            height          = ReadBe32(chunkPtr + 4);
            bitDepth        = chunkPtr[8];
            colorType       = chunkPtr[9];
            interlaceMethod = chunkPtr[12];
        } else if (std::memcmp(typePtr, "PLTE", 4) == 0) {
            palette.assign(chunkPtr, chunkPtr + len);
        } else if (std::memcmp(typePtr, "tRNS", 4) == 0) {
            trns.assign(chunkPtr, chunkPtr + len);
        } else if (std::memcmp(typePtr, "IDAT", 4) == 0) {
            idatCompressed.insert(idatCompressed.end(), chunkPtr, chunkPtr + len);
        } else if (std::memcmp(typePtr, "IEND", 4) == 0) {
            break;
        }
        pos += 12u + len;
    }

    if (width == 0 || height == 0 || width > 4096 || height > 4096 || idatCompressed.empty()) {
        return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "incomplete or oversized PNG"));
    }
    if (interlaceMethod != 0) {
        return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::Unsupported, "interlaced PNG unsupported"));
    }

    int channels = 1;
    if (colorType == 2) {
        channels = 3;
    } else if (colorType == 4) {
        channels = 2;
    } else if (colorType == 6) {
        channels = 4;
    }

    const std::size_t bitsPerPixel = static_cast<std::size_t>(bitDepth) * static_cast<std::size_t>(channels);
    const std::size_t bpp          = std::max<std::size_t>(1, (bitsPerPixel + 7) / 8);
    const std::size_t stride       = (static_cast<std::size_t>(width) * bitsPerPixel + 7) / 8;
    const std::size_t expectedRaw  = static_cast<std::size_t>(height) * (1 + stride);

    auto rawStream = ZlibDecompress(idatCompressed, std::min(expectedRaw + 4096, kDefaultMaxDecompressedBytes));
    if (!rawStream) {
        return Unexpected(std::move(rawStream).error());
    }
    if (rawStream->size() < expectedRaw) {
        return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "truncated PNG scanlines"));
    }

    std::vector<std::uint8_t> recon(static_cast<std::size_t>(height) * stride, 0);
    for (std::size_t y = 0; y < height; ++y) {
        const std::uint8_t  filter = (*rawStream)[y * (1 + stride)];
        const std::uint8_t* src    = rawStream->data() + y * (1 + stride) + 1;
        std::uint8_t*       dst    = recon.data() + y * stride;
        const std::uint8_t* prev   = y > 0 ? recon.data() + (y - 1) * stride : nullptr;

        for (std::size_t x = 0; x < stride; ++x) {
            const int raw = src[x];
            const int a   = x >= bpp ? dst[x - bpp] : 0;
            const int b   = prev != nullptr ? prev[x] : 0;
            const int c   = prev != nullptr && x >= bpp ? prev[x - bpp] : 0;
            switch (filter) {
            case 0:
                dst[x] = static_cast<std::uint8_t>(raw);
                break;
            case 1:
                dst[x] = static_cast<std::uint8_t>((raw + a) & 0xFF);
                break;
            case 2:
                dst[x] = static_cast<std::uint8_t>((raw + b) & 0xFF);
                break;
            case 3:
                dst[x] = static_cast<std::uint8_t>((raw + ((a + b) >> 1)) & 0xFF);
                break;
            case 4:
                dst[x] = static_cast<std::uint8_t>((raw + PaethPredictor(a, b, c)) & 0xFF);
                break;
            default:
                dst[x] = static_cast<std::uint8_t>(raw);
                break;
            }
        }
    }

    const std::size_t sampleBytes = (bitDepth == 16) ? 2u : 1u;
    std::vector       dark(static_cast<std::size_t>(width) * height, false);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t* row = recon.data() + y * stride;
        for (std::uint32_t x = 0; x < width; ++x) {
            int luma = 255;
            if (bitDepth < 8 && bitDepth > 0) {
                const int         pixelsPerByte = 8 / bitDepth;
                const std::size_t byteIdx       = x / pixelsPerByte;
                const int         shift         = (pixelsPerByte - 1 - static_cast<int>(x % pixelsPerByte)) * bitDepth;
                const int         mask          = (1 << bitDepth) - 1;
                const int         idx           = (row[byteIdx] >> shift) & mask;
                if (colorType == 3 && static_cast<std::size_t>(idx * 3 + 2) < palette.size()) {
                    if (const int alpha = static_cast<std::size_t>(idx) < trns.size() ? trns[idx] : 255; alpha >= 128) {
                        luma = (palette[idx * 3] + palette[idx * 3 + 1] + palette[idx * 3 + 2]) / 3;
                    }
                } else {
                    luma = (idx * 255) / mask;
                }
            } else {
                const std::size_t px = static_cast<std::size_t>(x) * bpp;
                if (colorType == 0) {
                    luma = row[px];
                } else if (colorType == 4) {
                    const int alpha = row[px + sampleBytes];
                    luma            = (alpha < 128) ? 255 : row[px];
                } else if (colorType == 3) {
                    if (const int idx = row[px]; static_cast<std::size_t>(idx * 3 + 2) < palette.size()) {
                        const int alpha = static_cast<std::size_t>(idx) < trns.size() ? trns[idx] : 255;
                        if (alpha >= 128) {
                            luma = (palette[idx * 3] + palette[idx * 3 + 1] + palette[idx * 3 + 2]) / 3;
                        }
                    }
                } else {
                    const int alpha = (colorType == 6) ? row[px + 3 * sampleBytes] : 255;
                    if (alpha < 128) {
                        luma = 255;
                    } else {
                        luma = (row[px] * 299 + row[px + sampleBytes] * 587 + row[px + 2 * sampleBytes] * 114) / 1000;
                    }
                }
            }
            dark[static_cast<std::size_t>(y) * width + x] = (luma < 128);
        }
    }

    std::uint32_t minX = width, minY = height, maxX = 0, maxY = 0;
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            if (dark[static_cast<std::size_t>(y) * width + x]) {
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }
    if (minX > maxX || minY > maxY) {
        return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "blank QR image"));
    }

    std::uint32_t run = 0;
    for (std::uint32_t x = minX; x <= maxX; ++x) {
        if (dark[static_cast<std::size_t>(minY) * width + x]) {
            ++run;
        } else {
            break;
        }
    }
    const std::uint32_t modulePx =
            std::max(1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(run) / 7.0)));
    const std::uint32_t modulesX =
            std::max(1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(maxX - minX + 1) / modulePx)));
    const std::uint32_t modulesY =
            std::max(1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(maxY - minY + 1) / modulePx)));

    auto sampleModule = [&](const int mx, const int my) -> bool {
        if (mx < 0 || my < 0 || static_cast<std::uint32_t>(mx) >= modulesX ||
            static_cast<std::uint32_t>(my) >= modulesY) {
            return false;
        }
        const std::uint32_t px = std::min(width - 1, minX + static_cast<std::uint32_t>(mx) * modulePx + modulePx / 2);
        const std::uint32_t py = std::min(height - 1, minY + static_cast<std::uint32_t>(my) * modulePx + modulePx / 2);
        return dark[static_cast<std::size_t>(py) * width + px];
    };

    constexpr int pad  = 2;
    const int     endX = static_cast<int>(modulesX) + pad;
    const int     endY = static_cast<int>(modulesY) + pad;

    std::string rendered;
    for (int my = -pad; my < endY; my += 2) {
        for (int mx = -pad; mx < endX; ++mx) {
            const bool topDark    = sampleModule(mx, my);
            const bool bottomDark = (my + 1 < endY) ? sampleModule(mx, my + 1) : false;
            if (!topDark && !bottomDark) {
                rendered += "\xE2\x96\x88";
            } else if (!topDark && bottomDark) {
                rendered += "\xE2\x96\x80";
            } else if (topDark && !bottomDark) {
                rendered += "\xE2\x96\x84";
            } else {
                rendered += ' ';
            }
        }
        rendered += '\n';
    }
    return rendered;
}

} // namespace CloverNT::Core::Utils
