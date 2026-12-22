#pragma once

#include <CloverNT/API/Reflect/TypeId.hpp>

#include <concepts>
#include <cstddef>
#include <string_view>
#include <tuple>
#include <type_traits>

namespace CloverNT::Reflect {

struct ReadonlyTag {};
inline constexpr ReadonlyTag readonly{};

namespace Attr {

    struct TransientTag {};

    template <FixedString Name>
    struct Rename {
        static constexpr std::string_view name = Name.view();
    };

    template <FixedString Text>
    struct Description {
        static constexpr std::string_view text = Text.view();
    };

    inline constexpr TransientTag transient{};

    template <FixedString Name>
    inline constexpr Rename<Name> rename{};

    template <FixedString Text>
    inline constexpr Description<Text> doc{};

} // namespace Attr

namespace Detail {

    template <class A>
    struct IsRenameAttr : std::false_type {};

    template <FixedString Name>
    struct IsRenameAttr<Attr::Rename<Name>> : std::true_type {};

    template <class A>
    struct IsDescriptionAttr : std::false_type {};

    template <FixedString Text>
    struct IsDescriptionAttr<Attr::Description<Text>> : std::true_type {};

    template <class... Attrs>
    [[nodiscard]] consteval bool PackHasReadonly() noexcept {
        return (std::same_as<std::remove_cvref_t<Attrs>, ReadonlyTag> || ...);
    }

    template <class... Attrs>
    [[nodiscard]] consteval bool PackHasTransient() noexcept {
        return (std::same_as<std::remove_cvref_t<Attrs>, Attr::TransientTag> || ...);
    }

    template <class... Attrs>
    [[nodiscard]] consteval auto PackRenameOverride() noexcept -> std::string_view {
        std::string_view result{};
        (
                [&]<class A>() {
                    using Clean = std::remove_cvref_t<A>;
                    if constexpr (IsRenameAttr<Clean>::value) {
                        result = Clean::name;
                    }
                }.template operator()<Attrs>(),
                ...);
        return result;
    }

    template <class... Attrs>
    [[nodiscard]] consteval auto PackDescription() noexcept -> std::string_view {
        std::string_view result{};
        (
                [&]<class A>() {
                    using Clean = std::remove_cvref_t<A>;
                    if constexpr (IsDescriptionAttr<Clean>::value) {
                        result = Clean::text;
                    }
                }.template operator()<Attrs>(),
                ...);
        return result;
    }

} // namespace Detail

// Optional specialization hook for attaching compile-time attributes to aggregate fields by index:
// template <> struct CloverNT::Reflect::AggregateFieldAttributes<MyStruct, 0> {
//     static constexpr auto attributes = std::tuple{Reflect::Attr::rename<"_id">};
// };
template <class T, std::size_t Index>
struct AggregateFieldAttributes {
    static constexpr std::tuple<> attributes{};
};

} // namespace CloverNT::Reflect
