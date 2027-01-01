#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace CloverNT::Utils {

struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] auto operator()(const std::string_view sv) const noexcept -> std::size_t {
        return std::hash<std::string_view>{}(sv);
    }

    [[nodiscard]] auto operator()(const std::string& s) const noexcept -> std::size_t {
        return std::hash<std::string_view>{}(s);
    }

    [[nodiscard]] auto operator()(const char* s) const noexcept -> std::size_t {
        return std::hash<std::string_view>{}(s != nullptr ? std::string_view{s} : std::string_view{});
    }
};

template <class V>
using StringMap = std::unordered_map<std::string, V, TransparentStringHash, std::equal_to<>>;

using StringSet = std::unordered_set<std::string, TransparentStringHash, std::equal_to<>>;

[[nodiscard]] constexpr auto ToLowerAsciiChar(const char ch) noexcept -> char {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

[[nodiscard]] inline auto AsciiLower(const std::string_view sv) -> std::string {
    std::string out;
    out.reserve(sv.size());
    for (const char ch: sv) {
        out.push_back(ToLowerAsciiChar(ch));
    }
    return out;
}

[[nodiscard]] constexpr bool IequalsAscii(const std::string_view a, const std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ToLowerAsciiChar(a[i]) != ToLowerAsciiChar(b[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline auto PathToUtf8(const std::filesystem::path& path) -> std::string {
    const auto u8 = path.u8string();
    return std::string{reinterpret_cast<const char*>(u8.data()), u8.size()};
}

[[nodiscard]] inline auto Utf8ToPath(const std::string_view utf8) -> std::filesystem::path {
    return std::filesystem::path{std::u8string_view{reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()}};
}

[[nodiscard]] inline auto SanitizePathComponent(const std::string_view raw, const std::string_view fallback = "default")
        -> std::string {
    std::string out;
    out.reserve(raw.size());
    for (const char ch: raw) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
            ch == '|') {
            out.push_back('_');
        } else {
            out.push_back(ch);
        }
    }
    return out.empty() ? std::string{fallback} : out;
}

[[nodiscard]] inline auto Base64Encode(const std::span<const std::uint8_t> bytes) -> std::string {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string           out;
    out.reserve(((bytes.size() + 2u) / 3u) * 4u);
    std::size_t i = 0;
    while (i + 3u <= bytes.size()) {
        const std::uint32_t triple = (static_cast<std::uint32_t>(bytes[i]) << 16u) |
                                     (static_cast<std::uint32_t>(bytes[i + 1u]) << 8u) |
                                     static_cast<std::uint32_t>(bytes[i + 2u]);
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 6u) & 0x3Fu]);
        out.push_back(kAlphabet[triple & 0x3Fu]);
        i += 3u;
    }
    const std::size_t rem = bytes.size() - i;
    if (rem == 1u) {
        const std::uint32_t triple = static_cast<std::uint32_t>(bytes[i]) << 16u;
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2u) {
        const std::uint32_t triple =
                (static_cast<std::uint32_t>(bytes[i]) << 16u) | (static_cast<std::uint32_t>(bytes[i + 1u]) << 8u);
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 6u) & 0x3Fu]);
        out.push_back('=');
    }
    return out;
}

[[nodiscard]] inline auto Base64Decode(const std::string_view encoded) -> std::optional<std::vector<std::uint8_t>> {
    static constexpr auto kDecodeTable = [] {
        std::array<int, 256> table{};
        table.fill(-1);
        for (std::size_t i = 0; i < 26; ++i) {
            table[static_cast<std::size_t>('A') + i] = static_cast<int>(i);
            table[static_cast<std::size_t>('a') + i] = static_cast<int>(i) + 26;
        }
        for (std::size_t i = 0; i < 10; ++i) {
            table[static_cast<std::size_t>('0') + i] = static_cast<int>(i) + 52;
        }
        table[static_cast<std::size_t>('+')] = 62;
        table[static_cast<std::size_t>('/')] = 63;
        return table;
    }();

    if (encoded.empty()) {
        return std::vector<std::uint8_t>{};
    }
    if (encoded.size() % 4u != 0u) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> out;
    out.reserve(encoded.size() / 4u * 3u);
    for (std::size_t i = 0; i < encoded.size(); i += 4u) {
        const int a = kDecodeTable[static_cast<unsigned char>(encoded[i])];
        const int b = kDecodeTable[static_cast<unsigned char>(encoded[i + 1u])];
        const int c = encoded[i + 2u] == '=' ? -2 : kDecodeTable[static_cast<unsigned char>(encoded[i + 2u])];
        const int d = encoded[i + 3u] == '=' ? -2 : kDecodeTable[static_cast<unsigned char>(encoded[i + 3u])];
        if (a < 0 || b < 0 || c == -1 || d == -1 || (c == -2 && d != -2)) {
            return std::nullopt;
        }
        const std::uint32_t triple = (static_cast<std::uint32_t>(a) << 18u) | (static_cast<std::uint32_t>(b) << 12u) |
                                     (static_cast<std::uint32_t>(c > 0 ? c : 0) << 6u) |
                                     static_cast<std::uint32_t>(d > 0 ? d : 0);
        out.push_back(static_cast<std::uint8_t>((triple >> 16u) & 0xFFu));
        if (c != -2) {
            out.push_back(static_cast<std::uint8_t>((triple >> 8u) & 0xFFu));
        }
        if (d != -2) {
            out.push_back(static_cast<std::uint8_t>(triple & 0xFFu));
        }
    }
    return out;
}

} // namespace CloverNT::Utils
