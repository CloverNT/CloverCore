#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/Reflect/Reflect.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/AlkaBindings.hpp>

#include <Alka/Ts/Generator.hpp>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <format>
#include <fstream>
#include <ios>
#include <limits>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <unordered_set>
#include <utility>
#include <variant>

template <>
struct Alka::TsTypeName<CloverNT::Reflect::ByteBuffer> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return Detail::tsBytesName(reg);
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Reflect::ByteView> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return Detail::tsBytesName(reg);
    }
};

template <CloverNT::Reflect::TypedScalarElement U>
struct Alka::TsTypeName<CloverNT::Reflect::TypedBuffer<U>> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = std::string(CloverNT::Reflect::TypedBuffer<U>::kTsTypeName)};
    }
};

template <CloverNT::Reflect::TypedScalarElement U>
struct Alka::TsTypeName<CloverNT::Reflect::TypedView<U>> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = std::string(CloverNT::Reflect::TypedView<U>::kTsTypeName)};
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Reflect::BridgeValue> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "unknown"};
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Reflect::ObjectRef> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "Record<string, unknown>"};
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Reflect::BridgeCallable> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "(...args: unknown[]) => unknown"};
    }
};

template <class R, class... Args>
struct Alka::TsTypeName<CloverNT::Reflect::Callable<R(Args...)>> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return Detail::tsCallableName<R, Args...>(reg);
    }
};

template <class T>
struct Alka::TsTypeName<CloverNT::Reflect::Async<T>> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return {.mText = "Promise<" + Detail::tsNameOf<T>(reg).mText + ">"};
    }
};

template <class T>
struct Alka::TsTypeName<CloverNT::Reflect::Borrowed<T>> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return Detail::tsNameOf<std::remove_const_t<T>>(reg);
    }
};

template <class I>
struct Alka::TsTypeName<CloverNT::Reflect::Proxy<I>> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return Detail::tsNameOf<I>(reg);
    }
};

template <class T>
    requires CloverNT::Reflect::ReflectedClassType<T> && (!Alka::BoundClass<T>) && (!Alka::BoundRecord<T>)
struct Alka::TsTypeName<T> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return {.mText = reg.refer(typeid(T), CloverNT::Reflect::Detail::reflectedClassName<T>())};
    }
};

template <class T>
    requires((CloverNT::Reflect::ReflectedAggregate<T> || CloverNT::Reflect::ReflectedInterfaceType<T>) &&
             !Alka::BoundClass<T> && !Alka::BoundRecord<T> && !std::same_as<T, std::monostate>)
struct Alka::TsTypeName<T> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return {.mText = reg.refer(typeid(T), CloverNT::Reflect::shortTypeNameOf<T>.view())};
    }
};

namespace {

using BuiltinTopics = CloverNT::Event::Events::All;

template <Alka::BoundModule Mod>
[[nodiscard]] auto unwrapAmbientModule(const std::string& dts) -> std::string {
    const std::string header = std::format("declare module \"{}\" {{", Alka::modulePathOf<Mod>());
    const auto        open   = dts.find(header);
    if (open == std::string::npos) {
        return dts;
    }
    const auto braceOpen  = open + header.size() - 1;
    const auto braceClose = dts.rfind('}');
    if (braceClose == std::string::npos || braceClose <= braceOpen) {
        return dts;
    }

    std::string_view body{dts.data() + braceOpen + 1, braceClose - braceOpen - 1};
    if (!body.empty() && body.front() == '\n') {
        body.remove_prefix(1);
    }

    std::size_t minIndent = (std::numeric_limits<std::size_t>::max)();
    for (std::size_t pos = 0; pos < body.size();) {
        const auto       nl   = body.find('\n', pos);
        std::string_view line = body.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        std::size_t      lead = 0;
        while (lead < line.size() && line[lead] == ' ') {
            ++lead;
        }
        if (lead < line.size() && line[lead] != '\r') {
            minIndent = (std::min) (minIndent, lead);
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    if (minIndent == (std::numeric_limits<std::size_t>::max)()) {
        minIndent = 0;
    }

    std::string out = dts.substr(0, open);
    for (std::size_t pos = 0; pos < body.size();) {
        const auto       nl    = body.find('\n', pos);
        std::string_view line  = body.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        const auto       strip = (std::min) (minIndent, line.find_first_not_of(' '));
        out.append(strip == std::string_view::npos ? std::string_view{} : line.substr(strip));
        out += '\n';
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return out;
}

template <Alka::BoundModule Mod>
void collectBoundModuleSymbols(Alka::TsNameRegistry& reg) {
    const std::string path{Alka::modulePathOf<Mod>()};
    Alka::forEachMember<Mod>([&]<typename T0>(const T0&) {
        using Desc = std::remove_cvref_t<T0>;
        if constexpr (Desc::kind == Alka::MemberKind::ClassRef) {
            using T = Desc::Type;
            reg.add(typeid(T), path, std::string(Alka::boundNameOf<T>()));
        } else if constexpr (Desc::kind == Alka::MemberKind::EnumType || Desc::kind == Alka::MemberKind::ErrorType) {
            reg.add(typeid(typename Desc::Type), path, std::string(Desc::name));
        } else if constexpr (Desc::kind == Alka::MemberKind::Submodule) {
            collectBoundModuleSymbols<typename Desc::Module>(reg);
        }
    });
}

template <class T>
consteval bool isMutableBuiltinPayload() {
    using Clean = std::remove_cvref_t<T>;
    return []<std::size_t... Is>(std::index_sequence<Is...>) {
        return ((std::same_as<std::remove_cvref_t<typename std::tuple_element_t<Is, BuiltinTopics>::Payload>, Clean> &&
                 std::tuple_element_t<Is, BuiltinTopics>::isMutable) ||
                ... || false);
    }(std::make_index_sequence<std::tuple_size_v<BuiltinTopics>>{});
}

template <class T>
[[nodiscard]] auto renderTsType(const Alka::TsNameRegistry& reg) -> std::string {
    const Alka::TsType t = Alka::Detail::tsNameOf<std::remove_cvref_t<T>>(reg);
    return t.mOptionalLike ? t.mText + " | undefined" : t.mText;
}

template <class T>
struct IsTuplePayload : std::false_type {};

template <class... Ts>
struct IsTuplePayload<std::tuple<Ts...>> : std::true_type {};

template <class T>
struct IsVariantType : std::false_type {};

template <class... Ts>
struct IsVariantType<std::variant<Ts...>> : std::true_type {};

template <class T>
struct CallableDependencies {
    static constexpr bool isCallable = false;
};

template <class R, class... Args>
struct CallableDependencies<CloverNT::Reflect::Callable<R(Args...)>> {
    static constexpr bool isCallable = true;
    using Return                     = R;
    using ArgsTuple                  = std::tuple<Args...>;
};

template <class R, class... Args>
struct CallableDependencies<std::function<R(Args...)>> {
    static constexpr bool isCallable = true;
    using Return                     = R;
    using ArgsTuple                  = std::tuple<Args...>;
};

template <class R, class... Args>
struct CallableDependencies<Alka::Function<R(Args...)>> {
    static constexpr bool isCallable = true;
    using Return                     = R;
    using ArgsTuple                  = std::tuple<Args...>;
};

template <class T>
void ensureReflectedTypesEmitted(Alka::TsNameRegistry&                reg,
                                 std::unordered_set<std::type_index>& emitted,
                                 std::string&                         extraDecls);

template <class ArgsTuple>
void ensureTupleTypesEmitted(Alka::TsNameRegistry&                reg,
                             std::unordered_set<std::type_index>& emitted,
                             std::string&                         extraDecls) {
    [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        (ensureReflectedTypesEmitted<std::tuple_element_t<Is, ArgsTuple>>(reg, emitted, extraDecls), ...);
    }(std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{});
}

template <class ArgsTuple>
[[nodiscard]] auto formatReflectedParamList(const Alka::TsNameRegistry& reg) -> std::string {
    constexpr std::size_t kArity = std::tuple_size_v<ArgsTuple>;
    constexpr std::size_t kMinArity =
            CloverNT::Reflect::Detail::countMinArgs<ArgsTuple>(std::make_index_sequence<kArity>{});
    const Alka::TsNameRegistry::FlipScope flip(reg);

    std::string out = "(";
    [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        (
                [&] {
                    if constexpr (Is > 0) {
                        out += ", ";
                    }
                    using ParamT            = std::remove_cvref_t<std::tuple_element_t<Is, ArgsTuple>>;
                    const Alka::TsType t    = Alka::Detail::tsNameOf<ParamT>(reg);
                    constexpr bool     kOpt = Is >= kMinArity;
                    out += std::format("arg{}{}: {}", Is, kOpt ? "?" : "", t.mText);
                    if (!kOpt && t.mOptionalLike) {
                        out += " | undefined";
                    }
                }(),
                ...);
    }(std::make_index_sequence<kArity>{});
    out += ")";
    return out;
}

template <class T>
void ensureReflectedTypesEmitted(Alka::TsNameRegistry&                reg,
                                 std::unordered_set<std::type_index>& emitted,
                                 std::string&                         extraDecls) {
    using Clean = std::remove_cvref_t<T>;
    if constexpr (std::is_void_v<Clean> || std::is_arithmetic_v<Clean> || std::same_as<Clean, std::nullptr_t> ||
                  std::same_as<Clean, std::monostate> || std::convertible_to<Clean, std::string_view> ||
                  std::same_as<Clean, CloverNT::Reflect::ByteBuffer> ||
                  std::same_as<Clean, CloverNT::Reflect::ByteView> ||
                  std::same_as<Clean, CloverNT::Reflect::BridgeValue> ||
                  std::same_as<Clean, CloverNT::Reflect::ObjectRef> ||
                  std::same_as<Clean, CloverNT::Reflect::BridgeCallable>) {
        return;
    } else if constexpr (CallableDependencies<Clean>::isCallable) {
        ensureReflectedTypesEmitted<typename CallableDependencies<Clean>::Return>(reg, emitted, extraDecls);
        ensureTupleTypesEmitted<typename CallableDependencies<Clean>::ArgsTuple>(reg, emitted, extraDecls);
    } else if constexpr (CloverNT::Reflect::Detail::IsAsync<Clean>::value) {
        ensureReflectedTypesEmitted<typename CloverNT::Reflect::Detail::IsAsync<Clean>::ValueType>(
                reg, emitted, extraDecls);
    } else if constexpr (CloverNT::Reflect::Detail::IsExpected<Clean>::value) {
        ensureReflectedTypesEmitted<typename CloverNT::Reflect::Detail::IsExpected<Clean>::ValueType>(
                reg, emitted, extraDecls);
    } else if constexpr (CloverNT::Reflect::Detail::IsOptional<Clean>::value) {
        ensureReflectedTypesEmitted<typename Clean::value_type>(reg, emitted, extraDecls);
    } else if constexpr (requires { typename Clean::element_type; } && !std::ranges::input_range<Clean>) {
        ensureReflectedTypesEmitted<typename Clean::element_type>(reg, emitted, extraDecls);
    } else if constexpr (std::is_pointer_v<Clean>) {
        ensureReflectedTypesEmitted<std::remove_pointer_t<Clean>>(reg, emitted, extraDecls);
    } else if constexpr (requires { typename CloverNT::Reflect::Proxy<Clean>; } && false) {
    } else if constexpr (
            requires(const Clean& p) { p.object(); } && requires { ensureReflectedTypesEmitted<Clean>; } &&
            !Alka::BoundClass<Clean> && !Alka::BoundRecord<Clean> && !CloverNT::Reflect::ReflectedClassType<Clean> &&
            !CloverNT::Reflect::ReflectedAggregate<Clean> && !CloverNT::Reflect::ReflectedInterfaceType<Clean>) {
        [&]<class Inner>(const CloverNT::Reflect::Proxy<Inner>*) {
            ensureReflectedTypesEmitted<Inner>(reg, emitted, extraDecls);
        }(static_cast<const Clean*>(nullptr));
    } else if constexpr (requires(const Clean& b) { b.get(); } && !Alka::BoundClass<Clean> &&
                         !Alka::BoundRecord<Clean> && !CloverNT::Reflect::ReflectedClassType<Clean> &&
                         !CloverNT::Reflect::ReflectedAggregate<Clean> &&
                         !CloverNT::Reflect::ReflectedInterfaceType<Clean> && !std::ranges::input_range<Clean>) {
        if constexpr (requires {
                          []<class U>(const CloverNT::Reflect::Borrowed<U>*) {}(static_cast<const Clean*>(nullptr));
                      }) {
            [&]<class U>(const CloverNT::Reflect::Borrowed<U>*) {
                ensureReflectedTypesEmitted<std::remove_const_t<U>>(reg, emitted, extraDecls);
            }(static_cast<const Clean*>(nullptr));
        }
    } else if constexpr (IsVariantType<Clean>::value) {
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (ensureReflectedTypesEmitted<std::variant_alternative_t<Is, Clean>>(reg, emitted, extraDecls), ...);
        }(std::make_index_sequence<std::variant_size_v<Clean>>{});
    } else if constexpr (std::ranges::input_range<Clean> && !Alka::BoundClass<Clean> && !Alka::BoundRecord<Clean>) {
        if constexpr (requires {
                          typename Clean::key_type;
                          typename Clean::mapped_type;
                      }) {
            ensureReflectedTypesEmitted<typename Clean::key_type>(reg, emitted, extraDecls);
            ensureReflectedTypesEmitted<typename Clean::mapped_type>(reg, emitted, extraDecls);
        } else {
            ensureReflectedTypesEmitted<std::ranges::range_value_t<Clean>>(reg, emitted, extraDecls);
        }
    } else if constexpr (requires { typename std::tuple_size<Clean>::type; } && !Alka::BoundClass<Clean> &&
                         !Alka::BoundRecord<Clean>) {
        ensureTupleTypesEmitted<Clean>(reg, emitted, extraDecls);
    } else if constexpr (Alka::Enum<Clean>) {
        if (reg.find(typeid(Clean)) != nullptr || !emitted.insert(std::type_index(typeid(Clean))).second) {
            return;
        }
        const std::string shortName{CloverNT::Reflect::shortTypeNameOf<Clean>.view()};
        reg.add(typeid(Clean), reg.mCurrentModule, shortName);
        std::string decl = std::format("export enum {} {{\n", shortName);
        for (const auto& entry: Alka::enumEntriesOf<Clean>) {
            const auto raw = static_cast<long long>(static_cast<std::underlying_type_t<Clean>>(entry.mValue));
            decl += std::format("    {} = {},\n", entry.mName, raw);
        }
        decl += "}\n";
        extraDecls += decl;
    } else if constexpr (CloverNT::Reflect::ReflectedAggregate<Clean>) {
        if (reg.find(typeid(Clean)) != nullptr || !emitted.insert(std::type_index(typeid(Clean))).second) {
            return;
        }
        const std::string shortName{CloverNT::Reflect::shortTypeNameOf<Clean>.view()};
        reg.add(typeid(Clean), reg.mCurrentModule, shortName);

        using TieTuple = decltype(CloverNT::Reflect::tieAggregate(std::declval<Clean&>()));
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (ensureReflectedTypesEmitted<std::remove_cvref_t<std::tuple_element_t<Is, TieTuple>>>(
                     reg, emitted, extraDecls),
             ...);
        }(std::make_index_sequence<CloverNT::Reflect::aggregateArity<Clean>>{});

        constexpr bool    kMutable = isMutableBuiltinPayload<Clean>();
        const std::string prefix   = kMutable ? "    " : "    readonly ";
        std::string       decl     = std::format("export interface {} {{\n", shortName);
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        using FieldT                  = std::remove_cvref_t<std::tuple_element_t<Is, TieTuple>>;
                        constexpr auto kFieldName = CloverNT::Reflect::aggregateFieldName<Clean, Is>;
                        const Alka::TsType t          = Alka::Detail::tsNameOf<FieldT>(reg);
                        decl += std::format("{}{}{}: {};\n", prefix, kFieldName, t.mOptionalLike ? "?" : "", t.mText);
                    }(),
                    ...);
        }(std::make_index_sequence<CloverNT::Reflect::aggregateArity<Clean>>{});
        decl += "}\n";
        extraDecls += decl;
    } else if constexpr (CloverNT::Reflect::ReflectedClassType<Clean>) {
        if (reg.find(typeid(Clean)) != nullptr || !emitted.insert(std::type_index(typeid(Clean))).second) {
            return;
        }
        const std::string className{CloverNT::Reflect::Detail::reflectedClassName<Clean>()};
        reg.add(typeid(Clean), reg.mCurrentModule, className);

        using Base = CloverNT::Reflect::Detail::BaseClassOf<Clean>::Type;
        if constexpr (!std::is_void_v<Base>) {
            ensureReflectedTypesEmitted<Base>(reg, emitted, extraDecls);
        }

        if constexpr (requires { CloverNT::Reflect::Class<Clean>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0&) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Ctor) {
                                        ensureTupleTypesEmitted<typename D::ArgsTuple>(reg, emitted, extraDecls);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Field) {
                                        using Traits = CloverNT::Reflect::FieldPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        ensureReflectedTypesEmitted<typename Traits::FieldType>(
                                                reg, emitted, extraDecls);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Accessor) {
                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                std::remove_cvref_t<decltype(D::getter)>>;
                                        using ValT = CloverNT::Reflect::Detail::IsExpected<
                                                typename Traits::ReturnType>::ValueType;
                                        ensureReflectedTypesEmitted<ValT>(reg, emitted, extraDecls);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Method) {
                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        using RetT = CloverNT::Reflect::Detail::IsExpected<
                                                typename Traits::ReturnType>::ValueType;
                                        ensureReflectedTypesEmitted<RetT>(reg, emitted, extraDecls);
                                        ensureTupleTypesEmitted<typename Traits::ArgsTuple>(reg, emitted, extraDecls);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Overload) {
                                        [&]<CloverNT::Reflect::FixedString Name, auto... Ptrs>(
                                                const CloverNT::Reflect::OverloadDesc<Name, Ptrs...>&) {
                                            (
                                                    [&] {
                                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                                std::remove_cvref_t<decltype(Ptrs)>>;
                                                        using RetT = CloverNT::Reflect::Detail::IsExpected<
                                                                typename Traits::ReturnType>::ValueType;
                                                        ensureReflectedTypesEmitted<RetT>(reg, emitted, extraDecls);
                                                        ensureTupleTypesEmitted<typename Traits::ArgsTuple>(
                                                                reg, emitted, extraDecls);
                                                    }(),
                                                    ...);
                                        }(D{});
                                    }
                                }(descs),
                                ...);
                    },
                    CloverNT::Reflect::Class<Clean>::members);
        }

        std::string header = std::format("export class {}", className);
        if constexpr (!std::is_void_v<Base>) {
            header += " extends " + renderTsType<Base>(reg);
        }
        header += " {\n";
        std::string decl = std::move(header);

        if constexpr (requires { CloverNT::Reflect::Class<Clean>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0&) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Ctor) {
                                        decl += std::format("    constructor{};\n",
                                                            formatReflectedParamList<typename D::ArgsTuple>(reg));
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Field) {
                                        using Traits = CloverNT::Reflect::FieldPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        using ValT           = std::remove_cvref_t<typename Traits::FieldType>;
                                        const Alka::TsType t = Alka::Detail::tsNameOf<ValT>(reg);
                                        decl += std::format("    {}{}{}: {};\n",
                                                            D::isReadonly ? "readonly " : "",
                                                            D::name,
                                                            t.mOptionalLike ? "?" : "",
                                                            t.mText);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Accessor) {
                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                std::remove_cvref_t<decltype(D::getter)>>;
                                        using ValT = std::remove_cvref_t<typename CloverNT::Reflect::Detail::IsExpected<
                                                typename Traits::ReturnType>::ValueType>;
                                        const Alka::TsType t = Alka::Detail::tsNameOf<ValT>(reg);
                                        decl += std::format("    {}{}{}: {};\n",
                                                            D::isReadonly ? "readonly " : "",
                                                            D::name,
                                                            t.mOptionalLike ? "?" : "",
                                                            t.mText);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Method) {
                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        using RetT = std::remove_cvref_t<typename CloverNT::Reflect::Detail::IsExpected<
                                                typename Traits::ReturnType>::ValueType>;
                                        decl += std::format("    {}{}: {};\n",
                                                            D::name,
                                                            formatReflectedParamList<typename Traits::ArgsTuple>(reg),
                                                            renderTsType<RetT>(reg));
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Overload) {
                                        [&]<CloverNT::Reflect::FixedString Name, auto... Ptrs>(
                                                const CloverNT::Reflect::OverloadDesc<Name, Ptrs...>&) {
                                            (
                                                    [&] {
                                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                                std::remove_cvref_t<decltype(Ptrs)>>;
                                                        using RetT = std::remove_cvref_t<
                                                                typename CloverNT::Reflect::Detail::IsExpected<
                                                                        typename Traits::ReturnType>::ValueType>;
                                                        decl += std::format(
                                                                "    {}{}: {};\n",
                                                                D::name,
                                                                formatReflectedParamList<typename Traits::ArgsTuple>(
                                                                        reg),
                                                                renderTsType<RetT>(reg));
                                                    }(),
                                                    ...);
                                        }(D{});
                                    }
                                }(descs),
                                ...);
                    },
                    CloverNT::Reflect::Class<Clean>::members);
        }
        decl += "}\n";
        extraDecls += decl;
    } else if constexpr (CloverNT::Reflect::ReflectedInterfaceType<Clean>) {
        if (reg.find(typeid(Clean)) != nullptr || !emitted.insert(std::type_index(typeid(Clean))).second) {
            return;
        }
        const std::string ifaceName{CloverNT::Reflect::shortTypeNameOf<Clean>.view()};
        reg.add(typeid(Clean), reg.mCurrentModule, ifaceName);

        if constexpr (requires { CloverNT::Reflect::Interface<Clean>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0&) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Field) {
                                        using Traits = CloverNT::Reflect::FieldPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        ensureReflectedTypesEmitted<typename Traits::FieldType>(
                                                reg, emitted, extraDecls);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Method) {
                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        ensureReflectedTypesEmitted<typename Traits::ReturnType>(
                                                reg, emitted, extraDecls);
                                        ensureTupleTypesEmitted<typename Traits::ArgsTuple>(reg, emitted, extraDecls);
                                    }
                                }(descs),
                                ...);
                    },
                    CloverNT::Reflect::Interface<Clean>::members);
        }

        std::string decl = std::format("export interface {} {{\n", ifaceName);
        if constexpr (requires { CloverNT::Reflect::Interface<Clean>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0&) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Field) {
                                        using Traits = CloverNT::Reflect::FieldPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        using ValT           = std::remove_cvref_t<typename Traits::FieldType>;
                                        const Alka::TsType t = Alka::Detail::tsNameOf<ValT>(reg);
                                        decl += std::format("    {}{}{}: {};\n",
                                                            D::isReadonly ? "readonly " : "",
                                                            D::name,
                                                            t.mOptionalLike ? "?" : "",
                                                            t.mText);
                                    } else if constexpr (D::kind == CloverNT::Reflect::MemberDescKind::Method) {
                                        using Traits = CloverNT::Reflect::MemberFunctionPointerTraits<
                                                std::remove_cvref_t<decltype(D::pointer)>>;
                                        decl += std::format("    {}{}: {};\n",
                                                            D::name,
                                                            formatReflectedParamList<typename Traits::ArgsTuple>(reg),
                                                            renderTsType<typename Traits::ReturnType>(reg));
                                    }
                                }(descs),
                                ...);
                    },
                    CloverNT::Reflect::Interface<Clean>::members);
        }
        decl += "}\n";
        extraDecls += decl;
    }
}

template <class Topic>
[[nodiscard]] auto topicPayloadParamName() -> std::string {
    if constexpr (requires {
                      { Topic::paramName } -> std::convertible_to<std::string_view>;
                  }) {
        return std::string(Topic::paramName);
    } else {
        using Payload              = Topic::Payload;
        constexpr auto kShort      = CloverNT::Reflect::shortTypeNameOf<Payload>.view();
        const auto     recased     = Alka::Detail::recase(kShort, false);
        const auto     recasedView = recased.view();
        if (recasedView.empty() || Alka::Detail::isDigitAscii(recasedView.front()) ||
            !std::ranges::all_of(recasedView, [](const char ch) {
                return Alka::Detail::isAlnumAscii(ch) || ch == '_' || ch == '$';
            })) {
            return "payload";
        }
        return std::string(recasedView);
    }
}

template <class Topic>
[[nodiscard]] auto formatTopicSpecLine(const Alka::TsNameRegistry& reg) -> std::string {
    using Payload = Topic::Payload;
    std::string argsTuple;
    if constexpr (std::is_void_v<Payload>) {
        argsTuple = "[]";
    } else if constexpr (IsTuplePayload<Payload>::value) {
        argsTuple = [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            std::string elems;
            (
                    [&] {
                        if (!elems.empty()) {
                            elems += ", ";
                        }
                        using Elem = std::tuple_element_t<Is, Payload>;
                        elems += std::format("arg{}: {}", Is, renderTsType<Elem>(reg));
                    }(),
                    ...);
            return "[" + elems + "]";
        }(std::make_index_sequence<std::tuple_size_v<Payload>>{});
    } else {
        argsTuple = std::format("[{}: {}]", topicPayloadParamName<Topic>(), renderTsType<Payload>(reg));
    }
    return std::format("    \"{}\": {{ args: {}; cancellable: {}; mutable: {} }};\n",
                       Topic::topic,
                       argsTuple,
                       Topic::isCancellable,
                       Topic::isMutable);
}

[[nodiscard]] auto generateBuiltinEventSpecsDts() -> std::string {
    using CloverntMod = CloverNT::Core::Modules::bridge::CloverntModule;

    Alka::TsNameRegistry reg;
    reg.mStyle         = Alka::TsStyle::EsModule;
    reg.mCurrentModule = std::string(Alka::modulePathOf<CloverntMod>());
    collectBoundModuleSymbols<CloverntMod>(reg);

    std::unordered_set<std::type_index> emitted;
    std::string                         extraDecls;
    [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        (ensureReflectedTypesEmitted<typename std::tuple_element_t<Is, BuiltinTopics>::Payload>(
                 reg, emitted, extraDecls),
         ...);
    }(std::make_index_sequence<std::tuple_size_v<BuiltinTopics>>{});

    std::string out;
    if (!extraDecls.empty()) {
        out += '\n';
        out += extraDecls;
    }
    out += "\n/**\n * Built-in event topic specifications.\n */\n";
    out += "export interface CloverBuiltinEventSpecs {\n";
    [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        ((out += formatTopicSpecLine<std::tuple_element_t<Is, BuiltinTopics>>(reg)), ...);
    }(std::make_index_sequence<std::tuple_size_v<BuiltinTopics>>{});
    out += "}\n";
    out += "export type CloverBuiltinEventName = keyof CloverBuiltinEventSpecs;\n";
    return out;
}

} // namespace

int main(const int argc, char** argv) {
    if (argc < 2) {
        std::println("usage: {} <output.d.ts>", argv[0]);
        return 2;
    }
    using CloverntMod = CloverNT::Core::Modules::bridge::CloverntModule;
    const Alka::TsGenOptions options{.mStyle = Alka::TsStyle::EsModule};
    std::string              dts = unwrapAmbientModule<CloverntMod>(Alka::generateDts<CloverntMod>(options));
    dts += generateBuiltinEventSpecsDts();

    std::ofstream out(argv[1], std::ios::binary);
    if (!out) {
        std::println("GenCloverntDts: cannot open '{}' for writing\n", argv[1]);
        return 1;
    }
    out << dts;
    return out ? 0 : 1;
}
