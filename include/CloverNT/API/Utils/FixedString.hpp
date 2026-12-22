#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace CloverNT::Utils {

template <std::size_t N>
struct FixedString {
    std::array<char, N + 1> mChars{};

    consteval FixedString() = default;

    // ReSharper disable once CppNonExplicitConvertingConstructor
    consteval FixedString(const char (&str)[N + 1]) noexcept {
        for (std::size_t i = 0; i < N; ++i) {
            mChars[i] = str[i];
        }
        mChars[N] = '\0';
    }

    [[nodiscard]] static consteval auto from(const std::string_view sv) noexcept -> FixedString {
        FixedString out{};
        for (std::size_t i = 0; i < N && i < sv.size(); ++i) {
            out.mChars[i] = sv[i];
        }
        out.mChars[N] = '\0';
        return out;
    }

    [[nodiscard]] constexpr auto view() const noexcept -> std::string_view {
        return {mChars.data(), N};
    }

    [[nodiscard]] constexpr auto c_str() const noexcept -> const char* {
        return mChars.data();
    }

    [[nodiscard]] constexpr auto size() const noexcept -> std::size_t {
        return N;
    }

    [[nodiscard]] constexpr bool empty() const noexcept {
        return N == 0;
    }

    // ReSharper disable once CppNonExplicitConversionOperator
    constexpr operator std::string_view() const noexcept {
        return view();
    }

    template <std::size_t M>
    [[nodiscard]] constexpr bool operator==(const FixedString<M>& other) const noexcept {
        return view() == other.view();
    }

    [[nodiscard]] constexpr bool operator==(const std::string_view other) const noexcept {
        return view() == other;
    }
};

template <std::size_t M>
FixedString(const char (&)[M]) -> FixedString<M - 1>;

[[nodiscard]] constexpr auto Fnv1a64(const std::string_view text) noexcept -> std::uint64_t {
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char ch: text) {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ull;
    }
    return hash == 0 ? 1ull : hash;
}

} // namespace CloverNT::Utils
