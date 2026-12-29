#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Core/JsHook/BytecodeRewriter.hpp>
#include <CloverNT/Core/JsHook/FunctionTrampoline.hpp>
#include <CloverNT/Core/JsHook/IgnitionIr.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Plugin {
class Plugin;
}

namespace CloverNT::JsHook {

using ResourceId      = std::uint64_t;
using CallContext     = Core::JsHook::NativeCallContext;
using DetourFn        = Core::JsHook::NativeDetourFn;
using CallSiteContext = Core::JsHook::CallSiteContext;
using CallSiteDetour  = Core::JsHook::CallSiteDetourFn;
using ProbeCallback   = Core::JsHook::ProbeCallbackFn;
using IrKind          = Core::JsHook::IrKind;
using IrPatternStep   = Core::JsHook::IrPatternStep;
using MatchPolicy     = Core::JsHook::MatchPolicy;
using TargetQuery     = Core::JsHook::TargetQuery;
using FunctionIr      = Core::JsHook::FunctionIr;
using InspectReport   = Core::JsHook::InspectReport;
using PatchOpKind     = Core::JsHook::PatchOpKind;
using PatchOp         = Core::JsHook::PatchOp;
using PatchPlan       = Core::JsHook::PatchPlan;

struct Options {
    std::weak_ptr<Plugin::Plugin> owner;
    std::string                   ownerName;
    std::int32_t                  priority{0};
    bool                          enabled{true};
    bool                          watchFutureScripts{true};
};

class CloverNT_API Handle {
public:
    Handle() = default;
    explicit Handle(ResourceId id) noexcept;
    ~Handle();

    Handle(const Handle&)            = delete;
    Handle& operator=(const Handle&) = delete;

    Handle(Handle&& other) noexcept;
    auto operator=(Handle&& other) noexcept -> Handle&;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] auto     id() const noexcept -> ResourceId;
    [[nodiscard]] bool     isEnabled() const;

    [[nodiscard]] auto enable() const -> Expected<void>;
    [[nodiscard]] auto disable() const -> Expected<void>;
    [[nodiscard]] auto remove() -> Expected<void>;

    auto release() noexcept -> ResourceId;

private:
    ResourceId mId{0};
};

class TargetBuilder {
public:
    TargetBuilder() = default;

    auto label(std::string value) -> TargetBuilder& {
        mQuery.label = std::move(value);
        return *this;
    }
    auto script(std::string globPattern) -> TargetBuilder& {
        mQuery.scriptPattern = std::move(globPattern);
        return *this;
    }
    auto arity(std::uint16_t n) -> TargetBuilder& {
        mQuery.arity = n;
        return *this;
    }
    auto minArity(std::uint16_t n) -> TargetBuilder& {
        mQuery.minArity = n;
        return *this;
    }
    auto maxArity(std::uint16_t n) -> TargetBuilder& {
        mQuery.maxArity = n;
        return *this;
    }
    auto isAsync(bool v = true) -> TargetBuilder& {
        mQuery.isAsync = v;
        return *this;
    }
    auto isGenerator(bool v = true) -> TargetBuilder& {
        mQuery.isGenerator = v;
        return *this;
    }
    auto isArrow(bool v = true) -> TargetBuilder& {
        mQuery.isArrow = v;
        return *this;
    }
    auto isStrict(bool v = true) -> TargetBuilder& {
        mQuery.isStrict = v;
        return *this;
    }
    auto hasString(std::string s) -> TargetBuilder& {
        mQuery.hasStrings.push_back(std::move(s));
        return *this;
    }
    auto readsProp(std::string p) -> TargetBuilder& {
        mQuery.readsProps.push_back(std::move(p));
        return *this;
    }
    auto writesProp(std::string p) -> TargetBuilder& {
        mQuery.writesProps.push_back(std::move(p));
        return *this;
    }
    auto callsMethod(std::string m) -> TargetBuilder& {
        mQuery.callsMethods.push_back(std::move(m));
        return *this;
    }
    auto hasNumber(double n) -> TargetBuilder& {
        mQuery.hasNumbers.push_back(n);
        return *this;
    }
    auto hasObjectShape(std::vector<std::string> keys) -> TargetBuilder& {
        mQuery.hasObjectShapes.push_back(std::move(keys));
        return *this;
    }
    auto irPattern(std::vector<IrPatternStep> pattern) -> TargetBuilder& {
        mQuery.irPattern = std::move(pattern);
        return *this;
    }
    auto enclosing(TargetQuery parent) -> TargetBuilder& {
        mQuery.enclosing = std::make_shared<TargetQuery>(std::move(parent));
        return *this;
    }
    auto hasChild(TargetQuery child) -> TargetBuilder& {
        mQuery.hasChildren.push_back(std::move(child));
        return *this;
    }
    auto policy(MatchPolicy p) -> TargetBuilder& {
        mQuery.policy = p;
        return *this;
    }

    [[nodiscard]] auto build() const -> const TargetQuery& {
        return mQuery;
    }
    [[nodiscard]] operator const TargetQuery&() const {
        return mQuery;
    }

private:
    TargetQuery mQuery;
};

struct Target {
    [[nodiscard]] static auto Query(std::string label = {}) -> TargetBuilder {
        TargetBuilder b;
        if (!label.empty()) {
            b.label(std::move(label));
        }
        return b;
    }
};

class PatchBuilder {
public:
    auto replaceString(std::string from, std::string to) -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::ReplaceStringConstant,
                .matchStr   = std::move(from),
                .replaceStr = std::move(to),
        });
        return *this;
    }

    auto replaceNumber(double from, double to) -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::ReplaceNumberConstant,
                .matchNum   = from,
                .replaceNum = to,
        });
        return *this;
    }

    auto forceBranch(bool takeBranch, std::vector<IrPatternStep> pattern = {}, std::size_t occurrence = 0)
            -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::ForceBranch,
                .pattern    = std::move(pattern),
                .occurrence = occurrence,
                .boolParam  = takeBranch,
        });
        return *this;
    }

    auto invertBranch(std::vector<IrPatternStep> pattern = {}, std::size_t occurrence = 0) -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::InvertBranch,
                .pattern    = std::move(pattern),
                .occurrence = occurrence,
        });
        return *this;
    }

    auto flipBoolean(std::vector<IrPatternStep> pattern = {}, std::size_t occurrence = 0) -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::FlipBooleanLiteral,
                .pattern    = std::move(pattern),
                .occurrence = occurrence,
        });
        return *this;
    }

    auto nopRange(std::vector<IrPatternStep> pattern, std::size_t occurrence = 0) -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::NopRange,
                .pattern    = std::move(pattern),
                .occurrence = occurrence,
        });
        return *this;
    }

    auto atCall(std::string calleeName, CallSiteDetour detour, std::size_t occurrence = 0) -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::DetourCallSite,
                .occurrence = occurrence,
                .matchStr   = std::move(calleeName),
                .callDetour = std::move(detour),
        });
        return *this;
    }

    auto atCallPattern(std::vector<IrPatternStep> pattern, CallSiteDetour detour, std::size_t occurrence = 0)
            -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind       = PatchOpKind::DetourCallSite,
                .pattern    = std::move(pattern),
                .occurrence = occurrence,
                .callDetour = std::move(detour),
        });
        return *this;
    }

    auto insertProbe(std::vector<IrPatternStep> pattern, ProbeCallback cb, std::size_t occurrence = 0)
            -> PatchBuilder& {
        mOps.push_back(PatchOp{
                .kind          = PatchOpKind::InsertProbe,
                .pattern       = std::move(pattern),
                .occurrence    = occurrence,
                .probeCallback = std::move(cb),
        });
        return *this;
    }

    [[nodiscard]] auto ops() const -> const std::vector<PatchOp>& {
        return mOps;
    }

private:
    std::vector<PatchOp> mOps;
};

namespace detail {

    template <typename T>
    struct TypedValueCodec;

    template <>
    struct TypedValueCodec<v8::Local<v8::Value>> {
        static auto fromV8(v8::Isolate*, v8::Local<v8::Context>, const v8::Local<v8::Value> v) -> v8::Local<v8::Value> {
            return v;
        }
        static auto toV8(v8::Isolate*, v8::Local<v8::Context>, const v8::Local<v8::Value> v) -> v8::Local<v8::Value> {
            return v;
        }
    };

    template <>
    struct TypedValueCodec<bool> {
        static auto fromV8(v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> v) -> bool {
            return !v.IsEmpty() && v->BooleanValue(iso);
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const bool v) -> v8::Local<v8::Value> {
            return v8::Boolean::New(iso, v);
        }
    };

    template <>
    struct TypedValueCodec<std::int32_t> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> v)
                -> std::int32_t {
            return !v.IsEmpty() ? v->Int32Value(ctx).FromMaybe(0) : 0;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const std::int32_t v) -> v8::Local<v8::Value> {
            return v8::Integer::New(iso, v);
        }
    };

    template <>
    struct TypedValueCodec<std::uint32_t> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> v) -> std::uint32_t {
            return !v.IsEmpty() ? v->Uint32Value(ctx).FromMaybe(0u) : 0u;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const std::uint32_t v) -> v8::Local<v8::Value> {
            return v8::Integer::NewFromUnsigned(iso, v);
        }
    };

    template <>
    struct TypedValueCodec<std::int64_t> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> v)
                -> std::int64_t {
            return !v.IsEmpty() ? v->IntegerValue(ctx).FromMaybe(0) : 0;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, std::int64_t v) -> v8::Local<v8::Value> {
            return v8::Number::New(iso, static_cast<double>(v));
        }
    };

    template <>
    struct TypedValueCodec<std::uint64_t> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> v)
                -> std::uint64_t {
            return !v.IsEmpty() ? static_cast<std::uint64_t>(v->IntegerValue(ctx).FromMaybe(0)) : 0u;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, std::uint64_t v) -> v8::Local<v8::Value> {
            return v8::Number::New(iso, static_cast<double>(v));
        }
    };

    template <>
    struct TypedValueCodec<float> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> v) -> float {
            return !v.IsEmpty() ? static_cast<float>(v->NumberValue(ctx).FromMaybe(0.0)) : 0.0f;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const float v) -> v8::Local<v8::Value> {
            return v8::Number::New(iso, static_cast<double>(v));
        }
    };

    template <>
    struct TypedValueCodec<double> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> v) -> double {
            return !v.IsEmpty() ? v->NumberValue(ctx).FromMaybe(0.0) : 0.0;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const double v) -> v8::Local<v8::Value> {
            return v8::Number::New(iso, v);
        }
    };

    template <>
    struct TypedValueCodec<std::string> {
        static auto fromV8(v8::Isolate* iso, v8::Local<v8::Context>, v8::Local<v8::Value> v) -> std::string {
            if (v.IsEmpty() || v->IsNullOrUndefined()) {
                return {};
            }
            const v8::String::Utf8Value utf8(iso, v);
            return *utf8 ? std::string(*utf8, utf8.length()) : std::string{};
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const std::string& v) -> v8::Local<v8::Value> {
            return v8::String::NewFromUtf8(iso, v.data(), v8::NewStringType::kNormal, static_cast<int>(v.size()))
                    .FromMaybe(v8::String::Empty(iso));
        }
    };

    template <typename T>
    concept SupportedTypedArg =
            requires(v8::Isolate* iso, v8::Local<v8::Context> ctx, v8::Local<v8::Value> v, std::remove_cvref_t<T> a) {
                TypedValueCodec<std::remove_cvref_t<T>>::fromV8(iso, ctx, v);
                TypedValueCodec<std::remove_cvref_t<T>>::toV8(iso, ctx, a);
            };

    template <typename R>
    concept SupportedTypedReturn = std::is_void_v<R> || (!std::is_reference_v<R> && SupportedTypedArg<R>);

    template <typename Sig>
    class OriginalFunction;

    template <typename Ret, typename... Args>
    class OriginalFunction<Ret(Args...)> {
    public:
        explicit OriginalFunction(const CallContext& call) noexcept : mCall(call) {}

        auto operator()(Args... args) const -> Ret {
            return invokeImpl(mCall.receiver, std::forward<Args>(args)...);
        }

        auto withThis(const v8::Local<v8::Value> customReceiver, Args... args) const -> Ret {
            return invokeImpl(customReceiver, std::forward<Args>(args)...);
        }

        [[nodiscard]] auto rawContext() const noexcept -> const CallContext& {
            return mCall;
        }

    private:
        auto invokeImpl(const v8::Local<v8::Value> receiver, Args... args) const -> Ret {
            v8::Local<v8::Value> out;
            if constexpr (sizeof...(Args) == 0) {
                static const std::vector<v8::Local<v8::Value>> kEmpty;
                (void) mCall.callOriginalWith(receiver, kEmpty).ToLocal(&out);
            } else {
                std::vector<v8::Local<v8::Value>> v8Args;
                v8Args.reserve(sizeof...(Args));
                (v8Args.push_back(TypedValueCodec<std::remove_cvref_t<Args>>::toV8(
                         mCall.isolate, mCall.context, std::forward<Args>(args))),
                 ...);
                (void) mCall.callOriginalWith(receiver, v8Args).ToLocal(&out);
            }
            if constexpr (!std::is_void_v<Ret>) {
                return TypedValueCodec<std::remove_cvref_t<Ret>>::fromV8(mCall.isolate, mCall.context, out);
            }
        }

        const CallContext& mCall;
    };

    template <typename Sig>
    struct SignatureTraits;

    template <typename Ret, typename... Args>
    struct SignatureTraits<Ret(Args...)> {
        using ReturnType                    = Ret;
        using ArgsTuple                     = std::tuple<Args...>;
        static constexpr bool Supported     = SupportedTypedReturn<Ret> && (SupportedTypedArg<Args> && ...);
        static constexpr auto ArgumentCount = sizeof...(Args);
    };

    template <typename Ret, typename... Args>
    struct SignatureTraits<Ret(Args...) noexcept> : SignatureTraits<Ret(Args...)> {};

    template <typename T, typename = void>
    inline constexpr bool HasSignatureTraits = false;

    template <typename T>
    inline constexpr bool HasSignatureTraits<T, std::void_t<typename SignatureTraits<T>::ReturnType>> = true;

    template <typename Sig>
    concept SupportedSignature = HasSignatureTraits<Sig> && SignatureTraits<Sig>::Supported;

    struct DetourProbe {
        struct AnyReturn {
            template <typename T>
            operator T() const noexcept;
        };

        template <typename... Args>
        auto operator()(Args&&...) const noexcept -> AnyReturn;

        template <typename... Args>
        auto withThis(v8::Local<v8::Value>, Args&&...) const noexcept -> AnyReturn;
    };

    template <typename T>
    inline constexpr bool IsOriginalFunctionParam = false;

    template <typename Sig>
    inline constexpr bool IsOriginalFunctionParam<OriginalFunction<Sig>> = true;

    template <typename Sig>
    inline constexpr bool IsOriginalFunctionParam<OriginalFunction<Sig>&> = true;

    template <typename Sig>
    inline constexpr bool IsOriginalFunctionParam<const OriginalFunction<Sig>&> = true;

    template <typename>
    struct DetourSignatureTraits;

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSignatureTraits<R (C::*)(First, Args...) const> {
        using FirstArg = First;
        using Type     = R(Args...);
    };

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSignatureTraits<R (C::*)(First, Args...)> {
        using FirstArg = First;
        using Type     = R(Args...);
    };

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSignatureTraits<R (C::*)(First, Args...) const noexcept> {
        using FirstArg = First;
        using Type     = R(Args...);
    };

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSignatureTraits<R (C::*)(First, Args...) noexcept> {
        using FirstArg = First;
        using Type     = R(Args...);
    };

    template <typename R, typename First, typename... Args>
    struct DetourSignatureTraits<R(First, Args...)> {
        using FirstArg = First;
        using Type     = R(Args...);
    };

    template <typename R, typename First, typename... Args>
    struct DetourSignatureTraits<R(First, Args...) noexcept> {
        using FirstArg = First;
        using Type     = R(Args...);
    };

    template <typename T, typename = void>
    inline constexpr bool HasConcreteCallOperator = false;

    template <typename T>
    inline constexpr bool HasConcreteCallOperator<T, std::void_t<decltype(&T::operator())>> = true;

    template <typename T, typename = void>
    inline constexpr bool HasProbeCallOperator = false;

    template <typename T>
    inline constexpr bool HasProbeCallOperator<T, std::void_t<decltype(&T::template operator()<DetourProbe>)>> = true;

    template <typename Detour>
    consteval auto DeduceDetourSignature() {
        using D = std::remove_cvref_t<Detour>;
        if constexpr (std::is_class_v<D>) {
            if constexpr (HasConcreteCallOperator<D>) {
                using Extracted = DetourSignatureTraits<decltype(&D::operator())>;
                if constexpr (IsOriginalFunctionParam<typename Extracted::FirstArg>) {
                    return static_cast<Extracted::Type*>(nullptr);
                } else {
                    return static_cast<void*>(nullptr);
                }
            } else if constexpr (HasProbeCallOperator<D>) {
                return static_cast<DetourSignatureTraits<decltype(&D::template operator()<DetourProbe>)>::Type*>(
                        nullptr);
            } else {
                return static_cast<void*>(nullptr);
            }
        } else if constexpr (std::is_pointer_v<D> && std::is_function_v<std::remove_pointer_t<D>>) {
            using Extracted = DetourSignatureTraits<std::remove_pointer_t<D>>;
            if constexpr (IsOriginalFunctionParam<typename Extracted::FirstArg>) {
                return static_cast<Extracted::Type*>(nullptr);
            } else {
                return static_cast<void*>(nullptr);
            }
        } else {
            return static_cast<void*>(nullptr);
        }
    }

    template <typename Detour>
    using DetourSignature = std::remove_pointer_t<decltype(DeduceDetourSignature<Detour>())>;

    template <typename Detour>
    concept AutoDeducibleDetour =
            requires { typename DetourSignature<Detour>; } && SupportedSignature<DetourSignature<Detour>>;

    template <typename Detour, typename Sig, typename = void>
    inline constexpr bool IsTypedDetourInvocable = false;

    template <typename Detour, typename R, typename... Args>
    inline constexpr bool
            IsTypedDetourInvocable<Detour,
                                   R(Args...),
                                   std::void_t<decltype(std::declval<Detour>()(
                                           std::declval<OriginalFunction<R(Args...)>&>(), std::declval<Args>()...))>> =
                    std::is_invocable_r_v<R, Detour, OriginalFunction<R(Args...)>&, Args...>;

    template <typename Detour, typename Sig>
    concept TypedDetourCallable = SupportedSignature<Sig> && IsTypedDetourInvocable<Detour, Sig>;

    template <typename Signature>
    struct TypedDetourAdapter;

    template <typename Ret, typename... Args>
    struct TypedDetourAdapter<Ret(Args...)> {
        using OrigFn = OriginalFunction<Ret(Args...)>;

        template <typename Fn>
        static auto wrap(Fn&& fn) -> DetourFn {
            return [userFn = std::forward<Fn>(fn)](const CallContext& call) -> v8::MaybeLocal<v8::Value> {
                OrigFn orig(call);
                auto   invoke = [&]<std::size_t... Is>(std::index_sequence<Is...>) -> v8::MaybeLocal<v8::Value> {
                    auto getArg = [&](const std::size_t idx) -> v8::Local<v8::Value> {
                        return idx < call.args.size() ? call.args[idx] : v8::Undefined(call.isolate).As<v8::Value>();
                    };
                    std::tuple<std::remove_cvref_t<Args>...> decoded{TypedValueCodec<std::remove_cvref_t<Args>>::fromV8(
                            call.isolate, call.context, getArg(Is))...};
                    if (call.isolate->HasPendingException()) {
                        return {};
                    }
                    if constexpr (std::is_void_v<Ret>) {
                        std::apply([&](auto&&... a) { userFn(orig, std::forward<decltype(a)>(a)...); },
                                   std::move(decoded));
                        if (call.isolate->HasPendingException()) {
                            return {};
                        }
                        return v8::Undefined(call.isolate);
                    } else {
                        auto res =
                                std::apply([&](auto&&... a) { return userFn(orig, std::forward<decltype(a)>(a)...); },
                                           std::move(decoded));
                        if (call.isolate->HasPendingException()) {
                            return {};
                        }
                        return TypedValueCodec<std::remove_cvref_t<Ret>>::toV8(
                                call.isolate, call.context, std::move(res));
                    }
                };
                return invoke(std::index_sequence_for<Args...>{});
            };
        }
    };

} // namespace detail

template <detail::SupportedSignature Sig>
using OriginalFunction = detail::OriginalFunction<Sig>;

struct CloverNT_API Inline {
    [[nodiscard]] static auto Create(v8::Local<v8::Context>  context,
                                     v8::Local<v8::Function> targetFn,
                                     DetourFn                detour,
                                     const Options&          options = {}) -> Expected<Handle>;

    [[nodiscard]] static auto
    Create(v8::Local<v8::Context> context, const TargetQuery& query, DetourFn detour, const Options& options = {})
            -> Expected<Handle>;

    [[nodiscard]] static auto Create(v8::Local<v8::Function> targetFn, DetourFn detour, const Options& options = {})
            -> Expected<Handle>;

    [[nodiscard]] static auto Create(const TargetQuery& query, DetourFn detour, const Options& options = {})
            -> Expected<Handle>;

    template <detail::SupportedSignature Signature, typename Fn>
        requires detail::TypedDetourCallable<Fn, Signature>
    [[nodiscard]] static auto
    Create(v8::Local<v8::Context> context, v8::Local<v8::Function> targetFn, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        return Create(
                context, targetFn, detail::TypedDetourAdapter<Signature>::wrap(std::forward<Fn>(detour)), options);
    }

    template <detail::SupportedSignature Signature, typename Fn>
        requires detail::TypedDetourCallable<Fn, Signature>
    [[nodiscard]] static auto
    Create(v8::Local<v8::Context> context, const TargetQuery& query, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        return Create(context, query, detail::TypedDetourAdapter<Signature>::wrap(std::forward<Fn>(detour)), options);
    }

    template <detail::SupportedSignature Signature, typename Fn>
        requires detail::TypedDetourCallable<Fn, Signature>
    [[nodiscard]] static auto Create(v8::Local<v8::Function> targetFn, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        return Create(targetFn, detail::TypedDetourAdapter<Signature>::wrap(std::forward<Fn>(detour)), options);
    }

    template <detail::SupportedSignature Signature, typename Fn>
        requires detail::TypedDetourCallable<Fn, Signature>
    [[nodiscard]] static auto Create(const TargetQuery& query, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        return Create(query, detail::TypedDetourAdapter<Signature>::wrap(std::forward<Fn>(detour)), options);
    }

    template <typename Fn>
        requires detail::AutoDeducibleDetour<Fn>
    [[nodiscard]] static auto
    Create(v8::Local<v8::Context> context, v8::Local<v8::Function> targetFn, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        using Sig = detail::DetourSignature<Fn>;
        return Create<Sig>(context, targetFn, std::forward<Fn>(detour), options);
    }

    template <typename Fn>
        requires detail::AutoDeducibleDetour<Fn>
    [[nodiscard]] static auto
    Create(v8::Local<v8::Context> context, const TargetQuery& query, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        using Sig = detail::DetourSignature<Fn>;
        return Create<Sig>(context, query, std::forward<Fn>(detour), options);
    }

    template <typename Fn>
        requires detail::AutoDeducibleDetour<Fn>
    [[nodiscard]] static auto Create(v8::Local<v8::Function> targetFn, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        using Sig = detail::DetourSignature<Fn>;
        return Create<Sig>(targetFn, std::forward<Fn>(detour), options);
    }

    template <typename Fn>
        requires detail::AutoDeducibleDetour<Fn>
    [[nodiscard]] static auto Create(const TargetQuery& query, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        using Sig = detail::DetourSignature<Fn>;
        return Create<Sig>(query, std::forward<Fn>(detour), options);
    }
};

struct CloverNT_API Patch {
    [[nodiscard]] static auto Create(v8::Local<v8::Context>  context,
                                     v8::Local<v8::Function> targetFn,
                                     const PatchBuilder&     builder,
                                     const Options&          options = {}) -> Expected<Handle>;

    [[nodiscard]] static auto Create(v8::Local<v8::Context> context,
                                     const TargetQuery&     query,
                                     const PatchBuilder&    builder,
                                     const Options&         options = {}) -> Expected<Handle>;

    [[nodiscard]] static auto Create(v8::Local<v8::Function> targetFn,
                                     const PatchBuilder&     builder,
                                     const Options&          options = {}) -> Expected<Handle>;

    [[nodiscard]] static auto Create(const TargetQuery& query, const PatchBuilder& builder, const Options& options = {})
            -> Expected<Handle>;
};

[[nodiscard]] CloverNT_API auto Search(v8::Local<v8::Context> context, const TargetQuery& query)
        -> Expected<std::vector<FunctionIr>>;

[[nodiscard]] CloverNT_API auto Search(const TargetQuery& query) -> Expected<std::vector<FunctionIr>>;

[[nodiscard]] CloverNT_API auto Inspect(v8::Local<v8::Context> context, v8::Local<v8::Function> fn)
        -> Expected<InspectReport>;

[[nodiscard]] CloverNT_API auto Inspect(v8::Local<v8::Context> context, const TargetQuery& query)
        -> Expected<InspectReport>;

[[nodiscard]] CloverNT_API auto Inspect(v8::Local<v8::Function> fn) -> Expected<InspectReport>;

[[nodiscard]] CloverNT_API auto Inspect(const TargetQuery& query) -> Expected<InspectReport>;

} // namespace CloverNT::JsHook
