#pragma once

#include <CloverNT/API/Reflect/TypeId.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace CloverNT::Reflect {

template <class E>
struct EnumRange {
    static constexpr long long min = -128;
    static constexpr long long max = 256;
};

template <class E>
    requires std::is_enum_v<E>
struct EnumEntry {
    E                value{};
    std::string_view name;
};

template <class E>
struct EnumTraits {
    static constexpr bool hasCustomEntries = false;
};

namespace Detail {

    [[nodiscard]] consteval bool IsIdentStartChar(const char ch) noexcept {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || ch == '$';
    }

    [[nodiscard]] consteval bool IsEnumeratorRendering(std::string_view payload) noexcept {
        while (!payload.empty() && payload.front() == ' ') {
            payload.remove_prefix(1);
        }
        while (!payload.empty() && payload.back() == ' ') {
            payload.remove_suffix(1);
        }
        if (payload.empty()) {
            return false;
        }
        if (payload.front() == '(' && !payload.starts_with("(anonymous namespace)::")) {
            return false;
        }
        const std::size_t      lastScope = payload.rfind("::");
        const std::string_view leaf = lastScope != std::string_view::npos ? payload.substr(lastScope + 2) : payload;
        if (leaf.empty() || !IsIdentStartChar(leaf.front())) {
            return false;
        }
        for (const char ch: leaf) {
            if (!IsIdentChar(ch)) {
                return false;
            }
        }
        return true;
    }

    template <class E, long long I>
    [[nodiscard]] consteval bool IsValidEnumValue() noexcept {
        if constexpr (requires { ValuePayload<static_cast<E>(I)>(); }) {
            return IsEnumeratorRendering(ValuePayload<static_cast<E>(I)>());
        } else {
            return false;
        }
    }

    template <class E>
    [[nodiscard]] consteval auto ClampedEnumRange() noexcept -> std::pair<long long, long long> {
        using U      = std::underlying_type_t<E>;
        long long lo = EnumRange<E>::min;
        long long hi = EnumRange<E>::max;
        if constexpr (std::is_unsigned_v<U>) {
            if (lo < 0) {
                lo = 0;
            }
            if (const auto uMax = static_cast<unsigned long long>((std::numeric_limits<U>::max)());
                static_cast<unsigned long long>(hi) > uMax) {
                hi = static_cast<long long>(uMax);
            }
        } else {
            if (lo < static_cast<long long>((std::numeric_limits<U>::min)())) {
                lo = static_cast<long long>((std::numeric_limits<U>::min)());
            }
            if (hi > static_cast<long long>((std::numeric_limits<U>::max)())) {
                hi = static_cast<long long>((std::numeric_limits<U>::max)());
            }
        }
        if (hi < lo) {
            hi = lo;
        }
        return {lo, hi};
    }

    template <class E, long long I>
    inline constexpr auto enumValueNameStorage = [] {
        constexpr std::string_view text = ParseMemberValueName(ValuePayload<static_cast<E>(I)>());
        return FixedString<text.size()>::from(text);
    }();

    template <class E, long long I>
    [[nodiscard]] consteval auto EnumValueNameView() noexcept -> std::string_view {
        if constexpr (IsValidEnumValue<E, I>()) {
            return enumValueNameStorage<E, I>.view();
        } else {
            return {};
        }
    }

    template <class E>
    inline constexpr auto autoEnumEntriesStorage =
            []<std::size_t... Is>(std::index_sequence<Is...>) {
                constexpr auto                            range = ClampedEnumRange<E>();
                constexpr std::array<bool, sizeof...(Is)> valid{
                        IsValidEnumValue<E, range.first + static_cast<long long>(Is)>()...};
                constexpr std::array<std::string_view, sizeof...(Is)> names{
                        EnumValueNameView<E, range.first + static_cast<long long>(Is)>()...};
                constexpr std::size_t count = [&] {
                    std::size_t n = 0;
                    for (const bool v: valid) {
                        n += v ? 1u : 0u;
                    }
                    return n;
                }();
                std::array<EnumEntry<E>, count> entries{};
                std::size_t                     out = 0;
                for (std::size_t i = 0; i < sizeof...(Is); ++i) {
                    if (valid[i]) {
                        entries[out].value = static_cast<E>(range.first + static_cast<long long>(i));
                        entries[out].name  = names[i];
                        ++out;
                    }
                }
                return entries;
            }(std::make_index_sequence<static_cast<std::size_t>(ClampedEnumRange<E>().second -
                                                                ClampedEnumRange<E>().first + 1)>{});

    template <class E>
    [[nodiscard]] consteval auto SelectEnumEntries() noexcept {
        if constexpr (EnumTraits<E>::hasCustomEntries || requires { EnumTraits<E>::entries; }) {
            return EnumTraits<E>::entries;
        } else {
            return autoEnumEntriesStorage<E>;
        }
    }

    template <class E>
    inline constexpr auto enumEntriesStorage = SelectEnumEntries<std::remove_cvref_t<E>>();

    template <class E>
    inline constexpr auto enumDescriptorsStorage = [] {
        constexpr auto&                             src = enumEntriesStorage<E>;
        std::array<EnumEntryDescriptor, src.size()> out{};
        for (std::size_t i = 0; i < src.size(); ++i) {
            out[i] = EnumEntryDescriptor{
                    .name  = src[i].name,
                    .value = static_cast<std::int64_t>(static_cast<std::underlying_type_t<E>>(src[i].value)),
            };
        }
        return out;
    }();

} // namespace Detail

template <class E>
    requires std::is_enum_v<std::remove_cvref_t<E>>
inline constexpr auto& enumEntriesOf = Detail::enumEntriesStorage<std::remove_cvref_t<E>>;

template <class E>
    requires std::is_enum_v<std::remove_cvref_t<E>>
[[nodiscard]] constexpr auto EnumDescriptorsOf() noexcept -> std::span<const EnumEntryDescriptor> {
    return Detail::enumDescriptorsStorage<std::remove_cvref_t<E>>;
}

template <class E>
    requires std::is_enum_v<std::remove_cvref_t<E>>
[[nodiscard]] constexpr auto EnumNameOf(const E value) noexcept -> std::optional<std::string_view> {
    for (const auto& entry: enumEntriesOf<std::remove_cvref_t<E>>) {
        if (entry.value == value) {
            return entry.name;
        }
    }
    return std::nullopt;
}

template <class E>
    requires std::is_enum_v<std::remove_cvref_t<E>>
[[nodiscard]] constexpr auto EnumFromName(const std::string_view name) noexcept
        -> std::optional<std::remove_cvref_t<E>> {
    for (const auto& entry: enumEntriesOf<std::remove_cvref_t<E>>) {
        if (entry.name == name) {
            return entry.value;
        }
    }
    return std::nullopt;
}

template <class E>
    requires std::is_enum_v<std::remove_cvref_t<E>>
[[nodiscard]] constexpr bool IsKnownEnumValue(const E value) noexcept {
    if constexpr (enumEntriesOf<std::remove_cvref_t<E>>.empty()) {
        return true;
    } else {
        return EnumNameOf(value).has_value();
    }
}

} // namespace CloverNT::Reflect
