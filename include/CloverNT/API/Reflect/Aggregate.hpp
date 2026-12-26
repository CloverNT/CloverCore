#pragma once

#include <CloverNT/API/Reflect/Attribute.hpp>
#include <CloverNT/API/Reflect/TypeId.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace CloverNT::Reflect {

template <class T>
struct Class {
    static constexpr bool isReflected = false;
};

template <class T>
struct Interface {
    static constexpr bool isReflected = false;
};

template <class T>
struct DisableAggregate : std::false_type {};

namespace Detail {

    template <class T>
    struct FakeAggregateHolder {
        T value;
    };

#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wundefined-internal"
    #pragma clang diagnostic ignored "-Wundefined-var-template"
#endif
    template <class T>
    extern const FakeAggregateHolder<T> kFakeAggregate;
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif

    template <class T, std::size_t>
    struct AnyField {
        template <class U>
            requires(!std::same_as<std::remove_cvref_t<U>, std::remove_cvref_t<T>> &&
                     !std::derived_from<std::remove_cvref_t<U>, std::remove_cvref_t<T>>)
        operator U() const noexcept;
    };

    struct AnyFieldUnconstrained {
        template <class U>
        operator U() const noexcept;
    };

    template <class T, std::size_t... Is>
    consteval bool CanAggregateInitN(std::index_sequence<Is...>) noexcept {
        if constexpr (sizeof...(Is) == 0) {
            return requires { T{}; };
        } else if constexpr (sizeof...(Is) == 1) {
            return requires { T{AnyField<T, 0>{}}; };
        } else {
            return requires { T{(static_cast<void>(Is), AnyFieldUnconstrained{})...}; };
        }
    }

    inline constexpr std::size_t kMaxAggregateFields = 64;

    template <class T, std::size_t N = kMaxAggregateFields>
    [[nodiscard]] consteval auto DetectAggregateArity() noexcept -> std::size_t {
        if constexpr (CanAggregateInitN<T>(std::make_index_sequence<N>{})) {
            return N;
        } else if constexpr (N == 0) {
            return 0;
        } else {
            return DetectAggregateArity<T, N - 1>();
        }
    }

#define CLOVER_REFLECT_TIE_CASE(N, ...)                                                                                \
    else if constexpr (Arity == (N)) {                                                                                 \
        auto& [__VA_ARGS__] = obj;                                                                                     \
        return std::tie(__VA_ARGS__);                                                                                  \
    }

#define CLOVER_F1 a0
#define CLOVER_F2 CLOVER_F1, a1
#define CLOVER_F3 CLOVER_F2, a2
#define CLOVER_F4 CLOVER_F3, a3
#define CLOVER_F5 CLOVER_F4, a4
#define CLOVER_F6 CLOVER_F5, a5
#define CLOVER_F7 CLOVER_F6, a6
#define CLOVER_F8 CLOVER_F7, a7
#define CLOVER_F9 CLOVER_F8, a8
#define CLOVER_F10 CLOVER_F9, a9
#define CLOVER_F11 CLOVER_F10, a10
#define CLOVER_F12 CLOVER_F11, a11
#define CLOVER_F13 CLOVER_F12, a12
#define CLOVER_F14 CLOVER_F13, a13
#define CLOVER_F15 CLOVER_F14, a14
#define CLOVER_F16 CLOVER_F15, a15
#define CLOVER_F17 CLOVER_F16, a16
#define CLOVER_F18 CLOVER_F17, a17
#define CLOVER_F19 CLOVER_F18, a18
#define CLOVER_F20 CLOVER_F19, a19
#define CLOVER_F21 CLOVER_F20, a20
#define CLOVER_F22 CLOVER_F21, a21
#define CLOVER_F23 CLOVER_F22, a22
#define CLOVER_F24 CLOVER_F23, a23
#define CLOVER_F25 CLOVER_F24, a24
#define CLOVER_F26 CLOVER_F25, a25
#define CLOVER_F27 CLOVER_F26, a26
#define CLOVER_F28 CLOVER_F27, a27
#define CLOVER_F29 CLOVER_F28, a28
#define CLOVER_F30 CLOVER_F29, a29
#define CLOVER_F31 CLOVER_F30, a30
#define CLOVER_F32 CLOVER_F31, a31
#define CLOVER_F33 CLOVER_F32, a32
#define CLOVER_F34 CLOVER_F33, a33
#define CLOVER_F35 CLOVER_F34, a34
#define CLOVER_F36 CLOVER_F35, a35
#define CLOVER_F37 CLOVER_F36, a36
#define CLOVER_F38 CLOVER_F37, a37
#define CLOVER_F39 CLOVER_F38, a38
#define CLOVER_F40 CLOVER_F39, a39
#define CLOVER_F41 CLOVER_F40, a40
#define CLOVER_F42 CLOVER_F41, a41
#define CLOVER_F43 CLOVER_F42, a42
#define CLOVER_F44 CLOVER_F43, a43
#define CLOVER_F45 CLOVER_F44, a44
#define CLOVER_F46 CLOVER_F45, a45
#define CLOVER_F47 CLOVER_F46, a46
#define CLOVER_F48 CLOVER_F47, a47
#define CLOVER_F49 CLOVER_F48, a48
#define CLOVER_F50 CLOVER_F49, a49
#define CLOVER_F51 CLOVER_F50, a50
#define CLOVER_F52 CLOVER_F51, a51
#define CLOVER_F53 CLOVER_F52, a52
#define CLOVER_F54 CLOVER_F53, a53
#define CLOVER_F55 CLOVER_F54, a54
#define CLOVER_F56 CLOVER_F55, a55
#define CLOVER_F57 CLOVER_F56, a56
#define CLOVER_F58 CLOVER_F57, a57
#define CLOVER_F59 CLOVER_F58, a58
#define CLOVER_F60 CLOVER_F59, a59
#define CLOVER_F61 CLOVER_F60, a60
#define CLOVER_F62 CLOVER_F61, a61
#define CLOVER_F63 CLOVER_F62, a62
#define CLOVER_F64 CLOVER_F63, a63

    template <class T, std::size_t Arity>
    constexpr auto TieAggregateImpl(T& obj) noexcept {
        if constexpr (Arity == 0) {
            return std::tuple{};
        }
        CLOVER_REFLECT_TIE_CASE(1, CLOVER_F1)
        CLOVER_REFLECT_TIE_CASE(2, CLOVER_F2)
        CLOVER_REFLECT_TIE_CASE(3, CLOVER_F3)
        CLOVER_REFLECT_TIE_CASE(4, CLOVER_F4)
        CLOVER_REFLECT_TIE_CASE(5, CLOVER_F5)
        CLOVER_REFLECT_TIE_CASE(6, CLOVER_F6)
        CLOVER_REFLECT_TIE_CASE(7, CLOVER_F7)
        CLOVER_REFLECT_TIE_CASE(8, CLOVER_F8)
        CLOVER_REFLECT_TIE_CASE(9, CLOVER_F9)
        CLOVER_REFLECT_TIE_CASE(10, CLOVER_F10)
        CLOVER_REFLECT_TIE_CASE(11, CLOVER_F11)
        CLOVER_REFLECT_TIE_CASE(12, CLOVER_F12)
        CLOVER_REFLECT_TIE_CASE(13, CLOVER_F13)
        CLOVER_REFLECT_TIE_CASE(14, CLOVER_F14)
        CLOVER_REFLECT_TIE_CASE(15, CLOVER_F15)
        CLOVER_REFLECT_TIE_CASE(16, CLOVER_F16)
        CLOVER_REFLECT_TIE_CASE(17, CLOVER_F17)
        CLOVER_REFLECT_TIE_CASE(18, CLOVER_F18)
        CLOVER_REFLECT_TIE_CASE(19, CLOVER_F19)
        CLOVER_REFLECT_TIE_CASE(20, CLOVER_F20)
        CLOVER_REFLECT_TIE_CASE(21, CLOVER_F21)
        CLOVER_REFLECT_TIE_CASE(22, CLOVER_F22)
        CLOVER_REFLECT_TIE_CASE(23, CLOVER_F23)
        CLOVER_REFLECT_TIE_CASE(24, CLOVER_F24)
        CLOVER_REFLECT_TIE_CASE(25, CLOVER_F25)
        CLOVER_REFLECT_TIE_CASE(26, CLOVER_F26)
        CLOVER_REFLECT_TIE_CASE(27, CLOVER_F27)
        CLOVER_REFLECT_TIE_CASE(28, CLOVER_F28)
        CLOVER_REFLECT_TIE_CASE(29, CLOVER_F29)
        CLOVER_REFLECT_TIE_CASE(30, CLOVER_F30)
        CLOVER_REFLECT_TIE_CASE(31, CLOVER_F31)
        CLOVER_REFLECT_TIE_CASE(32, CLOVER_F32)
        CLOVER_REFLECT_TIE_CASE(33, CLOVER_F33)
        CLOVER_REFLECT_TIE_CASE(34, CLOVER_F34)
        CLOVER_REFLECT_TIE_CASE(35, CLOVER_F35)
        CLOVER_REFLECT_TIE_CASE(36, CLOVER_F36)
        CLOVER_REFLECT_TIE_CASE(37, CLOVER_F37)
        CLOVER_REFLECT_TIE_CASE(38, CLOVER_F38)
        CLOVER_REFLECT_TIE_CASE(39, CLOVER_F39)
        CLOVER_REFLECT_TIE_CASE(40, CLOVER_F40)
        CLOVER_REFLECT_TIE_CASE(41, CLOVER_F41)
        CLOVER_REFLECT_TIE_CASE(42, CLOVER_F42)
        CLOVER_REFLECT_TIE_CASE(43, CLOVER_F43)
        CLOVER_REFLECT_TIE_CASE(44, CLOVER_F44)
        CLOVER_REFLECT_TIE_CASE(45, CLOVER_F45)
        CLOVER_REFLECT_TIE_CASE(46, CLOVER_F46)
        CLOVER_REFLECT_TIE_CASE(47, CLOVER_F47)
        CLOVER_REFLECT_TIE_CASE(48, CLOVER_F48)
        CLOVER_REFLECT_TIE_CASE(49, CLOVER_F49)
        CLOVER_REFLECT_TIE_CASE(50, CLOVER_F50)
        CLOVER_REFLECT_TIE_CASE(51, CLOVER_F51)
        CLOVER_REFLECT_TIE_CASE(52, CLOVER_F52)
        CLOVER_REFLECT_TIE_CASE(53, CLOVER_F53)
        CLOVER_REFLECT_TIE_CASE(54, CLOVER_F54)
        CLOVER_REFLECT_TIE_CASE(55, CLOVER_F55)
        CLOVER_REFLECT_TIE_CASE(56, CLOVER_F56)
        CLOVER_REFLECT_TIE_CASE(57, CLOVER_F57)
        CLOVER_REFLECT_TIE_CASE(58, CLOVER_F58)
        CLOVER_REFLECT_TIE_CASE(59, CLOVER_F59)
        CLOVER_REFLECT_TIE_CASE(60, CLOVER_F60)
        CLOVER_REFLECT_TIE_CASE(61, CLOVER_F61)
        CLOVER_REFLECT_TIE_CASE(62, CLOVER_F62)
        CLOVER_REFLECT_TIE_CASE(63, CLOVER_F63)
        CLOVER_REFLECT_TIE_CASE(64, CLOVER_F64)
        else {
            static_assert(Arity <= kMaxAggregateFields, "CloverNT::Reflect: aggregate exceeds 64 fields");
        }
    }

#undef CLOVER_F64
#undef CLOVER_F63
#undef CLOVER_F62
#undef CLOVER_F61
#undef CLOVER_F60
#undef CLOVER_F59
#undef CLOVER_F58
#undef CLOVER_F57
#undef CLOVER_F56
#undef CLOVER_F55
#undef CLOVER_F54
#undef CLOVER_F53
#undef CLOVER_F52
#undef CLOVER_F51
#undef CLOVER_F50
#undef CLOVER_F49
#undef CLOVER_F48
#undef CLOVER_F47
#undef CLOVER_F46
#undef CLOVER_F45
#undef CLOVER_F44
#undef CLOVER_F43
#undef CLOVER_F42
#undef CLOVER_F41
#undef CLOVER_F40
#undef CLOVER_F39
#undef CLOVER_F38
#undef CLOVER_F37
#undef CLOVER_F36
#undef CLOVER_F35
#undef CLOVER_F34
#undef CLOVER_F33
#undef CLOVER_F32
#undef CLOVER_F31
#undef CLOVER_F30
#undef CLOVER_F29
#undef CLOVER_F28
#undef CLOVER_F27
#undef CLOVER_F26
#undef CLOVER_F25
#undef CLOVER_F24
#undef CLOVER_F23
#undef CLOVER_F22
#undef CLOVER_F21
#undef CLOVER_F20
#undef CLOVER_F19
#undef CLOVER_F18
#undef CLOVER_F17
#undef CLOVER_F16
#undef CLOVER_F15
#undef CLOVER_F14
#undef CLOVER_F13
#undef CLOVER_F12
#undef CLOVER_F11
#undef CLOVER_F10
#undef CLOVER_F9
#undef CLOVER_F8
#undef CLOVER_F7
#undef CLOVER_F6
#undef CLOVER_F5
#undef CLOVER_F4
#undef CLOVER_F3
#undef CLOVER_F2
#undef CLOVER_F1
#undef CLOVER_REFLECT_TIE_CASE

    template <auto Ptr>
    [[nodiscard]] consteval auto ExtractSubobjectFieldName() noexcept -> std::string_view {
        std::string_view payload = ValuePayload<Ptr>();
        while (!payload.empty() && !IsIdentChar(payload.back())) {
            payload.remove_suffix(1);
        }
        std::size_t start = payload.size();
        while (start > 0 && IsIdentChar(payload[start - 1])) {
            --start;
        }
        return payload.substr(start);
    }

#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wundefined-var-template"
#endif

    template <class T, std::size_t Arity, std::size_t I>
    inline constexpr auto aggregateFieldNameStorage = [] {
        constexpr std::string_view text =
                ExtractSubobjectFieldName<&std::get<I>(TieAggregateImpl<const T, Arity>(kFakeAggregate<T>.value))>();
        static_assert(!text.empty(), "CloverNT::Reflect: failed to reflect aggregate field name");
        return FixedString<text.size()>::from(text);
    }();

#if defined(__clang__)
    #pragma clang diagnostic pop
#endif

    template <class T>
    struct IsStdContainerOrTuple : std::false_type {};

    template <class T, std::size_t N>
    struct IsStdContainerOrTuple<std::array<T, N>> : std::true_type {};

    template <class A, class B>
    struct IsStdContainerOrTuple<std::pair<A, B>> : std::true_type {};

    template <class... Ts>
    struct IsStdContainerOrTuple<std::tuple<Ts...>> : std::true_type {};

    template <class Tuple>
    [[nodiscard]] consteval auto TupleRenameOverride() noexcept -> std::string_view {
        return []<std::size_t... Is>(std::index_sequence<Is...>) {
            return PackRenameOverride<std::tuple_element_t<Is, Tuple>...>();
        }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
    }

    template <class Tuple>
    [[nodiscard]] consteval bool TupleHasTransient() noexcept {
        return []<std::size_t... Is>(std::index_sequence<Is...>) {
            return PackHasTransient<std::tuple_element_t<Is, Tuple>...>();
        }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
    }

    template <class Tuple>
    [[nodiscard]] consteval bool TupleHasReadonly() noexcept {
        return []<std::size_t... Is>(std::index_sequence<Is...>) {
            return PackHasReadonly<std::tuple_element_t<Is, Tuple>...>();
        }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
    }

    template <class Tuple>
    [[nodiscard]] consteval auto TupleDescription() noexcept -> std::string_view {
        return []<std::size_t... Is>(std::index_sequence<Is...>) {
            return PackDescription<std::tuple_element_t<Is, Tuple>...>();
        }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
    }

} // namespace Detail

template <class T>
concept ReflectedClassType = requires {
    requires !std::is_void_v<std::remove_cvref_t<T>>;
    requires Class<std::remove_cvref_t<T>>::isReflected || requires { Class<std::remove_cvref_t<T>>::members; };
};

template <class T>
concept ReflectedInterfaceType = requires {
    requires !std::is_void_v<std::remove_cvref_t<T>>;
    requires Interface<std::remove_cvref_t<T>>::isReflected || requires { Interface<std::remove_cvref_t<T>>::members; };
};

template <class T>
concept ReflectedAggregate =
        std::is_class_v<std::remove_cvref_t<T>> && std::is_aggregate_v<std::remove_cvref_t<T>> &&
        !std::is_polymorphic_v<std::remove_cvref_t<T>> && !ReflectedClassType<T> && !ReflectedInterfaceType<T> &&
        !DisableAggregate<std::remove_cvref_t<T>>::value &&
        !Detail::IsStdContainerOrTuple<std::remove_cvref_t<T>>::value && requires(std::remove_cvref_t<T>& v) {
            Detail::TieAggregateImpl<std::remove_cvref_t<T>, Detail::DetectAggregateArity<std::remove_cvref_t<T>>()>(v);
        };

template <ReflectedAggregate T>
inline constexpr std::size_t aggregateArity = Detail::DetectAggregateArity<std::remove_cvref_t<T>>();

template <ReflectedAggregate T>
[[nodiscard]] constexpr auto TieAggregate(T& obj) noexcept {
    return Detail::TieAggregateImpl<T, aggregateArity<T>>(obj);
}

template <ReflectedAggregate T, std::size_t I>
    requires(I < aggregateArity<T>)
using AggregateFieldType =
        std::remove_cvref_t<std::tuple_element_t<I, decltype(TieAggregate(std::declval<std::remove_cvref_t<T>&>()))>>;

template <ReflectedAggregate T, std::size_t I>
    requires(I < aggregateArity<T>)
inline constexpr std::string_view rawAggregateFieldName =
        Detail::aggregateFieldNameStorage<std::remove_cvref_t<T>, aggregateArity<T>, I>.view();

template <ReflectedAggregate T, std::size_t I>
    requires(I < aggregateArity<T>)
inline constexpr std::string_view aggregateFieldName = [] {
    using AttrTuple = std::remove_cvref_t<decltype(AggregateFieldAttributes<std::remove_cvref_t<T>, I>::attributes)>;
    constexpr std::string_view renamed = Detail::TupleRenameOverride<AttrTuple>();
    return !renamed.empty() ? renamed : rawAggregateFieldName<T, I>;
}();

template <ReflectedAggregate T, std::size_t I>
    requires(I < aggregateArity<T>)
inline constexpr bool isAggregateFieldTransient = Detail::TupleHasTransient<
        std::remove_cvref_t<decltype(AggregateFieldAttributes<std::remove_cvref_t<T>, I>::attributes)>>();

template <ReflectedAggregate T, std::size_t I>
    requires(I < aggregateArity<T>)
inline constexpr bool isAggregateFieldReadonly =
        Detail::TupleHasReadonly<
                std::remove_cvref_t<decltype(AggregateFieldAttributes<std::remove_cvref_t<T>, I>::attributes)>>() ||
        std::is_const_v<std::remove_reference_t<
                std::tuple_element_t<I, decltype(TieAggregate(std::declval<std::remove_cvref_t<T>&>()))>>>;

template <ReflectedAggregate T, std::size_t I>
    requires(I < aggregateArity<T>)
inline constexpr std::string_view aggregateFieldDescription = Detail::TupleDescription<
        std::remove_cvref_t<decltype(AggregateFieldAttributes<std::remove_cvref_t<T>, I>::attributes)>>();

template <ReflectedAggregate T>
inline constexpr auto aggregateFieldNames = []<std::size_t... Is>(std::index_sequence<Is...>) {
    return std::array<std::string_view, sizeof...(Is)>{aggregateFieldName<T, Is>...};
}(std::make_index_sequence<aggregateArity<T>>{});

template <ReflectedAggregate T, class Visitor>
constexpr void ForEachAggregateField(T&& obj, Visitor&& visitor) {
    auto refs = TieAggregate(obj);
    [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        (
                [&] {
                    if constexpr (!isAggregateFieldTransient<std::remove_cvref_t<T>, Is>) {
                        if constexpr (std::invocable<Visitor&,
                                                     std::string_view,
                                                     decltype(std::get<Is>(refs)),
                                                     std::integral_constant<std::size_t, Is>>) {
                            visitor(aggregateFieldName<std::remove_cvref_t<T>, Is>,
                                    std::get<Is>(refs),
                                    std::integral_constant<std::size_t, Is>{});
                        } else {
                            visitor(aggregateFieldName<std::remove_cvref_t<T>, Is>, std::get<Is>(refs));
                        }
                    }
                }(),
                ...);
    }(std::make_index_sequence<aggregateArity<std::remove_cvref_t<T>>>{});
}

} // namespace CloverNT::Reflect
