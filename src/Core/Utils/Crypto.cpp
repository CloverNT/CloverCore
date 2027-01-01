#include <CloverNT/Core/Utils/Crypto.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>

namespace CloverNT::Core::Utils {

namespace {

    consteval auto MakeCrc32Table() noexcept -> std::array<std::uint32_t, 256> {
        std::array<std::uint32_t, 256> table{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            table[i] = c;
        }
        return table;
    }

    constexpr auto kCrc32Table = MakeCrc32Table();

    [[nodiscard]] constexpr auto Rotl32(const std::uint32_t x, const int n) noexcept -> std::uint32_t {
        return (x << n) | (x >> (32 - n));
    }

    [[nodiscard]] constexpr auto ReadBe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
    }

    [[nodiscard]] constexpr auto ReadLe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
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
            for (std::size_t i = 0; i < 16; ++i) {
                M[i] = ReadLe32(block + i * 4);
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
                    g = 7 * i % 16;
                }
                F = F + A + K[i] + M[g];
                A = D;
                D = C;
                C = B;
                B = B + Rotl32(F, s[i]);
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
            for (std::size_t i = 0; i < 16; ++i) {
                w[i] = ReadBe32(block + i * 4);
            }
            for (int i = 16; i < 80; ++i) {
                w[i] = Rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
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
                const std::uint32_t temp = Rotl32(a, 5) + f + e + k + w[i];
                e                        = d;
                d                        = c;
                c                        = Rotl32(b, 30);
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

} // namespace

auto Crc32(const std::span<const std::uint8_t> data) noexcept -> std::uint32_t {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const auto b: data) {
        crc = kCrc32Table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

auto BytesToHex(const std::span<const std::uint8_t> bytes, const bool upper) -> std::string {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        out[i * 2]     = digits[(bytes[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = digits[bytes[i] & 0x0Fu];
    }
    return out;
}

auto HexToBytes(const std::string_view hex) -> std::vector<std::uint8_t> {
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

auto Md5Bytes(const std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 16> {
    Md5State state;
    if (!data.empty()) {
        state.update(data.data(), data.size());
    }
    return state.finalize();
}

auto Md5Hex(const std::span<const std::uint8_t> data) -> std::string {
    const auto d = Md5Bytes(data);
    return BytesToHex(d);
}

auto Md5StringHex(const std::string_view text) -> std::string {
    return Md5Hex(std::span{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}

auto Md5FileHex(const std::filesystem::path& path) -> Expected<std::string> {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return Unexpected(
                MakeError(ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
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
        return Unexpected(MakeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed reading file: " + path.string()));
    }
    return BytesToHex(md5.finalize());
}

auto Sha1Bytes(const std::span<const std::uint8_t> data) noexcept -> std::array<std::uint8_t, 20> {
    Sha1State state;
    if (!data.empty()) {
        state.update(data.data(), data.size());
    }
    return state.finalize();
}

auto Sha1Hex(const std::span<const std::uint8_t> data) -> std::string {
    const auto d = Sha1Bytes(data);
    return BytesToHex(d);
}

auto Sha1FileHex(const std::filesystem::path& path) -> Expected<std::string> {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return Unexpected(
                MakeError(ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
    }
    Sha1State                       sha1;
    std::array<std::uint8_t, 65536> chunk{};
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(chunk.data()), chunk.size());
        const auto got = static_cast<std::size_t>(ifs.gcount());
        if (got > 0) {
            sha1.update(chunk.data(), got);
        }
    }
    if (ifs.bad()) {
        return Unexpected(MakeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed reading file: " + path.string()));
    }
    return BytesToHex(sha1.finalize());
}

auto HashFileStream(const std::filesystem::path& path) -> Expected<FileHashSummary> {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return Unexpected(
                MakeError(ErrorCategory::Filesystem, CommonErrorCode::NotFound, "cannot open file: " + path.string()));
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
        return Unexpected(MakeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed reading file: " + path.string()));
    }
    return FileHashSummary{
            .fileSize = total,
            .md5Hex   = BytesToHex(md5.finalize()),
            .sha1Hex  = BytesToHex(sha1.finalize()),
    };
}

auto Base64Encode(const std::span<const std::uint8_t> bytes) -> std::string {
    static constexpr auto kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string           out;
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
        out.push_back(i + 1 < bytes.size() ? kAlphabet[(n >> 6) & 63u] : '=');
        out.push_back('=');
    }
    return out;
}

auto Base64Decode(const std::string_view encoded) -> Expected<std::vector<std::uint8_t>> {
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
            return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::ParseFailed, "invalid base64 input"));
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

} // namespace CloverNT::Core::Utils
