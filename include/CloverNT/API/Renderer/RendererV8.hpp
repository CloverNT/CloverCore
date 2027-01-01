#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Reflect/Reflect.hpp>
#include <CloverNT/API/Renderer/ContextView.hpp>

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace CloverNT::Renderer {

class CloverNT_API RendererV8Facade final {
public:
    using ReflectedFn = std::function<Expected<Reflect::BridgeValue>(std::span<const Reflect::BridgeValue>)>;
#if CloverNT_RENDERER_HAS_V8
    using V8Callback      = std::function<void(const v8::FunctionCallbackInfo<v8::Value>&)>;
    using ObjectBuilderFn = std::function<v8::Local<v8::Object>(v8::Isolate*, v8::Local<v8::Context>)>;
#endif

    RendererV8Facade(std::string ownerKey, std::string pluginName) noexcept;

    [[nodiscard]] auto exposeReflected(std::string_view name, ReflectedFn fn) const -> Expected<void>;
    [[nodiscard]] auto exposeValue(std::string_view name, Reflect::BridgeValue value) const -> Expected<void>;

    template <class T>
        requires(!std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>)
    [[nodiscard]] auto exposeValue(const std::string_view name, T&& value) const -> Expected<void> {
        auto bv = Reflect::ToBridge(std::forward<T>(value));
        if (!bv) {
            return Unexpected(std::move(bv).error());
        }
        return exposeValue(name, std::move(*bv));
    }

    template <class Fn>
    [[nodiscard]] auto expose(const std::string_view name, Fn&& fn) const -> Expected<void> {
        using Decayed = std::decay_t<Fn>;
        using Traits  = Reflect::CallableTraits<Decayed>;
        static_assert(Traits::valid, "RendererV8Facade::expose requires a callable with an unambiguous signature");
        using ArgsTuple = Traits::ArgsTuple;
        using Ret       = Traits::ReturnType;

        return exposeReflected(name,
                               [callable = std::forward<Fn>(fn)](const std::span<const Reflect::BridgeValue> args)
                                       -> Expected<Reflect::BridgeValue> {
                                   return invokeTyped<Ret, ArgsTuple>(
                                           callable, args, std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{});
                               });
    }

#if CloverNT_RENDERER_HAS_V8
    [[nodiscard]] auto exposeFunction(std::string_view name, V8Callback callback) const -> Expected<void>;
    [[nodiscard]] auto exposeObject(std::string_view name, ObjectBuilderFn builder) const -> Expected<void>;
#endif

    bool unexpose(std::string_view name) const noexcept;
    void clearAll() const noexcept;

private:
    template <class Ret, class ArgsTuple, class Callable, std::size_t... Is>
    static auto invokeTyped(const Callable&                             callable,
                            const std::span<const Reflect::BridgeValue> args,
                            std::index_sequence<Is...>) -> Expected<Reflect::BridgeValue> {
        Reflect::MarshalContext                                                                mctx{};
        std::tuple<std::optional<std::remove_cvref_t<std::tuple_element_t<Is, ArgsTuple>>>...> unpacked;
        std::optional<Error>                                                                   err;

        (
                [&] {
                    if (err) {
                        return;
                    }
                    using Clean = std::remove_cvref_t<std::tuple_element_t<Is, ArgsTuple>>;
                    if (Is >= args.size()) {
                        if constexpr (Reflect::Detail::IsOptional<Clean>::value) {
                            std::get<Is>(unpacked).emplace(std::nullopt);
                            return;
                        } else {
                            err = Reflect::BridgeError(Reflect::BridgeErrorCode::ArityMismatch,
                                                       "missing argument at index " + std::to_string(Is));
                            return;
                        }
                    }
                    auto conv = Reflect::FromBridge<Clean>(args[Is], mctx);
                    if (!conv) {
                        err = Reflect::PrependErrorPath(std::move(conv).error(), "arg[" + std::to_string(Is) + "]");
                        return;
                    }
                    std::get<Is>(unpacked).emplace(std::move(*conv));
                }(),
                ...);

        if (err) {
            return Unexpected(*err);
        }

        if constexpr (std::is_void_v<Ret>) {
            callable(*std::get<Is>(unpacked)...);
            return Reflect::BridgeValue{nullptr};
        } else if constexpr (Reflect::Detail::IsExpected<Ret>::value) {
            auto res = callable(*std::get<Is>(unpacked)...);
            if (!res) {
                return Unexpected(std::move(res).error());
            }
            if constexpr (std::is_void_v<typename Ret::value_type>) {
                return Reflect::BridgeValue{nullptr};
            } else {
                return Reflect::ToBridge(*res);
            }
        } else {
            return Reflect::ToBridge(callable(*std::get<Is>(unpacked)...));
        }
    }

    std::string mOwnerKey;
    std::string mPluginName;
};

} // namespace CloverNT::Renderer
