#include <CloverNT/Core/JsHost/ReflectBridgeInternal.hpp>

#include <array>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <type_traits>
#include <utility>

namespace CloverNT::Core::JsHost::Detail {

#if CLOVER_HAS_V8_FAST_API
namespace {

    template <class O>
    concept FastOptionsCarryExternalData = requires(O& options) {
        options.isolate;
        options.data.template As<v8::External>()->Value();
    };

    template <Reflect::FastScalarKind K>
    struct FastReturnCpp {
        using Type = void;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Bool> {
        using Type = bool;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Int32> {
        using Type = std::int32_t;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Uint32> {
        using Type = std::uint32_t;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Float64> {
        using Type = double;
    };

    template <bool IsBool>
    using FastAbiParam = std::conditional_t<IsBool, bool, double>;

    [[nodiscard]] inline bool PackFastSlot(const Reflect::FastScalarKind kind,
                                           const bool                    rawBool,
                                           const double                  rawNum,
                                           Reflect::FastScalarSlot&      outSlot,
                                           Error&                        outErr) noexcept {
        switch (kind) {
        case Reflect::FastScalarKind::Bool:
            outSlot.b = rawBool;
            return true;
        case Reflect::FastScalarKind::Float64:
            outSlot.f64 = rawNum;
            return true;
        case Reflect::FastScalarKind::Int32: {
            if (!std::isfinite(rawNum) || std::trunc(rawNum) != rawNum ||
                rawNum < static_cast<double>((std::numeric_limits<std::int32_t>::min)()) ||
                rawNum > static_cast<double>((std::numeric_limits<std::int32_t>::max)())) {
                outErr = Reflect::BridgeError(Reflect::BridgeErrorCode::IntegerOverflow,
                                              "number is not a valid 32-bit signed integer");
                return false;
            }
            outSlot.i32 = static_cast<std::int32_t>(rawNum);
            return true;
        }
        case Reflect::FastScalarKind::Uint32: {
            if (!std::isfinite(rawNum) || std::trunc(rawNum) != rawNum || rawNum < 0.0 ||
                rawNum > static_cast<double>((std::numeric_limits<std::uint32_t>::max)())) {
                outErr = Reflect::BridgeError(Reflect::BridgeErrorCode::IntegerOverflow,
                                              "number is not a valid 32-bit unsigned integer");
                return false;
            }
            outSlot.u32 = static_cast<std::uint32_t>(rawNum);
            return true;
        }
        case Reflect::FastScalarKind::None:
        case Reflect::FastScalarKind::Void:
            break;
        }
        outErr = Reflect::BridgeError(Reflect::BridgeErrorCode::TypeMismatch, "unsupported fast scalar parameter");
        return false;
    }

    template <class T>
    [[nodiscard]] inline bool PackFastArgValue(const Reflect::FastScalarKind kind,
                                               const T                       raw,
                                               Reflect::FastScalarSlot&      outSlot,
                                               Error&                        outErr) noexcept {
        if constexpr (std::same_as<T, bool>) {
            return PackFastSlot(kind, raw, 0.0, outSlot, outErr);
        } else {
            return PackFastSlot(kind, false, raw, outSlot, outErr);
        }
    }

    template <Reflect::FastScalarKind RetK>
    [[nodiscard]] inline auto UnpackFastReturn(const Reflect::FastScalarSlot& slot) noexcept ->
            typename FastReturnCpp<RetK>::Type {
        if constexpr (RetK == Reflect::FastScalarKind::Bool) {
            return slot.b;
        } else if constexpr (RetK == Reflect::FastScalarKind::Int32) {
            return slot.i32;
        } else if constexpr (RetK == Reflect::FastScalarKind::Uint32) {
            return slot.u32;
        } else if constexpr (RetK == Reflect::FastScalarKind::Float64) {
            return slot.f64;
        }
    }

    template <Reflect::FastScalarKind RetK, bool... ParamIsBool>
    auto FastMethodTrampoline(v8::Local<v8::Value> receiver,
                              FastAbiParam<ParamIsBool>... rawArgs,
                              v8::FastApiCallbackOptions& options) -> typename FastReturnCpp<RetK>::Type {
        using RetT = typename FastReturnCpp<RetK>::Type;
        if constexpr (!FastOptionsCarryExternalData<v8::FastApiCallbackOptions>) {
            if constexpr (!std::is_void_v<RetT>) {
                return RetT{};
            }
        } else {
            v8::Isolate* isolate = options.isolate;
            const auto*  site =
                    options.data.IsEmpty()
                            ? nullptr
                            : static_cast<const BoundMethodSite*>(options.data.template As<v8::External>()->Value());
            if (site == nullptr || site->method == nullptr || site->method->fast.invoke == nullptr ||
                receiver.IsEmpty() || !receiver->IsObject()) {
                const v8::HandleScope scope(isolate);
                ThrowBridgeError(
                        isolate,
                        Reflect::BridgeError(Reflect::BridgeErrorCode::TypeMismatch, "invalid fast-call receiver"));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            const auto* rec    = UnwrapSignatureVerifiedRecord(receiver.As<v8::Object>());
            auto        pinned = PinWrapperRecord(rec);
            if (!pinned) {
                const v8::HandleScope scope(isolate);
                ThrowBridgeError(isolate, pinned.error());
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                const v8::HandleScope scope(isolate);
                ThrowBridgeError(
                        isolate,
                        Reflect::BridgeError(Reflect::BridgeErrorCode::TypeMismatch, "receiver class mismatch"));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            std::array<Reflect::FastScalarSlot, 4> slots{};
            Error                                  argErr{};
            std::size_t                            argIdx = 0;
            bool                                   ok     = true;
            ((ok = ok && PackFastArgValue(site->method->fast.paramKinds[argIdx], rawArgs, slots[argIdx], argErr) &&
                   (++argIdx, true)),
             ...);
            if (!ok) {
                const v8::HandleScope scope(isolate);
                ThrowBridgeError(isolate, argErr);
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            try {
                auto res = site->method->fast.invoke(targetPtr, pinned->isConst, slots.data());
                if (!res) {
                    const v8::HandleScope scope(isolate);
                    ThrowBridgeError(isolate, res.error());
                    if constexpr (!std::is_void_v<RetT>) {
                        return RetT{};
                    } else {
                        return;
                    }
                }
                if constexpr (!std::is_void_v<RetT>) {
                    return UnpackFastReturn<RetK>(*res);
                }
            } catch (const std::exception& ex) {
                const v8::HandleScope scope(isolate);
                ThrowBridgeError(isolate, Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed, ex.what()));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                }
            } catch (...) {
                const v8::HandleScope scope(isolate);
                ThrowBridgeError(
                        isolate,
                        Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed, "unknown C++ exception"));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                }
            }
        }
    }

    template <Reflect::FastScalarKind RetK, bool... ParamIsBool>
    [[nodiscard]] auto CFunctionSingleton() -> const v8::CFunction* {
        static const v8::CFunction fn = v8::CFunction::Make(&FastMethodTrampoline<RetK, ParamIsBool...>);
        return &fn;
    }

    template <Reflect::FastScalarKind RetK, std::size_t Arity, std::size_t Mask = 0>
    [[nodiscard]] auto DispatchFastMask(const std::uint8_t runtimeMask) -> const v8::CFunction* {
        if constexpr (Mask < (std::size_t{1} << Arity)) {
            if (runtimeMask == Mask) {
                return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                    return CFunctionSingleton<RetK, ((Mask & (std::size_t{1} << Is)) != 0)...>();
                }(std::make_index_sequence<Arity>{});
            }
            return DispatchFastMask<RetK, Arity, Mask + 1>(runtimeMask);
        } else {
            return nullptr;
        }
    }

    template <Reflect::FastScalarKind RetK>
    [[nodiscard]] auto SelectFastArity(const std::uint8_t arity, const std::uint8_t boolMask) -> const v8::CFunction* {
        switch (arity) {
        case 0:
            return CFunctionSingleton<RetK>();
        case 1:
            return DispatchFastMask<RetK, 1>(boolMask);
        case 2:
            return DispatchFastMask<RetK, 2>(boolMask);
        case 3:
            return DispatchFastMask<RetK, 3>(boolMask);
        case 4:
            return DispatchFastMask<RetK, 4>(boolMask);
        default:
            return nullptr;
        }
    }

} // namespace

auto SelectFastCFunction(const Reflect::FastMethodDescriptor& fast) -> const v8::CFunction* {
    if constexpr (!FastOptionsCarryExternalData<v8::FastApiCallbackOptions>) {
        (void) fast;
        return nullptr;
    } else {
        if (fast.invoke == nullptr || fast.arity > 4) {
            return nullptr;
        }
        std::uint8_t boolMask = 0;
        for (std::uint8_t i = 0; i < fast.arity; ++i) {
            if (fast.paramKinds[i] == Reflect::FastScalarKind::None ||
                fast.paramKinds[i] == Reflect::FastScalarKind::Void) {
                return nullptr;
            }
            if (fast.paramKinds[i] == Reflect::FastScalarKind::Bool) {
                boolMask |= static_cast<std::uint8_t>(1u << i);
            }
        }
        switch (fast.returnKind) {
        case Reflect::FastScalarKind::Void:
            return SelectFastArity<Reflect::FastScalarKind::Void>(fast.arity, boolMask);
        case Reflect::FastScalarKind::Bool:
            return SelectFastArity<Reflect::FastScalarKind::Bool>(fast.arity, boolMask);
        case Reflect::FastScalarKind::Int32:
            return SelectFastArity<Reflect::FastScalarKind::Int32>(fast.arity, boolMask);
        case Reflect::FastScalarKind::Uint32:
            return SelectFastArity<Reflect::FastScalarKind::Uint32>(fast.arity, boolMask);
        case Reflect::FastScalarKind::Float64:
            return SelectFastArity<Reflect::FastScalarKind::Float64>(fast.arity, boolMask);
        case Reflect::FastScalarKind::None:
            return nullptr;
        }
        return nullptr;
    }
}
#endif

} // namespace CloverNT::Core::JsHost::Detail
