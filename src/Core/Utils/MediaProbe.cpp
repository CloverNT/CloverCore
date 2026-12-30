#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/Utils/MediaProbe.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace CloverNT::Core::Utils {

namespace {

    [[nodiscard]] constexpr auto ReadBe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
    }

    [[nodiscard]] constexpr auto ReadLe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    }

    [[nodiscard]] constexpr auto ReadBe16(const std::uint8_t* p) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>((static_cast<unsigned>(p[0]) << 8) | p[1]);
    }

    [[nodiscard]] constexpr auto ReadLe16(const std::uint8_t* p) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(p[0] | (static_cast<unsigned>(p[1]) << 8));
    }

    [[nodiscard]] constexpr auto ReadBe64(const std::uint8_t* p) noexcept -> std::uint64_t {
        return (static_cast<std::uint64_t>(ReadBe32(p)) << 32) | static_cast<std::uint64_t>(ReadBe32(p + 4));
    }

    [[nodiscard]] auto ReadFileBytes(const std::filesystem::path& path, const std::size_t maxBytes = 0)
            -> Expected<std::vector<std::uint8_t>> {
        std::ifstream ifs(path, std::ios::binary | std::ios::ate);
        if (!ifs) {
            return Unexpected(MakeError(
                    ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
        }
        const auto pos = ifs.tellg();
        if (pos <= 0) {
            return std::vector<std::uint8_t>{};
        }
        const auto fileSize = static_cast<std::size_t>(pos);
        const auto toRead   = (maxBytes > 0 && maxBytes < fileSize) ? maxBytes : fileSize;
        ifs.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> buf(toRead);
        if (toRead > 0 && !ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(toRead))) {
            return Unexpected(MakeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed reading file: " + path.string()));
        }
        return buf;
    }

} // namespace

auto InspectImage(const std::span<const std::uint8_t> data) -> ImageInspection {
    ImageInspection info{};
    if (data.size() < 12) {
        return info;
    }

    // PNG / APNG
    if (data.size() >= 24 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47) {
        info.width      = static_cast<std::int32_t>(ReadBe32(data.data() + 16));
        info.height     = static_cast<std::int32_t>(ReadBe32(data.data() + 20));
        info.ntPicType  = 1001;
        info.extension  = "png";
        info.valid      = (info.width > 0 && info.height > 0);
        std::size_t pos = 8;
        while (pos + 12u <= data.size()) {
            const auto len = ReadBe32(data.data() + pos);
            if (len > data.size() - pos - 12u) {
                break;
            }
            if (std::memcmp(data.data() + pos + 4, "acTL", 4) == 0) {
                info.ntPicType  = 2001;
                info.isAnimated = true;
                break;
            }
            if (std::memcmp(data.data() + pos + 4, "IDAT", 4) == 0 ||
                std::memcmp(data.data() + pos + 4, "IEND", 4) == 0) {
                break;
            }
            pos += 12u + static_cast<std::size_t>(len);
        }
        return info;
    }

    // GIF87a / GIF89a
    if (data[0] == 'G' && data[1] == 'I' && data[2] == 'F' && data[3] == '8') {
        info.width      = ReadLe16(data.data() + 6);
        info.height     = ReadLe16(data.data() + 8);
        info.ntPicType  = 2000;
        info.extension  = "gif";
        info.isAnimated = true;
        info.valid      = (info.width > 0 && info.height > 0);
        return info;
    }

    // WebP: RIFF....WEBP
    if (data.size() >= 20 && std::memcmp(data.data(), "RIFF", 4) == 0 && std::memcmp(data.data() + 8, "WEBP", 4) == 0) {
        info.ntPicType  = 1002;
        info.extension  = "webp";
        std::size_t pos = 12;
        while (pos + 8 <= data.size()) {
            const auto chunkLen = ReadLe32(data.data() + pos + 4);
            if (chunkLen > data.size() - pos - 8u) {
                break;
            }
            const auto* cp = data.data() + pos + 8;
            if (std::memcmp(data.data() + pos, "VP8X", 4) == 0 && chunkLen >= 10) {
                info.width      = (cp[4] | (cp[5] << 8) | (cp[6] << 16)) + 1;
                info.height     = (cp[7] | (cp[8] << 8) | (cp[9] << 16)) + 1;
                info.isAnimated = (cp[0] & 0x02u) != 0;
                info.valid      = info.width > 0 && info.height > 0;
                break;
            }
            if (std::memcmp(data.data() + pos, "VP8 ", 4) == 0 && chunkLen >= 10 && cp[3] == 0x9Du && cp[4] == 0x01u &&
                cp[5] == 0x2Au) {
                info.width  = static_cast<std::int32_t>(ReadLe16(cp + 6) & 0x3FFFu);
                info.height = static_cast<std::int32_t>(ReadLe16(cp + 8) & 0x3FFFu);
                info.valid  = info.width > 0 && info.height > 0;
                break;
            }
            if (std::memcmp(data.data() + pos, "VP8L", 4) == 0 && chunkLen >= 5 && cp[0] == 0x2Fu) {
                const std::uint32_t bits = ReadLe32(cp + 1);
                info.width               = static_cast<std::int32_t>((bits & 0x3FFFu) + 1);
                info.height              = static_cast<std::int32_t>(((bits >> 14) & 0x3FFFu) + 1);
                info.valid               = info.width > 0 && info.height > 0;
                break;
            }
            pos += 8u + static_cast<std::size_t>(chunkLen) + (chunkLen & 1u);
        }
        return info;
    }

    // BMP
    if (data.size() >= 26 && data[0] == 'B' && data[1] == 'M') {
        info.width     = std::abs(static_cast<std::int32_t>(ReadLe32(data.data() + 18)));
        info.height    = std::abs(static_cast<std::int32_t>(ReadLe32(data.data() + 22)));
        info.ntPicType = 1005;
        info.extension = "bmp";
        info.valid     = info.width > 0 && info.height > 0;
        return info;
    }

    // JPEG
    if (data[0] == 0xFF && data[1] == 0xD8) {
        info.ntPicType  = 1000;
        info.extension  = "jpg";
        std::size_t pos = 2;
        while (pos + 4 <= data.size()) {
            if (data[pos] != 0xFF) {
                ++pos;
                continue;
            }
            while (pos < data.size() && data[pos] == 0xFF) {
                ++pos;
            }
            if (pos >= data.size()) {
                break;
            }
            const std::uint8_t marker = data[pos++];
            if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7) || marker == 0x01) {
                continue;
            }
            if (pos + 2 > data.size()) {
                break;
            }
            const auto segLen = ReadBe16(data.data() + pos);
            if (segLen < 2 || pos + segLen > data.size()) {
                break;
            }
            if ((marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
                (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF)) {
                if (segLen >= 7) {
                    info.height = ReadBe16(data.data() + pos + 3);
                    info.width  = ReadBe16(data.data() + pos + 5);
                    info.valid  = (info.width > 0 && info.height > 0);
                }
                break;
            }
            pos += segLen;
        }
        return info;
    }

    // AVIF / AVIS (ISO BMFF ftyp box)
    if (data.size() >= 16 && std::memcmp(data.data() + 4, "ftyp", 4) == 0) {
        if (const auto ftypLen = ReadBe32(data.data()); ftypLen >= 16 && ftypLen <= data.size()) {
            bool isAvif = false;
            bool isAvis = false;
            for (std::size_t off = 8; off + 4 <= ftypLen; off += 4) {
                if (off == 12) {
                    continue;
                }
                if (std::memcmp(data.data() + off, "avis", 4) == 0) {
                    isAvif = true;
                    isAvis = true;
                } else if (std::memcmp(data.data() + off, "avif", 4) == 0) {
                    isAvif = true;
                }
            }
            if (isAvif) {
                info.ntPicType  = 1002;
                info.extension  = "avif";
                info.isAnimated = isAvis;
                info.valid      = true;
                for (std::size_t pos = ftypLen; pos + 20 <= data.size(); ++pos) {
                    if (std::memcmp(data.data() + pos + 4, "ispe", 4) == 0) {
                        const auto boxLen = ReadBe32(data.data() + pos);
                        if (boxLen >= 20 && pos + 20 <= data.size()) {
                            const auto w = static_cast<std::int32_t>(ReadBe32(data.data() + pos + 12));
                            const auto h = static_cast<std::int32_t>(ReadBe32(data.data() + pos + 16));
                            if (w > 0 && h > 0 && w <= 65536 && h <= 65536) {
                                info.width  = w;
                                info.height = h;
                                break;
                            }
                        }
                    }
                }
                return info;
            }
        }
    }
    return info;
}

auto InspectImageFile(const std::filesystem::path& path) -> ImageInspection {
    if (const auto bytes = ReadFileBytes(path, std::size_t{256} * 1024); bytes) {
        return InspectImage(*bytes);
    }
    return ImageInspection{};
}

auto InspectAudio(const std::span<const std::uint8_t> data) -> AudioInspection {
    AudioInspection info{};
    if (data.size() < 6) {
        return info;
    }

    // Tencent SILK v3
    std::size_t silkOffset = 0;
    bool        isSilk     = false;
    if (data.size() >= 9 && std::memcmp(data.data(), "#!SILK_V3", 9) == 0) {
        silkOffset = 9;
        isSilk     = true;
    } else if (data.size() >= 10 && data[0] == 0x02 && std::memcmp(data.data() + 1, "#!SILK_V3", 9) == 0) {
        silkOffset = 10;
        isSilk     = true;
    }
    if (isSilk) {
        info.format = "silk";
        info.valid  = true;
        std::vector<std::uint16_t> frameLengths;
        std::size_t                pos = silkOffset;
        while (pos + 2 <= data.size()) {
            const auto blockBytes = static_cast<std::int16_t>(ReadLe16(data.data() + pos));
            pos += 2;
            if (blockBytes < 0 || pos + static_cast<std::size_t>(blockBytes) > data.size()) {
                break;
            }
            frameLengths.push_back(static_cast<std::uint16_t>(blockBytes));
            pos += static_cast<std::size_t>(blockBytes);
        }
        info.durationSeconds =
                std::max(1, static_cast<std::int32_t>(std::ceil(static_cast<double>(frameLengths.size()) * 0.02)));
        if (!frameLengths.empty()) {
            for (std::size_t w = 0; w < info.waveAmplitudes.size(); ++w) {
                const std::size_t beg = (frameLengths.size() * w) / info.waveAmplitudes.size();
                const std::size_t end = std::max(beg + 1, (frameLengths.size() * (w + 1)) / info.waveAmplitudes.size());
                std::uint64_t     sum = 0;
                std::size_t       cnt = 0;
                for (std::size_t i = beg; i < end && i < frameLengths.size(); ++i) {
                    sum += frameLengths[i];
                    ++cnt;
                }
                const int avgLen       = cnt > 0 ? static_cast<int>(sum / cnt) : 0;
                info.waveAmplitudes[w] = std::clamp(18 + avgLen * 2, 18, 220);
            }
        }
        return info;
    }

    // AMR-NB & AMR-WB
    if (data.size() >= 6 && std::memcmp(data.data(), "#!AMR\n", 6) == 0) {
        static constexpr std::array<int, 16> kAmrNbSizes = {12, 13, 15, 17, 19, 20, 26, 31, 5, 5, 5, 4, 0, 0, 0, 0};
        info.format                                      = "amr";
        info.valid                                       = true;
        std::size_t frames                               = 0;
        std::size_t pos                                  = 6;
        while (pos < data.size()) {
            const int mode = (data[pos] >> 3) & 0x0F;
            const int step = 1 + kAmrNbSizes[mode];
            if (pos + static_cast<std::size_t>(step) > data.size()) {
                break;
            }
            pos += static_cast<std::size_t>(step);
            ++frames;
        }
        info.durationSeconds = std::max(1, static_cast<std::int32_t>(std::ceil(static_cast<double>(frames) * 0.02)));
        return info;
    }
    if (data.size() >= 9 && std::memcmp(data.data(), "#!AMR-WB\n", 9) == 0) {
        static constexpr std::array kAmrWbSizes = {17, 23, 32, 36, 40, 46, 50, 58, 60, 5, 0, 0, 0, 0, 0, 0};
        info.format                             = "amr";
        info.valid                              = true;
        std::size_t frames                      = 0;
        std::size_t pos                         = 9;
        while (pos < data.size()) {
            const int mode = (data[pos] >> 3) & 0x0F;
            const int step = 1 + kAmrWbSizes[mode];
            if (pos + static_cast<std::size_t>(step) > data.size()) {
                break;
            }
            pos += static_cast<std::size_t>(step);
            ++frames;
        }
        info.durationSeconds = std::max(1, static_cast<std::int32_t>(std::ceil(static_cast<double>(frames) * 0.02)));
        return info;
    }

    // WAV
    if (data.size() >= 44 && std::memcmp(data.data(), "RIFF", 4) == 0 && std::memcmp(data.data() + 8, "WAVE", 4) == 0) {
        info.format                 = "wav";
        info.valid                  = true;
        std::uint16_t audioFormat   = 1;
        std::uint32_t byteRate      = 0;
        std::uint16_t bitsPerSample = 16;
        std::size_t   dataOffset    = 0;
        std::size_t   dataSize      = 0;
        std::size_t   pos           = 12;
        while (pos + 8 <= data.size()) {
            const auto chunkLen = ReadLe32(data.data() + pos + 4);
            if (chunkLen > data.size() - pos - 8u) {
                if (std::memcmp(data.data() + pos, "data", 4) == 0) {
                    dataOffset = pos + 8u;
                    dataSize   = data.size() - dataOffset;
                }
                break;
            }
            if (std::memcmp(data.data() + pos, "fmt ", 4) == 0 && chunkLen >= 16) {
                audioFormat   = ReadLe16(data.data() + pos + 8);
                byteRate      = ReadLe32(data.data() + pos + 16);
                bitsPerSample = ReadLe16(data.data() + pos + 22);
            } else if (std::memcmp(data.data() + pos, "data", 4) == 0) {
                dataOffset = pos + 8u;
                dataSize   = chunkLen;
                break;
            }
            pos += 8u + static_cast<std::size_t>(chunkLen) + (chunkLen & 1u);
        }
        if (byteRate > 0 && dataSize > 0) {
            info.durationSeconds =
                    std::max(1, static_cast<std::int32_t>(std::ceil(static_cast<double>(dataSize) / byteRate)));
        }
        if (dataOffset > 0 && dataSize > 0 && dataOffset + dataSize <= data.size()) {
            const auto pcm        = data.subspan(dataOffset, dataSize);
            const auto sampleStep = std::max<std::size_t>(1, bitsPerSample / 8);
            const auto totalSamps = pcm.size() / sampleStep;
            if (totalSamps > 0) {
                for (std::size_t w = 0; w < info.waveAmplitudes.size(); ++w) {
                    const std::size_t beg    = totalSamps * w / info.waveAmplitudes.size();
                    const std::size_t end    = std::max(beg + 1, totalSamps * (w + 1) / info.waveAmplitudes.size());
                    const std::size_t stride = std::max<std::size_t>(1, (end - beg) / 64);
                    double            acc    = 0.0;
                    std::size_t       cnt    = 0;
                    for (std::size_t s = beg; s < end && s < totalSamps; s += stride) {
                        const auto off = s * sampleStep;
                        double     amp = 0.0;
                        if (audioFormat == 1 && bitsPerSample == 8) {
                            amp = std::abs(static_cast<int>(pcm[off]) - 128) / 128.0;
                        } else if (audioFormat == 1 && bitsPerSample == 16 && off + 2 <= pcm.size()) {
                            const auto v = static_cast<std::int16_t>(ReadLe16(pcm.data() + off));
                            amp          = std::abs(v) / 32768.0;
                        } else if (audioFormat == 1 && bitsPerSample == 24 && off + 3 <= pcm.size()) {
                            std::int32_t v = pcm[off] | (pcm[off + 1] << 8) | (pcm[off + 2] << 16);
                            if (v & 0x800000) {
                                v |= ~0xFFFFFF;
                            }
                            amp = std::abs(v) / 8388608.0;
                        } else if (audioFormat == 3 && bitsPerSample == 32 && off + 4 <= pcm.size()) {
                            float fv = 0.0f;
                            std::memcpy(&fv, pcm.data() + off, 4);
                            amp = std::clamp(static_cast<double>(std::fabs(fv)), 0.0, 1.0);
                        }
                        acc += amp;
                        ++cnt;
                    }
                    const double norm      = cnt > 0 ? (acc / static_cast<double>(cnt)) : 0.0;
                    info.waveAmplitudes[w] = std::clamp(static_cast<int>(std::lround(18.0 + norm * 202.0)), 18, 220);
                }
            }
        }
        return info;
    }

    // OGG
    if (data.size() >= 28 && std::memcmp(data.data(), "OggS", 4) == 0) {
        info.format                   = "ogg";
        info.valid                    = true;
        std::uint32_t      sampleRate = 48000;
        const std::uint8_t segs0      = data[26];
        if (27u + segs0 + 16u <= data.size()) {
            const auto* pkt0 = data.data() + 27u + segs0;
            if (std::memcmp(pkt0, "OpusHead", 8) == 0) {
                sampleRate = 48000;
            } else if (pkt0[0] == 0x01 && std::memcmp(pkt0 + 1, "vorbis", 6) == 0) {
                if (const auto sr = ReadLe32(pkt0 + 12); sr > 0) {
                    sampleRate = sr;
                }
            }
        }
        for (std::size_t i = data.size() - 14; i > 0; --i) {
            if (data[i] == 'O' && data[i + 1] == 'g' && data[i + 2] == 'g' && data[i + 3] == 'S' && data[i + 4] == 0) {
                const std::uint64_t granule = static_cast<std::uint64_t>(ReadLe32(data.data() + i + 6)) |
                                              (static_cast<std::uint64_t>(ReadLe32(data.data() + i + 10)) << 32);
                if (granule > 0 && granule != ~std::uint64_t{0} && sampleRate > 0) {
                    info.durationSeconds = std::max(
                            1, static_cast<std::int32_t>(std::ceil(static_cast<double>(granule) / sampleRate)));
                    break;
                }
            }
        }
        return info;
    }

    // MP3 / ID3v2
    std::size_t mp3Pos = 0;
    if (data.size() >= 10 && data[0] == 'I' && data[1] == 'D' && data[2] == '3') {
        const std::size_t tagSize =
                ((static_cast<std::size_t>(data[6] & 0x7Fu) << 21) | (static_cast<std::size_t>(data[7] & 0x7Fu) << 14) |
                 (static_cast<std::size_t>(data[8] & 0x7Fu) << 7) | static_cast<std::size_t>(data[9] & 0x7Fu));
        mp3Pos = 10u + tagSize;
    }
    while (mp3Pos + 4 <= data.size()) {
        if (data[mp3Pos] == 0xFF && (data[mp3Pos + 1] & 0xE0u) == 0xE0u) {
            const int verBits   = (data[mp3Pos + 1] >> 3) & 0x03;
            const int layerBits = (data[mp3Pos + 1] >> 1) & 0x03;
            const int brIdx     = (data[mp3Pos + 2] >> 4) & 0x0F;
            const int srIdx     = (data[mp3Pos + 2] >> 2) & 0x03;
            if (verBits != 1 && layerBits == 1 && brIdx > 0 && brIdx < 15 && srIdx < 3) {
                static constexpr int kBitratesV1[16] = {
                        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
                static constexpr int kBitratesV2[16] = {
                        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
                static constexpr int kSampleRates[3] = {44100, 48000, 32000};
                const bool           isMpeg1         = (verBits == 3);
                const int            kbps            = isMpeg1 ? kBitratesV1[brIdx] : kBitratesV2[brIdx];
                int                  sr              = kSampleRates[srIdx];
                if (verBits == 2) {
                    sr /= 2;
                } else if (verBits == 0) {
                    sr /= 4;
                }
                const int samplesPerFrame = isMpeg1 ? 1152 : 576;

                info.format       = "mp3";
                info.valid        = true;
                const bool isMono = ((data[mp3Pos + 3] >> 6) & 0x03) == 3;
                if (const auto xingOff = mp3Pos + 4u + (isMpeg1 ? (isMono ? 17u : 32u) : (isMono ? 9u : 17u));
                    xingOff + 12 <= data.size() && (std::memcmp(data.data() + xingOff, "Xing", 4) == 0 ||
                                                    std::memcmp(data.data() + xingOff, "Info", 4) == 0)) {
                    if (const auto flags = ReadBe32(data.data() + xingOff + 4); (flags & 0x01u) != 0) {
                        if (const auto frames = ReadBe32(data.data() + xingOff + 8); frames > 0 && sr > 0) {
                            info.durationSeconds =
                                    std::max(1,
                                             static_cast<std::int32_t>(
                                                     std::ceil(static_cast<double>(frames) * samplesPerFrame / sr)));
                            return info;
                        }
                    }
                }
                if (kbps > 0) {
                    const auto audioBytes = data.size() - mp3Pos;
                    info.durationSeconds  = std::max(1,
                                                     static_cast<std::int32_t>(std::ceil(
                                                             static_cast<double>(audioBytes) * 8.0 / (kbps * 1000.0))));
                }
                return info;
            }
        }
        ++mp3Pos;
    }

    return info;
}

auto InspectAudioFile(const std::filesystem::path& path) -> AudioInspection {
    if (const auto bytes = ReadFileBytes(path); bytes) {
        return InspectAudio(*bytes);
    }
    return AudioInspection{};
}

auto InspectVideo(const std::span<const std::uint8_t> data) -> VideoInspection {
    VideoInspection info{};
    if (data.size() < 16) {
        return info;
    }

    auto scanIsoBoxes = [&](auto&& self, const std::size_t begin, const std::size_t end) -> void {
        std::size_t pos = begin;
        while (pos + 8 <= end && pos + 8 <= data.size()) {
            std::uint64_t boxSize = ReadBe32(data.data() + pos);
            std::size_t   hdrSize = 8;
            const char*   type    = reinterpret_cast<const char*>(data.data() + pos + 4);
            if (boxSize == 1) {
                if (pos + 16 > end || pos + 16 > data.size()) {
                    break;
                }
                boxSize = ReadBe64(data.data() + pos + 8);
                hdrSize = 16;
            } else if (boxSize == 0) {
                boxSize = end - pos;
            }
            if (boxSize < hdrSize || pos + boxSize > end || pos + boxSize > data.size()) {
                break;
            }
            const std::size_t payloadPos = pos + hdrSize;
            const std::size_t payloadEnd = pos + boxSize;
            if (std::memcmp(type, "moov", 4) == 0 || std::memcmp(type, "trak", 4) == 0) {
                self(self, payloadPos, payloadEnd);
            } else if (std::memcmp(type, "mvhd", 4) == 0 && payloadPos + 20 <= payloadEnd) {
                if (const std::uint8_t version = data[payloadPos]; version == 0 && payloadPos + 20 <= payloadEnd) {
                    const auto timescale = ReadBe32(data.data() + payloadPos + 12);
                    if (const auto duration = ReadBe32(data.data() + payloadPos + 16); timescale > 0 && duration > 0) {
                        info.durationSeconds = std::max(
                                1, static_cast<std::int32_t>(std::llround(static_cast<double>(duration) / timescale)));
                        info.valid = true;
                    }
                } else if (version == 1 && payloadPos + 32 <= payloadEnd) {
                    const auto timescale = ReadBe32(data.data() + payloadPos + 20);
                    if (const auto duration = ReadBe64(data.data() + payloadPos + 24); timescale > 0 && duration > 0) {
                        info.durationSeconds = std::max(
                                1, static_cast<std::int32_t>(std::llround(static_cast<double>(duration) / timescale)));
                        info.valid = true;
                    }
                }
            } else if (std::memcmp(type, "tkhd", 4) == 0 && info.width == 0 && info.height == 0) {
                const std::uint8_t version = data[payloadPos];
                const std::size_t  matOff  = (version == 1) ? (payloadPos + 52) : (payloadPos + 40);
                const std::size_t  whOff   = (version == 1) ? (payloadPos + 88) : (payloadPos + 76);
                if (whOff + 8 <= payloadEnd) {
                    const auto wFixed = ReadBe32(data.data() + whOff);
                    const auto hFixed = ReadBe32(data.data() + whOff + 4);
                    if (wFixed > 0 && hFixed > 0) {
                        auto w = static_cast<std::int32_t>(wFixed >> 16);
                        auto h = static_cast<std::int32_t>(hFixed >> 16);
                        if (matOff + 20 <= payloadEnd) {
                            const auto a = static_cast<std::int32_t>(ReadBe32(data.data() + matOff));
                            const auto b = static_cast<std::int32_t>(ReadBe32(data.data() + matOff + 4));
                            const auto c = static_cast<std::int32_t>(ReadBe32(data.data() + matOff + 12));
                            const auto d = static_cast<std::int32_t>(ReadBe32(data.data() + matOff + 16));
                            if (a == 0 && b != 0 && c != 0 && d == 0) {
                                std::swap(w, h);
                            }
                        }
                        info.width  = w;
                        info.height = h;
                        info.valid  = true;
                    }
                }
            }
            pos = payloadEnd;
        }
    };

    scanIsoBoxes(scanIsoBoxes, 0, data.size());
    return info;
}

auto InspectVideoFile(const std::filesystem::path& path) -> VideoInspection {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return VideoInspection{};
    }
    const auto endPos = ifs.tellg();
    if (endPos <= 0) {
        return VideoInspection{};
    }
    const auto totalSize = static_cast<std::uint64_t>(endPos);

    std::uint64_t pos = 0;
    while (pos + 8u <= totalSize) {
        std::uint8_t hdr[16]{};
        ifs.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
        if (!ifs.read(reinterpret_cast<char*>(hdr), 8)) {
            break;
        }
        std::uint64_t boxSize = ReadBe32(hdr);
        std::uint64_t hdrSize = 8;
        if (boxSize == 1) {
            if (pos + 16u > totalSize || !ifs.read(reinterpret_cast<char*>(hdr + 8), 8)) {
                break;
            }
            boxSize = ReadBe64(hdr + 8);
            hdrSize = 16;
        } else if (boxSize == 0) {
            boxSize = totalSize - pos;
        }
        if (boxSize < hdrSize || pos + boxSize > totalSize) {
            break;
        }
        if (std::memcmp(hdr + 4, "moov", 4) == 0 && boxSize <= std::uint64_t{64} * 1024u * 1024u) {
            std::vector<std::uint8_t> moovBuf(boxSize);
            ifs.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
            if (ifs.read(reinterpret_cast<char*>(moovBuf.data()), static_cast<std::streamsize>(moovBuf.size()))) {
                return InspectVideo(moovBuf);
            }
            break;
        }
        pos += boxSize;
    }
    return VideoInspection{};
}

} // namespace CloverNT::Core::Utils
