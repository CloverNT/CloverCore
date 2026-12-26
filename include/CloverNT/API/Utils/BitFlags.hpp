#pragma once

#include <type_traits>

namespace CloverNT::Utils {

template <class E>
    requires std::is_enum_v<E>
class BitFlags final {
public:
    using Underlying = std::underlying_type_t<E>;

    constexpr BitFlags() noexcept = default;
    // ReSharper disable once CppNonExplicitConvertingConstructor
    constexpr BitFlags(const E flag) noexcept : mBits(static_cast<Underlying>(flag)) {}
    explicit constexpr BitFlags(const Underlying raw) noexcept : mBits(raw) {}

    [[nodiscard]] constexpr auto raw() const noexcept -> Underlying {
        return mBits;
    }

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return mBits != 0;
    }

    [[nodiscard]] constexpr bool has(const E flag) const noexcept {
        const auto mask = static_cast<Underlying>(flag);
        return (mBits & mask) == mask;
    }

    [[nodiscard]] constexpr bool hasAny(const BitFlags other) const noexcept {
        return (mBits & other.mBits) != 0;
    }

    constexpr auto operator|=(const BitFlags other) noexcept -> BitFlags& {
        mBits |= other.mBits;
        return *this;
    }

    constexpr auto operator&=(const BitFlags other) noexcept -> BitFlags& {
        mBits &= other.mBits;
        return *this;
    }

    [[nodiscard]] friend constexpr auto operator|(BitFlags lhs, const BitFlags rhs) noexcept -> BitFlags {
        lhs |= rhs;
        return lhs;
    }

    [[nodiscard]] friend constexpr auto operator&(BitFlags lhs, const BitFlags rhs) noexcept -> BitFlags {
        lhs &= rhs;
        return lhs;
    }

    [[nodiscard]] constexpr bool operator==(const BitFlags&) const noexcept = default;

private:
    Underlying mBits{};
};

template <class E>
struct EnableBitFlags : std::false_type {};

template <class E>
inline constexpr bool EnableBitFlagsV = std::is_enum_v<E> && EnableBitFlags<E>::value;

template <class E>
    requires EnableBitFlagsV<E>
[[nodiscard]] constexpr auto operator|(const E lhs, const E rhs) noexcept -> E {
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(lhs) | static_cast<U>(rhs));
}

template <class E>
    requires EnableBitFlagsV<E>
[[nodiscard]] constexpr auto operator&(const E lhs, const E rhs) noexcept -> E {
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(lhs) & static_cast<U>(rhs));
}

template <class E>
    requires EnableBitFlagsV<E>
[[nodiscard]] constexpr auto operator^(const E lhs, const E rhs) noexcept -> E {
    using U = std::underlying_type_t<E>;
    return static_cast<E>(static_cast<U>(lhs) ^ static_cast<U>(rhs));
}

template <class E>
    requires EnableBitFlagsV<E>
[[nodiscard]] constexpr auto operator~(const E value) noexcept -> E {
    using U = std::underlying_type_t<E>;
    return static_cast<E>(~static_cast<U>(value));
}

template <class E>
    requires EnableBitFlagsV<E>
constexpr auto operator|=(E& lhs, const E rhs) noexcept -> E& {
    lhs = lhs | rhs;
    return lhs;
}

template <class E>
    requires EnableBitFlagsV<E>
constexpr auto operator&=(E& lhs, const E rhs) noexcept -> E& {
    lhs = lhs & rhs;
    return lhs;
}

template <class E>
    requires EnableBitFlagsV<E>
constexpr auto operator^=(E& lhs, const E rhs) noexcept -> E& {
    lhs = lhs ^ rhs;
    return lhs;
}

template <class E>
    requires EnableBitFlagsV<E>
[[nodiscard]] constexpr bool HasFlag(const E value, const E flag) noexcept {
    using U         = std::underlying_type_t<E>;
    const auto mask = static_cast<U>(flag);
    return (static_cast<U>(value) & mask) == mask;
}

} // namespace CloverNT::Utils
