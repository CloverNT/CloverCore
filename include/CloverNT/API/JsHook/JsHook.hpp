#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Core/JsHook/BytecodeRewriter.hpp>
#include <CloverNT/Core/JsHook/IgnitionIr.hpp>
#include <CloverNT/Core/JsHook/SfiTrampoline.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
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
    struct V8TypedCodec;

    template <>
    struct V8TypedCodec<v8::Local<v8::Value>> {
        static auto fromV8(v8::Isolate*, v8::Local<v8::Context>, const v8::Local<v8::Value> v) -> v8::Local<v8::Value> {
            return v;
        }
        static auto toV8(v8::Isolate*, v8::Local<v8::Context>, const v8::Local<v8::Value> v) -> v8::Local<v8::Value> {
            return v;
        }
    };

    template <>
    struct V8TypedCodec<bool> {
        static auto fromV8(v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> v) -> bool {
            return !v.IsEmpty() && v->BooleanValue(iso);
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const bool v) -> v8::Local<v8::Value> {
            return v8::Boolean::New(iso, v);
        }
    };

    template <>
    struct V8TypedCodec<std::int32_t> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> v)
                -> std::int32_t {
            return !v.IsEmpty() ? v->Int32Value(ctx).FromMaybe(0) : 0;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const std::int32_t v) -> v8::Local<v8::Value> {
            return v8::Integer::New(iso, v);
        }
    };

    template <>
    struct V8TypedCodec<std::uint32_t> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> v) -> std::uint32_t {
            return !v.IsEmpty() ? v->Uint32Value(ctx).FromMaybe(0u) : 0u;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const std::uint32_t v) -> v8::Local<v8::Value> {
            return v8::Integer::NewFromUnsigned(iso, v);
        }
    };

    template <>
    struct V8TypedCodec<std::int64_t> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> v)
                -> std::int64_t {
            return !v.IsEmpty() ? v->IntegerValue(ctx).FromMaybe(0) : 0;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, std::int64_t v) -> v8::Local<v8::Value> {
            return v8::Number::New(iso, static_cast<double>(v));
        }
    };

    template <>
    struct V8TypedCodec<double> {
        static auto fromV8(v8::Isolate*, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> v) -> double {
            return !v.IsEmpty() ? v->NumberValue(ctx).FromMaybe(0.0) : 0.0;
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const double v) -> v8::Local<v8::Value> {
            return v8::Number::New(iso, v);
        }
    };

    template <>
    struct V8TypedCodec<std::string> {
        static auto fromV8(v8::Isolate* iso, v8::Local<v8::Context>, v8::Local<v8::Value> v) -> std::string {
            if (v.IsEmpty() || v->IsNullOrUndefined()) {
                return {};
            }
            const v8::String::Utf8Value utf8(iso, v);
            return *utf8 ? std::string(*utf8, utf8.length()) : std::string{};
        }
        static auto toV8(v8::Isolate* iso, v8::Local<v8::Context>, const std::string& v) -> v8::Local<v8::Value> {
            return v8::String::NewFromUtf8(iso, v.data(), v8::NewStringType::kNormal, static_cast<int>(v.size()))
                    .ToLocalChecked();
        }
    };

    template <typename Signature>
    struct TypedDetourAdapter;

    template <typename Ret, typename... Args>
    struct TypedDetourAdapter<Ret(Args...)> {
        using OrigFn = std::function<Ret(Args...)>;

        template <typename Fn>
        static auto wrap(Fn&& fn) -> DetourFn {
            return [userFn = std::forward<Fn>(fn)](const CallContext& call) -> v8::MaybeLocal<v8::Value> {
                OrigFn orig = [&call](Args... a) -> Ret {
                    std::vector<v8::Local<v8::Value>> v8Args;
                    v8Args.reserve(sizeof...(Args));
                    (v8Args.push_back(V8TypedCodec<std::remove_cvref_t<Args>>::toV8(
                             call.isolate, call.context, std::forward<Args>(a))),
                     ...);
                    v8::Local<v8::Value> out;
                    (void) call.callOriginal(v8Args).ToLocal(&out);
                    if constexpr (!std::is_void_v<Ret>) {
                        return V8TypedCodec<std::remove_cvref_t<Ret>>::fromV8(call.isolate, call.context, out);
                    }
                };
                auto invoke = [&]<std::size_t... Is>(std::index_sequence<Is...>) -> v8::MaybeLocal<v8::Value> {
                    auto getArg = [&](const std::size_t idx) -> v8::Local<v8::Value> {
                        return idx < call.args.size() ? call.args[idx] : v8::Undefined(call.isolate).As<v8::Value>();
                    };
                    if constexpr (std::is_void_v<Ret>) {
                        userFn(orig,
                               V8TypedCodec<std::remove_cvref_t<Args>>::fromV8(
                                       call.isolate, call.context, getArg(Is))...);
                        if (call.isolate->HasPendingException()) {
                            return {};
                        }
                        return v8::Undefined(call.isolate);
                    } else {
                        auto res = userFn(orig,
                                          V8TypedCodec<std::remove_cvref_t<Args>>::fromV8(
                                                  call.isolate, call.context, getArg(Is))...);
                        if (call.isolate->HasPendingException()) {
                            return {};
                        }
                        return V8TypedCodec<std::remove_cvref_t<Ret>>::toV8(call.isolate, call.context, std::move(res));
                    }
                };
                return invoke(std::index_sequence_for<Args...>{});
            };
        }
    };

} // namespace detail

struct CloverNT_API Inline {
    [[nodiscard]] static auto Create(v8::Local<v8::Context>  context,
                                     v8::Local<v8::Function> targetFn,
                                     DetourFn                detour,
                                     const Options&          options = {}) -> Expected<Handle>;

    [[nodiscard]] static auto
    Create(v8::Local<v8::Context> context, const TargetQuery& query, DetourFn detour, const Options& options = {})
            -> Expected<Handle>;

    template <typename Signature, typename Fn>
    [[nodiscard]] static auto CreateTyped(v8::Local<v8::Context>  context,
                                          v8::Local<v8::Function> targetFn,
                                          Fn&&                    detour,
                                          const Options&          options = {}) -> Expected<Handle> {
        return Create(
                context, targetFn, detail::TypedDetourAdapter<Signature>::wrap(std::forward<Fn>(detour)), options);
    }

    template <typename Signature, typename Fn>
    [[nodiscard]] static auto
    CreateTyped(v8::Local<v8::Context> context, const TargetQuery& query, Fn&& detour, const Options& options = {})
            -> Expected<Handle> {
        return Create(context, query, detail::TypedDetourAdapter<Signature>::wrap(std::forward<Fn>(detour)), options);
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
};

[[nodiscard]] CloverNT_API auto Search(v8::Local<v8::Context> context, const TargetQuery& query)
        -> Expected<std::vector<FunctionIr>>;

[[nodiscard]] CloverNT_API auto Inspect(v8::Local<v8::Context> context, v8::Local<v8::Function> fn)
        -> Expected<InspectReport>;

[[nodiscard]] CloverNT_API auto Inspect(v8::Local<v8::Context> context, const TargetQuery& query)
        -> Expected<InspectReport>;

} // namespace CloverNT::JsHook
