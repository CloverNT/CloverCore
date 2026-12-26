#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Reflect/Attribute.hpp>
#include <CloverNT/API/Reflect/TypeId.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace CloverNT::Reflect {

struct AnyConstRef {
    TypeId      typeId{};
    const void* ptr{};

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return ptr != nullptr && static_cast<bool>(typeId);
    }

    template <class T>
    [[nodiscard]] auto as() const noexcept -> const std::remove_cvref_t<T>* {
        return (ptr != nullptr && typeId == typeIdOf<T>) ? static_cast<const std::remove_cvref_t<T>*>(ptr) : nullptr;
    }
};

struct AnyRef {
    TypeId typeId{};
    void*  ptr{};

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return ptr != nullptr && static_cast<bool>(typeId);
    }

    template <class T>
    [[nodiscard]] auto as() const noexcept -> std::remove_cvref_t<T>* {
        return (ptr != nullptr && typeId == typeIdOf<T>) ? static_cast<std::remove_cvref_t<T>*>(ptr) : nullptr;
    }

    // ReSharper disable once CppNonExplicitConversionOperator
    [[nodiscard]] constexpr operator AnyConstRef() const noexcept {
        return AnyConstRef{.typeId = typeId, .ptr = ptr};
    }
};

template <class T>
[[nodiscard]] constexpr auto MakeAnyRef(T& ref) noexcept -> AnyRef {
    static_assert(!std::is_const_v<T>, "use MakeAnyConstRef for const references");
    return AnyRef{.typeId = typeIdOf<T>, .ptr = std::addressof(ref)};
}

template <class T>
[[nodiscard]] constexpr auto MakeAnyConstRef(const T& ref) noexcept -> AnyConstRef {
    return AnyConstRef{.typeId = typeIdOf<T>, .ptr = std::addressof(ref)};
}

template <class T>
struct CallableTraits {
    static constexpr bool valid = false;
};

template <class R, class... Args>
struct CallableTraits<R(Args...)> {
    static constexpr bool valid          = true;
    using ReturnType                     = R;
    using ArgsTuple                      = std::tuple<Args...>;
    using Signature                      = R(Args...);
    static constexpr std::size_t arity   = sizeof...(Args);
    static constexpr bool        isConst = false;
};

template <class R, class... Args>
struct CallableTraits<R (*)(Args...)> : CallableTraits<R(Args...)> {};

template <class R, class... Args>
struct CallableTraits<R (*)(Args...) noexcept> : CallableTraits<R(Args...)> {};

template <class C, class R, class... Args>
struct CallableTraits<R (C::*)(Args...)> : CallableTraits<R(Args...)> {
    using ClassType               = C;
    static constexpr bool isConst = false;
};

template <class C, class R, class... Args>
struct CallableTraits<R (C::*)(Args...) noexcept> : CallableTraits<R(Args...)> {
    using ClassType               = C;
    static constexpr bool isConst = false;
};

template <class C, class R, class... Args>
struct CallableTraits<R (C::*)(Args...) const> : CallableTraits<R(Args...)> {
    using ClassType               = C;
    static constexpr bool isConst = true;
};

template <class C, class R, class... Args>
struct CallableTraits<R (C::*)(Args...) const noexcept> : CallableTraits<R(Args...)> {
    using ClassType               = C;
    static constexpr bool isConst = true;
};

template <class F>
    requires requires { &std::remove_cvref_t<F>::operator(); }
struct CallableTraits<F> : CallableTraits<decltype(&std::remove_cvref_t<F>::operator())> {};

template <class T>
concept MonomorphicCallable = requires { typename CallableTraits<std::remove_cvref_t<T>>::Signature; };

template <class Ptr>
struct FieldPointerTraits {
    static constexpr bool isFieldPointer = false;
};

template <class C, class M>
    requires(!std::is_function_v<M>)
struct FieldPointerTraits<M C::*> {
    static constexpr bool isFieldPointer = true;
    using ClassType                      = C;
    using FieldType                      = M;
    static constexpr bool isConst        = std::is_const_v<M>;
};

template <class Ptr>
struct MemberFunctionPointerTraits {
    static constexpr bool isMemberFn = false;
};

template <class C, class R, class... Args>
struct MemberFunctionPointerTraits<R (C::*)(Args...)> : CallableTraits<R (C::*)(Args...)> {
    static constexpr bool isMemberFn = true;
};

template <class C, class R, class... Args>
struct MemberFunctionPointerTraits<R (C::*)(Args...) noexcept> : CallableTraits<R (C::*)(Args...) noexcept> {
    static constexpr bool isMemberFn = true;
};

template <class C, class R, class... Args>
struct MemberFunctionPointerTraits<R (C::*)(Args...) const> : CallableTraits<R (C::*)(Args...) const> {
    static constexpr bool isMemberFn = true;
};

template <class C, class R, class... Args>
struct MemberFunctionPointerTraits<R (C::*)(Args...) const noexcept>
    : CallableTraits<R (C::*)(Args...) const noexcept> {
    static constexpr bool isMemberFn = true;
};

template <class Base>
struct ExtendsSpec {
    using BaseType = Base;
};

template <class Base>
[[nodiscard]] consteval auto Extends() noexcept -> ExtendsSpec<Base> {
    return {};
}

enum class MemberDescKind : std::uint8_t {
    Field,
    Accessor,
    Method,
    Overload,
    Ctor,
};

template <FixedString Name, auto FieldPtr, bool Readonly, class... Attrs>
struct FieldPropDesc {
    static constexpr auto             kind = MemberDescKind::Field;
    static constexpr std::string_view name =
            !Detail::PackRenameOverride<Attrs...>().empty() ? Detail::PackRenameOverride<Attrs...>() : Name.view();
    static constexpr auto             pointer    = FieldPtr;
    static constexpr bool             isReadonly = Readonly || Detail::PackHasReadonly<Attrs...>() ||
                                                   FieldPointerTraits<std::remove_cvref_t<decltype(FieldPtr)>>::isConst;
    static constexpr bool             isTransient = Detail::PackHasTransient<Attrs...>();
    static constexpr std::string_view description = Detail::PackDescription<Attrs...>();
};

template <FixedString Name, auto GetterPtr, auto SetterPtr = nullptr, class... Attrs>
struct AccessorPropDesc {
    static constexpr auto             kind = MemberDescKind::Accessor;
    static constexpr std::string_view name =
            !Detail::PackRenameOverride<Attrs...>().empty() ? Detail::PackRenameOverride<Attrs...>() : Name.view();
    static constexpr auto getter      = GetterPtr;
    static constexpr auto setter      = SetterPtr;
    static constexpr bool isReadonly  = std::same_as<std::remove_cvref_t<decltype(SetterPtr)>, std::nullptr_t> ||
                                        Detail::PackHasReadonly<Attrs...>();
    static constexpr bool isTransient = Detail::PackHasTransient<Attrs...>();
    static constexpr std::string_view description = Detail::PackDescription<Attrs...>();
};

template <FixedString Name, auto MethodPtr, class... Attrs>
struct MethodDesc {
    static constexpr auto             kind = MemberDescKind::Method;
    static constexpr std::string_view name =
            !Detail::PackRenameOverride<Attrs...>().empty() ? Detail::PackRenameOverride<Attrs...>() : Name.view();
    static constexpr auto             pointer     = MethodPtr;
    static constexpr std::string_view description = Detail::PackDescription<Attrs...>();
};

template <FixedString Name, auto... MethodPtrs>
    requires(sizeof...(MethodPtrs) >= 2)
struct OverloadDesc {
    static constexpr auto             kind = MemberDescKind::Overload;
    static constexpr std::string_view name = Name.view();
};

template <class... Args>
struct CtorDesc {
    static constexpr auto kind = MemberDescKind::Ctor;
    using ArgsTuple            = std::tuple<Args...>;
};

template <auto Ptr, class... Attrs>
    requires(FieldPointerTraits<std::remove_cvref_t<decltype(Ptr)>>::isFieldPointer)
[[nodiscard]] consteval auto Prop(Attrs...) noexcept {
    return FieldPropDesc<memberNameOf<Ptr>, Ptr, false, Attrs...>{};
}

template <FixedString Name, auto Ptr, class... Attrs>
    requires(FieldPointerTraits<std::remove_cvref_t<decltype(Ptr)>>::isFieldPointer)
[[nodiscard]] consteval auto Prop(Attrs...) noexcept {
    return FieldPropDesc<Name, Ptr, false, Attrs...>{};
}

template <auto GetterPtr, class... Attrs>
    requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(GetterPtr)>>::isMemberFn)
[[nodiscard]] consteval auto Prop(Attrs...) noexcept {
    return AccessorPropDesc<memberNameOf<GetterPtr>, GetterPtr, nullptr, Attrs...>{};
}

template <FixedString Name, auto GetterPtr, class... Attrs>
    requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(GetterPtr)>>::isMemberFn)
[[nodiscard]] consteval auto Prop(Attrs...) noexcept {
    return AccessorPropDesc<Name, GetterPtr, nullptr, Attrs...>{};
}

template <FixedString Name, auto GetterPtr, auto SetterPtr, class... Attrs>
    requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(GetterPtr)>>::isMemberFn &&
             MemberFunctionPointerTraits<std::remove_cvref_t<decltype(SetterPtr)>>::isMemberFn)
[[nodiscard]] consteval auto Prop(Attrs...) noexcept {
    return AccessorPropDesc<Name, GetterPtr, SetterPtr, Attrs...>{};
}

template <auto MethodPtr, class... Attrs>
    requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>::isMemberFn)
[[nodiscard]] consteval auto Method(Attrs...) noexcept {
    return MethodDesc<memberNameOf<MethodPtr>, MethodPtr, Attrs...>{};
}

template <FixedString Name, auto MethodPtr, class... Attrs>
    requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>::isMemberFn)
[[nodiscard]] consteval auto Method(Attrs...) noexcept {
    return MethodDesc<Name, MethodPtr, Attrs...>{};
}

template <FixedString Name, auto... MethodPtrs>
    requires(sizeof...(MethodPtrs) >= 2 &&
             (MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtrs)>>::isMemberFn && ...))
[[nodiscard]] consteval auto Overload() noexcept {
    return OverloadDesc<Name, MethodPtrs...>{};
}

template <class... Args>
[[nodiscard]] consteval auto Ctor() noexcept {
    return CtorDesc<Args...>{};
}

template <class... Descs>
[[nodiscard]] consteval auto Members(Descs... descs) noexcept {
    return std::tuple<Descs...>{descs...};
}

namespace Detail {

    template <class T>
    struct ReflectedBaseOf {
        using Type = void;
    };

    template <class T>
        requires requires { typename Class<T>::Base; }
    struct ReflectedBaseOf<T> {
        using Type = Class<T>::Base;
    };

    template <class T>
        requires(
                !requires { typename Class<T>::Base; } && requires { typename decltype(Class<T>::base)::BaseType; })
    struct ReflectedBaseOf<T> {
        using Type = decltype(Class<T>::base)::BaseType;
    };

    template <class Current, class Obj, class Visitor>
    constexpr void ForEachClassFieldHierarchy(Obj&& obj, Visitor&& visitor) {
        using Base = ReflectedBaseOf<Current>::Type;
        if constexpr (!std::is_void_v<Base> && ReflectedClassType<Base>) {
            ForEachClassFieldHierarchy<Base>(obj, visitor);
        }
        if constexpr (requires { Class<Current>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0&) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == MemberDescKind::Field) {
                                        if constexpr (!D::isTransient) {
                                            visitor(D::name, obj.*(D::pointer));
                                        }
                                    }
                                }(descs),
                                ...);
                    },
                    Class<Current>::members);
        }
    }

    template <class Current, class Visitor>
    constexpr void ForEachClassPropertyDescHierarchy(Visitor&& visitor) {
        using Base = ReflectedBaseOf<Current>::Type;
        if constexpr (!std::is_void_v<Base> && ReflectedClassType<Base>) {
            ForEachClassPropertyDescHierarchy<Base>(visitor);
        }
        if constexpr (requires { Class<Current>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0& d) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == MemberDescKind::Field ||
                                                  D::kind == MemberDescKind::Accessor) {
                                        visitor(d);
                                    }
                                }(descs),
                                ...);
                    },
                    Class<Current>::members);
        }
    }

    template <class Current, class Visitor>
    constexpr void ForEachClassMethodDescHierarchy(Visitor&& visitor) {
        using Base = ReflectedBaseOf<Current>::Type;
        if constexpr (!std::is_void_v<Base> && ReflectedClassType<Base>) {
            ForEachClassMethodDescHierarchy<Base>(visitor);
        }
        if constexpr (requires { Class<Current>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0& d) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == MemberDescKind::Method ||
                                                  D::kind == MemberDescKind::Overload) {
                                        visitor(d);
                                    }
                                }(descs),
                                ...);
                    },
                    Class<Current>::members);
        }
    }

    template <class Current, class Obj, class Visitor>
    constexpr void VisitClassPropertiesHierarchy(Obj&& obj, Visitor&& visitor) {
        using Base = ReflectedBaseOf<Current>::Type;
        if constexpr (!std::is_void_v<Base> && ReflectedClassType<Base>) {
            VisitClassPropertiesHierarchy<Base>(obj, visitor);
        }
        if constexpr (requires { Class<Current>::members; }) {
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<class D0>(const D0&) {
                                    using D = std::remove_cvref_t<D0>;
                                    if constexpr (D::kind == MemberDescKind::Field) {
                                        if constexpr (!D::isTransient) {
                                            visitor(D::name, obj.*(D::pointer));
                                        }
                                    } else if constexpr (D::kind == MemberDescKind::Accessor) {
                                        if constexpr (!D::isTransient) {
                                            if constexpr (requires { (obj.*(D::getter))(); }) {
                                                visitor(D::name, (obj.*(D::getter))());
                                            }
                                        }
                                    }
                                }(descs),
                                ...);
                    },
                    Class<Current>::members);
        }
    }

} // namespace Detail

template <class T, class Visitor>
    requires(ReflectedAggregate<T> || ReflectedClassType<T>)
constexpr void ForEachField(T&& obj, Visitor&& visitor) {
    if constexpr (ReflectedAggregate<T>) {
        ForEachAggregateField(std::forward<T>(obj), std::forward<Visitor>(visitor));
    } else {
        Detail::ForEachClassFieldHierarchy<std::remove_cvref_t<T>>(std::forward<T>(obj),
                                                                   std::forward<Visitor>(visitor));
    }
}

template <class T, class Visitor>
    requires ReflectedClassType<T>
constexpr void ForEachPropertyDesc(Visitor&& visitor) {
    Detail::ForEachClassPropertyDescHierarchy<std::remove_cvref_t<T>>(std::forward<Visitor>(visitor));
}

template <class T, class Visitor>
    requires ReflectedClassType<T>
constexpr void ForEachMethodDesc(Visitor&& visitor) {
    Detail::ForEachClassMethodDescHierarchy<std::remove_cvref_t<T>>(std::forward<Visitor>(visitor));
}

template <class T, class Visitor>
    requires(ReflectedAggregate<T> || ReflectedClassType<T>)
constexpr void VisitProperties(T&& obj, Visitor&& visitor) {
    if constexpr (ReflectedAggregate<T>) {
        ForEachAggregateField(std::forward<T>(obj), std::forward<Visitor>(visitor));
    } else {
        Detail::VisitClassPropertiesHierarchy<std::remove_cvref_t<T>>(std::forward<T>(obj),
                                                                      std::forward<Visitor>(visitor));
    }
}

} // namespace CloverNT::Reflect
