#include <CloverNT/Core/Utils/Compression.hpp>
#include <CloverNT/Core/Utils/Crypto.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>

namespace CloverNT::Core::Utils {

namespace {

    struct BitReader {
        std::span<const std::uint8_t> data;
        std::size_t                   bytePos{};
        std::uint32_t                 bitBuf{};
        int                           bitCount{};

        bool ensureBits(const int n) noexcept {
            while (bitCount < n) {
                if (bytePos >= data.size()) {
                    return false;
                }
                bitBuf |= static_cast<std::uint32_t>(data[bytePos++]) << bitCount;
                bitCount += 8;
            }
            return true;
        }

        bool readBits(const int n, std::uint32_t& out) noexcept {
            if (n == 0) {
                out = 0;
                return true;
            }
            if (!ensureBits(n)) {
                return false;
            }
            out = bitBuf & ((1u << n) - 1u);
            bitBuf >>= n;
            bitCount -= n;
            return true;
        }

        void alignToByte() noexcept {
            const int drop = bitCount & 7;
            bitBuf >>= drop;
            bitCount -= drop;
        }

        bool readAlignedBytes(std::uint8_t* dst, const std::size_t len) noexcept {
            alignToByte();
            std::size_t idx = 0;
            while (bitCount >= 8 && idx < len) {
                dst[idx++] = static_cast<std::uint8_t>(bitBuf & 0xFFu);
                bitBuf >>= 8;
                bitCount -= 8;
            }
            const std::size_t rem = len - idx;
            if (bytePos + rem > data.size()) {
                return false;
            }
            if (rem > 0) {
                std::memcpy(dst + idx, data.data() + bytePos, rem);
                bytePos += rem;
            }
            return true;
        }
    };

    struct HuffmanTree {
        static constexpr int kMaxBits    = 15;
        static constexpr int kMaxSymbols = 288;

        std::array<int, kMaxBits + 1> counts{};
        std::array<int, kMaxSymbols>  symbols{};
        int                           maxLen{};

        bool build(const std::span<const std::uint8_t> lengths) noexcept {
            counts.fill(0);
            symbols.fill(0);
            maxLen = 0;
            for (const auto len: lengths) {
                if (len > kMaxBits) {
                    return false;
                }
                if (len > 0) {
                    ++counts[len];
                    if (len > maxLen) {
                        maxLen = len;
                    }
                }
            }
            std::array<int, kMaxBits + 1> offsets{};
            int                           sum = 0;
            for (int bits = 1; bits <= kMaxBits; ++bits) {
                offsets[bits] = sum;
                sum += counts[bits];
            }
            for (std::size_t sym = 0; sym < lengths.size(); ++sym) {
                if (const auto len = lengths[sym]; len != 0) {
                    symbols[offsets[len]++] = static_cast<int>(sym);
                }
            }
            return true;
        }

        bool decode(BitReader& br, int& outSym) const noexcept {
            int code  = 0;
            int first = 0;
            int index = 0;
            for (int len = 1; len <= maxLen; ++len) {
                std::uint32_t bit = 0;
                if (!br.readBits(1, bit)) {
                    return false;
                }
                code |= static_cast<int>(bit);
                const int count = counts[len];
                if (code - count < first) {
                    outSym = symbols[index + (code - first)];
                    return true;
                }
                index += count;
                first += count;
                first <<= 1;
                code <<= 1;
            }
            return false;
        }
    };

    [[nodiscard]] auto InflateError(const std::string& msg) -> std::unexpected<Error> {
        return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::ParseFailed, msg));
    }

} // namespace

auto GzipCompress(const std::span<const std::uint8_t> data) -> std::vector<std::uint8_t> {
    std::vector<std::uint8_t> out;
    out.reserve(data.size() + 32 + (data.size() / 65535 + 1) * 5);

    out.insert(out.end(), {0x1Fu, 0x8Bu, 0x08u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xFFu});

    std::size_t offset = 0;
    do {
        const std::size_t chunk   = std::min(data.size() - offset, std::size_t{65535});
        const bool        isFinal = offset + chunk >= data.size();
        out.push_back(isFinal ? 0x01u : 0x00u); // BFINAL + BTYPE=00 (stored)
        const auto len  = static_cast<std::uint16_t>(chunk);
        const auto nlen = static_cast<std::uint16_t>(~len);
        out.push_back(static_cast<std::uint8_t>(len & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFFu));
        if (chunk > 0) {
            out.insert(out.end(),
                       data.begin() + static_cast<std::ptrdiff_t>(offset),
                       data.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        }
        offset += chunk;
    } while (offset < data.size());

    const std::uint32_t crc   = Crc32(data);
    const auto          isize = static_cast<std::uint32_t>(data.size() & 0xFFFFFFFFu);
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((crc >> (i * 8)) & 0xFFu));
    }
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((isize >> (i * 8)) & 0xFFu));
    }
    return out;
}

auto DeflateDecompress(const std::span<const std::uint8_t> data, const std::size_t maxOutputBytes)
        -> Expected<std::vector<std::uint8_t>> {
    static constexpr std::array kLenBase   = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                              31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::array kLenExtra  = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                              2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr std::array kDistBase  = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                              33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                              1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr std::array kDistExtra = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                              6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr std::array kCodeOrder = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    BitReader                 br{.data = data};
    std::vector<std::uint8_t> out;
    out.reserve(std::min(data.size() * 2 + 64, maxOutputBytes));

    bool isFinal = false;
    while (!isFinal) {
        std::uint32_t bfinal = 0;
        std::uint32_t btype  = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) {
            return InflateError("unexpected EOF in deflate block header");
        }
        isFinal = bfinal != 0;

        if (btype == 0) {
            std::array<std::uint8_t, 4> hdr{};
            if (!br.readAlignedBytes(hdr.data(), 4)) {
                return InflateError("truncated stored deflate block header");
            }
            const auto len  = static_cast<std::uint16_t>(hdr[0] | (static_cast<std::uint16_t>(hdr[1]) << 8));
            const auto nlen = static_cast<std::uint16_t>(hdr[2] | (static_cast<std::uint16_t>(hdr[3]) << 8));
            if (static_cast<std::uint16_t>(len ^ 0xFFFFu) != nlen) {
                return InflateError("stored deflate block length complement mismatch");
            }
            if (len > maxOutputBytes || out.size() > maxOutputBytes - len) {
                return InflateError("deflate output exceeds maximum allowed size");
            }
            const auto oldSize = out.size();
            out.resize(oldSize + len);
            if (len > 0 && !br.readAlignedBytes(out.data() + oldSize, len)) {
                return InflateError("truncated stored deflate block payload");
            }
            continue;
        }

        HuffmanTree litLenTree{};
        HuffmanTree distTree{};

        if (btype == 1) {
            std::array<std::uint8_t, 288> litLengths{};
            for (int i = 0; i <= 143; ++i)
                litLengths[i] = 8;
            for (int i = 144; i <= 255; ++i)
                litLengths[i] = 9;
            for (int i = 256; i <= 279; ++i)
                litLengths[i] = 7;
            for (int i = 280; i <= 287; ++i)
                litLengths[i] = 8;
            std::array<std::uint8_t, 32> distLengths{};
            distLengths.fill(5);
            if (!litLenTree.build(litLengths) || !distTree.build(distLengths)) {
                return InflateError("failed to initialize fixed Huffman table");
            }
        } else if (btype == 2) {
            std::uint32_t hlitRaw  = 0;
            std::uint32_t hdistRaw = 0;
            std::uint32_t hclenRaw = 0;
            if (!br.readBits(5, hlitRaw) || !br.readBits(5, hdistRaw) || !br.readBits(4, hclenRaw)) {
                return InflateError("truncated dynamic Huffman header");
            }
            const int hlit  = static_cast<int>(hlitRaw) + 257;
            const int hdist = static_cast<int>(hdistRaw) + 1;
            const int hclen = static_cast<int>(hclenRaw) + 4;

            std::array<std::uint8_t, 19> codeLengths{};
            for (int i = 0; i < hclen; ++i) {
                std::uint32_t v = 0;
                if (!br.readBits(3, v)) {
                    return InflateError("truncated code-length alphabet");
                }
                codeLengths[kCodeOrder[i]] = static_cast<std::uint8_t>(v);
            }
            HuffmanTree codeTree{};
            if (!codeTree.build(codeLengths)) {
                return InflateError("invalid code-length Huffman tree");
            }

            std::vector<std::uint8_t> unpacked(static_cast<std::size_t>(hlit + hdist), 0);
            for (int idx = 0; idx < hlit + hdist;) {
                int sym = 0;
                if (!codeTree.decode(br, sym)) {
                    return InflateError("failed decoding dynamic Huffman lengths");
                }
                if (sym < 16) {
                    unpacked[idx++] = static_cast<std::uint8_t>(sym);
                } else if (sym == 16) {
                    std::uint32_t repRaw = 0;
                    if (idx == 0 || !br.readBits(2, repRaw)) {
                        return InflateError("invalid repeat code 16 in dynamic Huffman header");
                    }
                    const int          rep  = static_cast<int>(repRaw) + 3;
                    const std::uint8_t prev = unpacked[idx - 1];
                    for (int r = 0; r < rep && idx < hlit + hdist; ++r) {
                        unpacked[idx++] = prev;
                    }
                } else if (sym == 17) {
                    std::uint32_t repRaw = 0;
                    if (!br.readBits(3, repRaw)) {
                        return InflateError("invalid repeat code 17 in dynamic Huffman header");
                    }
                    const int rep = static_cast<int>(repRaw) + 3;
                    for (int r = 0; r < rep && idx < hlit + hdist; ++r) {
                        unpacked[idx++] = 0;
                    }
                } else if (sym == 18) {
                    std::uint32_t repRaw = 0;
                    if (!br.readBits(7, repRaw)) {
                        return InflateError("invalid repeat code 18 in dynamic Huffman header");
                    }
                    const int rep = static_cast<int>(repRaw) + 11;
                    for (int r = 0; r < rep && idx < hlit + hdist; ++r) {
                        unpacked[idx++] = 0;
                    }
                } else {
                    return InflateError("unknown symbol in dynamic Huffman header");
                }
            }

            const std::span<const std::uint8_t> litSpan{unpacked.data(), static_cast<std::size_t>(hlit)};
            const std::span<const std::uint8_t> distSpan{unpacked.data() + hlit, static_cast<std::size_t>(hdist)};
            if (!litLenTree.build(litSpan) || !distTree.build(distSpan)) {
                return InflateError("invalid dynamic literal/distance Huffman tree");
            }
        } else {
            return InflateError("reserved deflate block type 3");
        }

        for (;;) {
            int sym = 0;
            if (!litLenTree.decode(br, sym)) {
                return InflateError("failed decoding literal/length symbol");
            }
            if (sym < 256) {
                if (out.size() >= maxOutputBytes) {
                    return InflateError("deflate output exceeds maximum allowed size");
                }
                out.push_back(static_cast<std::uint8_t>(sym));
            } else if (sym == 256) {
                break;
            } else {
                const int lenIdx = sym - 257;
                if (lenIdx < 0 || lenIdx >= static_cast<int>(kLenBase.size())) {
                    return InflateError("invalid length code in deflate stream");
                }
                std::uint32_t extraLen = 0;
                if (!br.readBits(kLenExtra[lenIdx], extraLen)) {
                    return InflateError("truncated extra length bits");
                }
                const auto matchLen = static_cast<std::size_t>(kLenBase[lenIdx] + static_cast<int>(extraLen));

                int distSym = 0;
                if (!distTree.decode(br, distSym) || distSym < 0 || distSym >= static_cast<int>(kDistBase.size())) {
                    return InflateError("invalid distance code in deflate stream");
                }
                std::uint32_t extraDist = 0;
                if (!br.readBits(kDistExtra[distSym], extraDist)) {
                    return InflateError("truncated extra distance bits");
                }
                const auto dist = static_cast<std::size_t>(kDistBase[distSym] + static_cast<int>(extraDist));
                if (dist == 0 || dist > out.size()) {
                    return InflateError("back-reference distance exceeds output buffer");
                }
                if (matchLen > maxOutputBytes || out.size() > maxOutputBytes - matchLen) {
                    return InflateError("deflate output exceeds maximum allowed size");
                }
                for (std::size_t i = 0; i < matchLen; ++i) {
                    out.push_back(out[out.size() - dist]);
                }
            }
        }
    }
    return out;
}

auto ZlibDecompress(const std::span<const std::uint8_t> data, const std::size_t maxOutputBytes)
        -> Expected<std::vector<std::uint8_t>> {
    if (data.size() < 6) {
        return InflateError("zlib stream too short");
    }
    const std::uint8_t cmf = data[0];
    const std::uint8_t flg = data[1];
    if ((cmf & 0x0Fu) != 8u || ((static_cast<unsigned>(cmf) << 8) + flg) % 31u != 0u) {
        return InflateError("invalid zlib header");
    }
    const std::size_t headerLen = (flg & 0x20u) != 0 ? 6u : 2u;
    if (data.size() < headerLen + 4) {
        return InflateError("truncated zlib stream");
    }
    return DeflateDecompress(data.subspan(headerLen, data.size() - headerLen - 4), maxOutputBytes);
}

auto GzipDecompress(const std::span<const std::uint8_t> data, const std::size_t maxOutputBytes)
        -> Expected<std::vector<std::uint8_t>> {
    if (data.size() < 18 || data[0] != 0x1Fu || data[1] != 0x8Bu || data[2] != 0x08u) {
        return InflateError("invalid gzip header");
    }
    const std::uint8_t flg = data[3];
    std::size_t        pos = 10;
    if ((flg & 0x04u) != 0) { // FEXTRA
        if (pos + 2 > data.size()) {
            return InflateError("truncated gzip FEXTRA");
        }
        const std::size_t xlen = data[pos] | (static_cast<std::size_t>(data[pos + 1]) << 8);
        if (xlen > data.size() - pos - 2) {
            return InflateError("truncated gzip FEXTRA payload");
        }
        pos += 2 + xlen;
    }
    if ((flg & 0x08u) != 0) { // FNAME
        while (pos < data.size() && data[pos] != 0) {
            ++pos;
        }
        if (pos >= data.size()) {
            return InflateError("unterminated gzip FNAME");
        }
        ++pos;
    }
    if ((flg & 0x10u) != 0) { // FCOMMENT
        while (pos < data.size() && data[pos] != 0) {
            ++pos;
        }
        if (pos >= data.size()) {
            return InflateError("unterminated gzip FCOMMENT");
        }
        ++pos;
    }
    if ((flg & 0x02u) != 0) { // FHCRC
        pos += 2;
    }
    if (pos + 8 > data.size()) {
        return InflateError("truncated gzip trailer");
    }
    return DeflateDecompress(data.subspan(pos, data.size() - pos - 8), maxOutputBytes);
}

} // namespace CloverNT::Core::Utils
