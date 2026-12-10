#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <vector>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] constexpr auto rotl32(const std::uint32_t x, const int n) noexcept -> std::uint32_t {
        return (x << n) | (x >> (32 - n));
    }

    [[nodiscard]] constexpr auto readBe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
    }

    [[nodiscard]] constexpr auto readLe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    }

    [[nodiscard]] constexpr auto readBe16(const std::uint8_t* p) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>((static_cast<unsigned>(p[0]) << 8) | p[1]);
    }

    [[nodiscard]] constexpr auto readLe16(const std::uint8_t* p) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(p[0] | (static_cast<unsigned>(p[1]) << 8));
    }

    struct Md5State {
        std::uint32_t                a0{0x67452301u};
        std::uint32_t                b0{0xefcdab89u};
        std::uint32_t                c0{0x98badcfeu};
        std::uint32_t                d0{0x10325476u};
        std::array<std::uint8_t, 64> buf{};
        std::size_t                  bufLen{};
        std::uint64_t                totalBytes{};

        void processBlock(const std::uint8_t* block) noexcept {
            static constexpr std::array s = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                             5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                                             4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                             6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
            static constexpr std::array K = {
                    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u,
                    0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u,
                    0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du,
                    0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u, 0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
                    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u,
                    0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
                    0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u, 0xf4292244u,
                    0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
                    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu,
                    0xeb86d391u};

            std::array<std::uint32_t, 16> M{};
            for (int i = 0; i < 16; ++i) {
                M[i] = readLe32(block + i * 4);
            }
            std::uint32_t A = a0, B = b0, C = c0, D = d0;
            for (int i = 0; i < 64; ++i) {
                std::uint32_t F = 0;
                int           g = 0;
                if (i < 16) {
                    F = (B & C) | ((~B) & D);
                    g = i;
                } else if (i < 32) {
                    F = (D & B) | ((~D) & C);
                    g = (5 * i + 1) % 16;
                } else if (i < 48) {
                    F = B ^ C ^ D;
                    g = (3 * i + 5) % 16;
                } else {
                    F = C ^ (B | (~D));
                    g = (7 * i) % 16;
                }
                F = F + A + K[i] + M[g];
                A = D;
                D = C;
                C = B;
                B = B + rotl32(F, s[i]);
            }
            a0 += A;
            b0 += B;
            c0 += C;
            d0 += D;
        }

        void update(const std::uint8_t* p, std::size_t len) noexcept {
            totalBytes += len;
            if (bufLen > 0) {
                const std::size_t take = std::min(len, 64 - bufLen);
                std::memcpy(buf.data() + bufLen, p, take);
                bufLen += take;
                p += take;
                len -= take;
                if (bufLen == 64) {
                    processBlock(buf.data());
                    bufLen = 0;
                }
            }
            while (len >= 64) {
                processBlock(p);
                p += 64;
                len -= 64;
            }
            if (len > 0) {
                std::memcpy(buf.data(), p, len);
                bufLen = len;
            }
        }

        [[nodiscard]] auto finalize() noexcept -> std::array<std::uint8_t, 16> {
            std::array<std::uint8_t, 128> tail{};
            if (bufLen > 0) {
                std::memcpy(tail.data(), buf.data(), bufLen);
            }
            tail[bufLen]               = 0x80u;
            const std::size_t   padLen = (bufLen < 56) ? 64 : 128;
            const std::uint64_t bitLen = totalBytes * 8u;
            for (int i = 0; i < 8; ++i) {
                tail[padLen - 8 + i] = static_cast<std::uint8_t>((bitLen >> (i * 8)) & 0xFFu);
            }
            processBlock(tail.data());
            if (padLen == 128) {
                processBlock(tail.data() + 64);
            }
            std::array<std::uint8_t, 16>       digest{};
            const std::array<std::uint32_t, 4> words = {a0, b0, c0, d0};
            for (int w = 0; w < 4; ++w) {
                for (int b = 0; b < 4; ++b) {
                    digest[w * 4 + b] = static_cast<std::uint8_t>((words[w] >> (b * 8)) & 0xFFu);
                }
            }
            return digest;
        }
    };

    struct Sha1State {
        std::uint32_t                h0{0x67452301u};
        std::uint32_t                h1{0xEFCDAB89u};
        std::uint32_t                h2{0x98BADCFEu};
        std::uint32_t                h3{0x10325476u};
        std::uint32_t                h4{0xC3D2E1F0u};
        std::array<std::uint8_t, 64> buf{};
        std::size_t                  bufLen{};
        std::uint64_t                totalBytes{};

        void processBlock(const std::uint8_t* block) noexcept {
            std::array<std::uint32_t, 80> w{};
            for (int i = 0; i < 16; ++i) {
                w[i] = readBe32(block + i * 4);
            }
            for (int i = 16; i < 80; ++i) {
                w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
            }
            std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
            for (int i = 0; i < 80; ++i) {
                std::uint32_t f;
                std::uint32_t k;
                if (i < 20) {
                    f = (b & c) | ((~b) & d);
                    k = 0x5A827999u;
                } else if (i < 40) {
                    f = b ^ c ^ d;
                    k = 0x6ED9EBA1u;
                } else if (i < 60) {
                    f = (b & c) | (b & d) | (c & d);
                    k = 0x8F1BBCDCu;
                } else {
                    f = b ^ c ^ d;
                    k = 0xCA62C1D6u;
                }
                const std::uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
                e                        = d;
                d                        = c;
                c                        = rotl32(b, 30);
                b                        = a;
                a                        = temp;
            }
            h0 += a;
            h1 += b;
            h2 += c;
            h3 += d;
            h4 += e;
        }

        void update(const std::uint8_t* p, std::size_t len) noexcept {
            totalBytes += len;
            if (bufLen > 0) {
                const std::size_t take = std::min(len, 64 - bufLen);
                std::memcpy(buf.data() + bufLen, p, take);
                bufLen += take;
                p += take;
                len -= take;
                if (bufLen == 64) {
                    processBlock(buf.data());
                    bufLen = 0;
                }
            }
            while (len >= 64) {
                processBlock(p);
                p += 64;
                len -= 64;
            }
            if (len > 0) {
                std::memcpy(buf.data(), p, len);
                bufLen = len;
            }
        }

        [[nodiscard]] auto finalize() noexcept -> std::array<std::uint8_t, 20> {
            std::array<std::uint8_t, 128> tail{};
            if (bufLen > 0) {
                std::memcpy(tail.data(), buf.data(), bufLen);
            }
            tail[bufLen]               = 0x80u;
            const std::size_t   padLen = (bufLen < 56) ? 64 : 128;
            const std::uint64_t bitLen = totalBytes * 8u;
            for (int i = 0; i < 8; ++i) {
                tail[padLen - 1 - i] = static_cast<std::uint8_t>((bitLen >> (i * 8)) & 0xFFu);
            }
            processBlock(tail.data());
            if (padLen == 128) {
                processBlock(tail.data() + 64);
            }
            std::array<std::uint8_t, 20> digest{};
            const std::array             words = {h0, h1, h2, h3, h4};
            for (int w = 0; w < 5; ++w) {
                digest[w * 4 + 0] = static_cast<std::uint8_t>((words[w] >> 24) & 0xFFu);
                digest[w * 4 + 1] = static_cast<std::uint8_t>((words[w] >> 16) & 0xFFu);
                digest[w * 4 + 2] = static_cast<std::uint8_t>((words[w] >> 8) & 0xFFu);
                digest[w * 4 + 3] = static_cast<std::uint8_t>(words[w] & 0xFFu);
            }
            return digest;
        }
    };

    auto readFileBytes(const std::filesystem::path& path, const std::size_t maxBytes = 0)
            -> Expected<std::vector<std::uint8_t>> {
        std::ifstream ifs(path, std::ios::binary | std::ios::ate);
        if (!ifs) {
            return unexpected(makeError(
                    ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
        }
        const auto fileSize = static_cast<std::size_t>(ifs.tellg());
        const auto toRead   = (maxBytes > 0 && maxBytes < fileSize) ? maxBytes : fileSize;
        ifs.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> buf(toRead);
        if (toRead > 0 && !ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(toRead))) {
            return unexpected(makeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed reading file: " + path.string()));
        }
        return buf;
    }

    [[nodiscard]] auto paethPredictor(const int a, const int b, const int c) noexcept -> std::uint8_t {
        const int p  = a + b - c;
        const int pa = std::abs(p - a);
        const int pb = std::abs(p - b);
        const int pc = std::abs(p - c);
        if (pa <= pb && pa <= pc)
            return static_cast<std::uint8_t>(a);
        if (pb <= pc)
            return static_cast<std::uint8_t>(b);
        return static_cast<std::uint8_t>(c);
    }

} // namespace

auto bytesToHex(const std::span<const std::uint8_t> bytes, const bool upper) -> std::string {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        out[i * 2]     = digits[(bytes[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = digits[bytes[i] & 0x0Fu];
    }
    return out;
}

auto hexToBytes(const std::string_view hex) -> std::vector<std::uint8_t> {
    auto nibble = [](const char c) noexcept -> int {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    std::vector<std::uint8_t> out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            break;
        }
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

auto md5Bytes(const std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 16> {
    Md5State state;
    if (!data.empty()) {
        state.update(data.data(), data.size());
    }
    return state.finalize();
}

auto md5Hex(const std::span<const std::uint8_t> data) -> std::string {
    const auto d = md5Bytes(data);
    return bytesToHex(d);
}

auto md5StringHex(const std::string_view text) -> std::string {
    return md5Hex(std::span{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}

auto md5FileHex(const std::filesystem::path& path) -> Expected<std::string> {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return unexpected(
                makeError(ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
    }
    Md5State                        md5;
    std::array<std::uint8_t, 65536> chunk{};
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(chunk.data()), chunk.size());
        const auto got = static_cast<std::size_t>(ifs.gcount());
        if (got > 0) {
            md5.update(chunk.data(), got);
        }
    }
    if (ifs.bad()) {
        return unexpected(makeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed reading file: " + path.string()));
    }
    return bytesToHex(md5.finalize());
}

auto sha1Bytes(const std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 20> {
    Sha1State state;
    if (!data.empty()) {
        state.update(data.data(), data.size());
    }
    return state.finalize();
}

auto sha1Hex(const std::span<const std::uint8_t> data) -> std::string {
    const auto d = sha1Bytes(data);
    return bytesToHex(d);
}

auto sha1FileHex(const std::filesystem::path& path) -> Expected<std::string> {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return unexpected(
                makeError(ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
    }
    Sha1State                       sha1;
    std::array<std::uint8_t, 65536> chunk{};
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const auto got = static_cast<std::size_t>(ifs.gcount());
        if (got > 0) {
            sha1.update(chunk.data(), got);
        }
    }
    if (ifs.bad()) {
        return unexpected(makeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed reading file: " + path.string()));
    }
    return bytesToHex(sha1.finalize());
}

auto hashFileStream(const std::filesystem::path& path) -> Expected<FileHashSummary> {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return unexpected(
                makeError(ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
    }
    Md5State                        md5;
    Sha1State                       sha1;
    std::int64_t                    total = 0;
    std::array<std::uint8_t, 65536> chunk{};
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(chunk.data()), chunk.size());
        const auto got = static_cast<std::size_t>(ifs.gcount());
        if (got > 0) {
            md5.update(chunk.data(), got);
            sha1.update(chunk.data(), got);
            total += static_cast<std::int64_t>(got);
        }
    }
    if (ifs.bad()) {
        return unexpected(makeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed reading file: " + path.string()));
    }
    return FileHashSummary{
            .fileSize = total,
            .md5Hex   = bytesToHex(md5.finalize()),
            .sha1Hex  = bytesToHex(sha1.finalize()),
    };
}

auto base64Encode(const std::span<const std::uint8_t> bytes) -> std::string {
    static constexpr const char* kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string                  out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 2 < bytes.size()) {
        const std::uint32_t n = (static_cast<std::uint32_t>(bytes[i]) << 16) |
                                (static_cast<std::uint32_t>(bytes[i + 1]) << 8) | bytes[i + 2];
        out.push_back(kAlphabet[(n >> 18) & 63u]);
        out.push_back(kAlphabet[(n >> 12) & 63u]);
        out.push_back(kAlphabet[(n >> 6) & 63u]);
        out.push_back(kAlphabet[n & 63u]);
        i += 3;
    }
    if (i < bytes.size()) {
        std::uint32_t n = static_cast<std::uint32_t>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) {
            n |= static_cast<std::uint32_t>(bytes[i + 1]) << 8;
        }
        out.push_back(kAlphabet[(n >> 18) & 63u]);
        out.push_back(kAlphabet[(n >> 12) & 63u]);
        out.push_back((i + 1 < bytes.size()) ? kAlphabet[(n >> 6) & 63u] : '=');
        out.push_back('=');
    }
    return out;
}

auto base64Decode(const std::string_view encoded) -> Expected<std::vector<std::uint8_t>> {
    static constexpr auto kTable = []() consteval {
        std::array<int, 256> t{};
        t.fill(-1);
        for (int i = 0; i < 26; ++i) {
            t['A' + i] = i;
            t['a' + i] = 26 + i;
        }
        for (int i = 0; i < 10; ++i) {
            t['0' + i] = 52 + i;
        }
        t['+'] = 62;
        t['-'] = 62;
        t['/'] = 63;
        t['_'] = 63;
        return t;
    }();

    std::vector<std::uint8_t> out;
    out.reserve((encoded.size() * 3) / 4);
    std::uint32_t val  = 0;
    int           bits = -8;
    for (const unsigned char ch: encoded) {
        if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
            continue;
        }
        if (ch == '=') {
            break;
        }
        const int decoded = kTable[ch];
        if (decoded < 0) {
            return unexpected(makeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "invalid base64 input"));
        }
        val = (val << 6) | static_cast<std::uint32_t>(decoded);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<std::uint8_t>((val >> bits) & 0xFFu));
            bits -= 8;
        }
    }
    return out;
}

auto computeBkn(const std::string_view skey) noexcept -> std::int64_t {
    std::int64_t hash = 5381;
    for (const unsigned char ch: skey) {
        hash += (hash << 5) + static_cast<std::int64_t>(ch);
    }
    return hash & 0x7FFFFFFFLL;
}

auto inspectImage(const std::span<const std::uint8_t> data) -> ImageInspection {
    ImageInspection info{};
    if (data.size() < 12) {
        return info;
    }

    // PNG / APNG: 89 50 4E 47 0D 0A 1A 0A
    if (data.size() >= 24 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47) {
        info.width      = static_cast<std::int32_t>(readBe32(data.data() + 16));
        info.height     = static_cast<std::int32_t>(readBe32(data.data() + 20));
        info.ntPicType  = 1001;
        info.extension  = "png";
        info.valid      = (info.width > 0 && info.height > 0);
        std::size_t pos = 8;
        while (pos + 12u <= data.size()) {
            const auto len = readBe32(data.data() + pos);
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
        info.width      = readLe16(data.data() + 6);
        info.height     = readLe16(data.data() + 8);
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
            const auto chunkLen = readLe32(data.data() + pos + 4);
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
                info.width  = readLe16(cp + 6) & 0x3FFFu;
                info.height = readLe16(cp + 8) & 0x3FFFu;
                info.valid  = info.width > 0 && info.height > 0;
                break;
            }
            if (std::memcmp(data.data() + pos, "VP8L", 4) == 0 && chunkLen >= 5 && cp[0] == 0x2Fu) {
                const std::uint32_t bits = readLe32(cp + 1);
                info.width               = static_cast<std::int32_t>((bits & 0x3FFFu) + 1);
                info.height              = static_cast<std::int32_t>(((bits >> 14) & 0x3FFFu) + 1);
                info.valid               = info.width > 0 && info.height > 0;
                break;
            }
            pos += 8u + static_cast<std::size_t>(chunkLen) + (chunkLen & 1u);
        }
        return info;
    }

    // BMP: BM
    if (data.size() >= 26 && data[0] == 'B' && data[1] == 'M') {
        info.width     = std::abs(static_cast<std::int32_t>(readLe32(data.data() + 18)));
        info.height    = std::abs(static_cast<std::int32_t>(readLe32(data.data() + 22)));
        info.ntPicType = 1005;
        info.extension = "bmp";
        info.valid     = (info.width > 0 && info.height > 0);
        return info;
    }

    // JPEG: FF D8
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
            const auto segLen = readBe16(data.data() + pos);
            if (segLen < 2 || pos + segLen > data.size()) {
                break;
            }
            if ((marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
                (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF)) {
                if (segLen >= 7) {
                    info.height = readBe16(data.data() + pos + 3);
                    info.width  = readBe16(data.data() + pos + 5);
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
        const auto ftypLen = readBe32(data.data());
        if (ftypLen >= 16 && ftypLen <= data.size()) {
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
                        const auto boxLen = readBe32(data.data() + pos);
                        if (boxLen >= 20 && pos + 20 <= data.size()) {
                            const auto w = static_cast<std::int32_t>(readBe32(data.data() + pos + 12));
                            const auto h = static_cast<std::int32_t>(readBe32(data.data() + pos + 16));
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

auto inspectImageFile(const std::filesystem::path& path) -> ImageInspection {
    if (const auto bytes = readFileBytes(path, 256 * 1024); bytes) {
        return inspectImage(*bytes);
    }
    return ImageInspection{};
}

auto inspectAudio(const std::span<const std::uint8_t> data) -> AudioInspection {
    AudioInspection info{};
    if (data.size() < 6) {
        return info;
    }

    // Tencent SILK v3 (optional leading 0x02 before "#!SILK_V3")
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
            const auto blockBytes = static_cast<std::int16_t>(readLe16(data.data() + pos));
            pos += 2;
            if (blockBytes < 0 || pos + static_cast<std::size_t>(blockBytes) > data.size()) {
                break;
            }
            frameLengths.push_back(static_cast<std::uint16_t>(blockBytes));
            pos += static_cast<std::size_t>(blockBytes);
        }
        info.durationSeconds =
                (std::max) (1, static_cast<std::int32_t>(std::ceil(static_cast<double>(frameLengths.size()) * 0.02)));
        if (!frameLengths.empty()) {
            for (std::size_t w = 0; w < info.waveAmplitudes.size(); ++w) {
                const std::size_t beg = (frameLengths.size() * w) / info.waveAmplitudes.size();
                const std::size_t end =
                        (std::max) (beg + 1, (frameLengths.size() * (w + 1)) / info.waveAmplitudes.size());
                std::uint64_t sum = 0;
                std::size_t   cnt = 0;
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

    // AMR-NB: "#!AMR\n" & AMR-WB: "#!AMR-WB\n"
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
        info.durationSeconds = (std::max) (1, static_cast<std::int32_t>(std::ceil(static_cast<double>(frames) * 0.02)));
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
        info.durationSeconds = (std::max) (1, static_cast<std::int32_t>(std::ceil(static_cast<double>(frames) * 0.02)));
        return info;
    }

    // WAV: RIFF....WAVE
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
            const auto chunkLen = readLe32(data.data() + pos + 4);
            if (chunkLen > data.size() - pos - 8u) {
                if (std::memcmp(data.data() + pos, "data", 4) == 0) {
                    dataOffset = pos + 8u;
                    dataSize   = data.size() - dataOffset;
                }
                break;
            }
            if (std::memcmp(data.data() + pos, "fmt ", 4) == 0 && chunkLen >= 16) {
                audioFormat   = readLe16(data.data() + pos + 8);
                byteRate      = readLe32(data.data() + pos + 16);
                bitsPerSample = readLe16(data.data() + pos + 22);
            } else if (std::memcmp(data.data() + pos, "data", 4) == 0) {
                dataOffset = pos + 8u;
                dataSize   = chunkLen;
                break;
            }
            pos += 8u + static_cast<std::size_t>(chunkLen) + (chunkLen & 1u);
        }
        if (byteRate > 0 && dataSize > 0) {
            info.durationSeconds =
                    (std::max) (1, static_cast<std::int32_t>(std::ceil(static_cast<double>(dataSize) / byteRate)));
        }
        if (dataOffset > 0 && dataSize > 0 && dataOffset + dataSize <= data.size()) {
            const auto pcm        = data.subspan(dataOffset, dataSize);
            const auto sampleStep = (std::max<std::size_t>) (1, bitsPerSample / 8);
            const auto totalSamps = pcm.size() / sampleStep;
            if (totalSamps > 0) {
                for (std::size_t w = 0; w < info.waveAmplitudes.size(); ++w) {
                    const std::size_t beg    = totalSamps * w / info.waveAmplitudes.size();
                    const std::size_t end    = (std::max) (beg + 1, totalSamps * (w + 1) / info.waveAmplitudes.size());
                    const std::size_t stride = (std::max<std::size_t>) (1, (end - beg) / 64);
                    double            acc    = 0.0;
                    std::size_t       cnt    = 0;
                    for (std::size_t s = beg; s < end && s < totalSamps; s += stride) {
                        const auto off = s * sampleStep;
                        double     amp = 0.0;
                        if (audioFormat == 1 && bitsPerSample == 8) {
                            amp = std::abs(static_cast<int>(pcm[off]) - 128) / 128.0;
                        } else if (audioFormat == 1 && bitsPerSample == 16 && off + 2 <= pcm.size()) {
                            const auto v = static_cast<std::int16_t>(readLe16(pcm.data() + off));
                            amp          = std::abs(v) / 32768.0;
                        } else if (audioFormat == 1 && bitsPerSample == 24 && off + 3 <= pcm.size()) {
                            std::int32_t v = pcm[off] | (pcm[off + 1] << 8) | (pcm[off + 2] << 16);
                            if (v & 0x800000)
                                v |= ~0xFFFFFF;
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

    // OGG (Opus / Vorbis): "OggS"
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
                const auto sr = readLe32(pkt0 + 12);
                if (sr > 0) {
                    sampleRate = sr;
                }
            }
        }
        // Scan backwards for last OggS page header to read 64-bit granule_position at +6..13
        for (std::size_t i = data.size() - 14; i > 0; --i) {
            if (data[i] == 'O' && data[i + 1] == 'g' && data[i + 2] == 'g' && data[i + 3] == 'S' && data[i + 4] == 0) {
                const std::uint64_t granule = static_cast<std::uint64_t>(readLe32(data.data() + i + 6)) |
                                              (static_cast<std::uint64_t>(readLe32(data.data() + i + 10)) << 32);
                if (granule > 0 && granule != ~std::uint64_t{0} && sampleRate > 0) {
                    info.durationSeconds = (std::max) (1,
                                                       static_cast<std::int32_t>(
                                                               std::ceil(static_cast<double>(granule) / sampleRate)));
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
            if (verBits != 1 && layerBits == 1 && brIdx > 0 && brIdx < 15 && srIdx < 3) { // Layer III
                static constexpr int kBitratesV1[16] = {
                        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
                static constexpr int kBitratesV2[16] = {
                        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
                static constexpr int kSampleRates[3] = {44100, 48000, 32000};
                const bool           isMpeg1         = (verBits == 3);
                const int            kbps            = isMpeg1 ? kBitratesV1[brIdx] : kBitratesV2[brIdx];
                int                  sr              = kSampleRates[srIdx];
                if (verBits == 2)
                    sr /= 2;
                else if (verBits == 0)
                    sr /= 4;
                const int samplesPerFrame = isMpeg1 ? 1152 : 576;

                info.format = "mp3";
                info.valid  = true;
                // Check Xing / Info VBR frame count inside first frame
                const bool isMono = ((data[mp3Pos + 3] >> 6) & 0x03) == 3;
                if (const auto xingOff = mp3Pos + 4u + (isMpeg1 ? (isMono ? 17u : 32u) : (isMono ? 9u : 17u));
                    xingOff + 12 <= data.size() && (std::memcmp(data.data() + xingOff, "Xing", 4) == 0 ||
                                                    std::memcmp(data.data() + xingOff, "Info", 4) == 0)) {
                    if (const auto flags = readBe32(data.data() + xingOff + 4); (flags & 0x01u) != 0) {
                        if (const auto frames = readBe32(data.data() + xingOff + 8); frames > 0 && sr > 0) {
                            info.durationSeconds =
                                    (std::max) (1,
                                                static_cast<std::int32_t>(
                                                        std::ceil(static_cast<double>(frames) * samplesPerFrame / sr)));
                            return info;
                        }
                    }
                }
                if (kbps > 0) {
                    const auto audioBytes = data.size() - mp3Pos;
                    info.durationSeconds =
                            (std::max) (1,
                                        static_cast<std::int32_t>(
                                                std::ceil(static_cast<double>(audioBytes) * 8.0 / (kbps * 1000.0))));
                }
                return info;
            }
        }
        ++mp3Pos;
    }

    return info;
}

auto inspectAudioFile(const std::filesystem::path& path) -> AudioInspection {
    if (const auto bytes = readFileBytes(path); bytes) {
        return inspectAudio(*bytes);
    }
    return AudioInspection{};
}

auto inspectVideo(const std::span<const std::uint8_t> data) -> VideoInspection {
    VideoInspection info{};
    if (data.size() < 16) {
        return info;
    }

    auto readBe64 = [](const std::uint8_t* p) noexcept -> std::uint64_t {
        return (static_cast<std::uint64_t>(readBe32(p)) << 32) | static_cast<std::uint64_t>(readBe32(p + 4));
    };

    auto scanIsoBoxes = [&](auto&& self, const std::size_t begin, const std::size_t end) -> void {
        std::size_t pos = begin;
        while (pos + 8 <= end && pos + 8 <= data.size()) {
            std::uint64_t boxSize = readBe32(data.data() + pos);
            std::size_t   hdrSize = 8;
            const char*   type    = reinterpret_cast<const char*>(data.data() + pos + 4);
            if (boxSize == 1) {
                if (pos + 16 > end || pos + 16 > data.size()) {
                    break;
                }
                boxSize = readBe64(data.data() + pos + 8);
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
                    const auto timescale = readBe32(data.data() + payloadPos + 12);
                    if (const auto duration = readBe32(data.data() + payloadPos + 16); timescale > 0 && duration > 0) {
                        info.durationSeconds = (std::max) (1,
                                                           static_cast<std::int32_t>(std::llround(
                                                                   static_cast<double>(duration) / timescale)));
                        info.valid           = true;
                    }
                } else if (version == 1 && payloadPos + 32 <= payloadEnd) {
                    const auto timescale = readBe32(data.data() + payloadPos + 20);
                    if (const auto duration = readBe64(data.data() + payloadPos + 24); timescale > 0 && duration > 0) {
                        info.durationSeconds = (std::max) (1,
                                                           static_cast<std::int32_t>(std::llround(
                                                                   static_cast<double>(duration) / timescale)));
                        info.valid           = true;
                    }
                }
            } else if (std::memcmp(type, "tkhd", 4) == 0 && info.width == 0 && info.height == 0) {
                const std::uint8_t version = data[payloadPos];
                const std::size_t  matOff  = (version == 1) ? (payloadPos + 52) : (payloadPos + 40);
                const std::size_t  whOff   = (version == 1) ? (payloadPos + 88) : (payloadPos + 76);
                if (whOff + 8 <= payloadEnd) {
                    const auto wFixed = readBe32(data.data() + whOff);
                    const auto hFixed = readBe32(data.data() + whOff + 4);
                    if (wFixed > 0 && hFixed > 0) {
                        auto w = static_cast<std::int32_t>(wFixed >> 16);
                        auto h = static_cast<std::int32_t>(hFixed >> 16);
                        if (matOff + 20 <= payloadEnd) {
                            const auto a = static_cast<std::int32_t>(readBe32(data.data() + matOff));
                            const auto b = static_cast<std::int32_t>(readBe32(data.data() + matOff + 4));
                            const auto c = static_cast<std::int32_t>(readBe32(data.data() + matOff + 12));
                            const auto d = static_cast<std::int32_t>(readBe32(data.data() + matOff + 16));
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

auto inspectVideoFile(const std::filesystem::path& path) -> VideoInspection {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return VideoInspection{};
    }
    const auto endPos = ifs.tellg();
    if (endPos <= 0) {
        return VideoInspection{};
    }
    const auto totalSize = static_cast<std::uint64_t>(endPos);
    auto       readBe64  = [](const std::uint8_t* p) noexcept -> std::uint64_t {
        return (static_cast<std::uint64_t>(readBe32(p)) << 32) | static_cast<std::uint64_t>(readBe32(p + 4));
    };

    std::uint64_t pos = 0;
    while (pos + 8u <= totalSize) {
        std::uint8_t hdr[16]{};
        ifs.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
        if (!ifs.read(reinterpret_cast<char*>(hdr), 8)) {
            break;
        }
        std::uint64_t boxSize = readBe32(hdr);
        std::uint64_t hdrSize = 8;
        if (boxSize == 1) {
            if (pos + 16u > totalSize || !ifs.read(reinterpret_cast<char*>(hdr + 8), 8)) {
                break;
            }
            boxSize = readBe64(hdr + 8);
            hdrSize = 16;
        } else if (boxSize == 0) {
            boxSize = totalSize - pos;
        }
        if (boxSize < hdrSize || pos + boxSize > totalSize) {
            break;
        }
        if (std::memcmp(hdr + 4, "moov", 4) == 0 && boxSize <= 64u * 1024u * 1024u) {
            std::vector<std::uint8_t> moovBuf(boxSize);
            ifs.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
            if (ifs.read(reinterpret_cast<char*>(moovBuf.data()), static_cast<std::streamsize>(moovBuf.size()))) {
                return inspectVideo(moovBuf);
            }
            break;
        }
        pos += boxSize;
    }
    return VideoInspection{};
}

auto renderPngQrToTerminal(const std::span<const std::uint8_t> pngBytes) -> Expected<std::string> {
    if (pngBytes.size() < 33 || pngBytes[0] != 0x89 || pngBytes[1] != 0x50 || pngBytes[2] != 0x4E ||
        pngBytes[3] != 0x47) {
        return unexpected(makeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "invalid PNG signature"));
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
        const std::uint32_t len = readBe32(pngBytes.data() + pos);
        if (len > pngBytes.size() - pos - 12u) {
            break;
        }
        const std::uint8_t* typePtr  = pngBytes.data() + pos + 4;
        const std::uint8_t* chunkPtr = pngBytes.data() + pos + 8;

        if (std::memcmp(typePtr, "IHDR", 4) == 0 && len >= 13) {
            width           = readBe32(chunkPtr);
            height          = readBe32(chunkPtr + 4);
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

    if (width == 0 || height == 0 || idatCompressed.empty()) {
        return unexpected(makeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "incomplete PNG chunks"));
    }
    if (interlaceMethod != 0) {
        return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::Unsupported, "interlaced PNG unsupported"));
    }

    auto rawStream = zlibDecompress(idatCompressed);
    if (!rawStream) {
        return unexpected(std::move(rawStream).error());
    }

    int channels = 1;
    if (colorType == 2)
        channels = 3;
    else if (colorType == 4)
        channels = 2;
    else if (colorType == 6)
        channels = 4;

    const std::size_t bitsPerPixel = static_cast<std::size_t>(bitDepth) * static_cast<std::size_t>(channels);
    const std::size_t bpp          = (bitsPerPixel + 7) / 8;
    const std::size_t stride       = (static_cast<std::size_t>(width) * bitsPerPixel + 7) / 8;

    if (rawStream->size() < static_cast<std::size_t>(height) * (1 + stride)) {
        return unexpected(makeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "truncated PNG scanlines"));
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
                dst[x] = static_cast<std::uint8_t>(raw + a & 0xFF);
                break;
            case 2:
                dst[x] = static_cast<std::uint8_t>(raw + b & 0xFF);
                break;
            case 3:
                dst[x] = static_cast<std::uint8_t>(raw + ((a + b) >> 1) & 0xFF);
                break;
            case 4:
                dst[x] = static_cast<std::uint8_t>(raw + paethPredictor(a, b, c) & 0xFF);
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
            if (bitDepth < 8) {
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
                minX = (std::min) (minX, x);
                minY = (std::min) (minY, y);
                maxX = (std::max) (maxX, x);
                maxY = (std::max) (maxY, y);
            }
        }
    }
    if (minX > maxX || minY > maxY) {
        return unexpected(makeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "blank QR image"));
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
            (std::max) (1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(run) / 7.0)));
    const std::uint32_t modulesX =
            (std::max) (1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(maxX - minX + 1) / modulePx)));
    const std::uint32_t modulesY =
            (std::max) (1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(maxY - minY + 1) / modulePx)));

    auto sampleModule = [&](const int mx, const int my) -> bool {
        if (mx < 0 || my < 0 || static_cast<std::uint32_t>(mx) >= modulesX ||
            static_cast<std::uint32_t>(my) >= modulesY) {
            return false; // quiet zone = light
        }
        const std::uint32_t px =
                (std::min) (width - 1, minX + static_cast<std::uint32_t>(mx) * modulePx + modulePx / 2);
        const std::uint32_t py =
                (std::min) (height - 1, minY + static_cast<std::uint32_t>(my) * modulePx + modulePx / 2);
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
                rendered += "\xE2\x96\x88"; // █
            } else if (!topDark && bottomDark) {
                rendered += "\xE2\x96\x80"; // ▀
            } else if (topDark && !bottomDark) {
                rendered += "\xE2\x96\x84"; // ▄
            } else {
                rendered += ' ';
            }
        }
        rendered += '\n';
    }
    return rendered;
}

} // namespace CloverNT::Core::NtEngine
