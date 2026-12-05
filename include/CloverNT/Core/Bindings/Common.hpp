#pragma once

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/EventTopic.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntime.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <Alka/Binding/Bind.hpp>
#include <Alka/Binding/Naming.hpp>
#include <Alka/Binding/Params.hpp>
#include <Alka/Binding/Policy.hpp>
#include <Alka/Convert/Buffers.hpp>
#include <Alka/Convert/Containers.hpp>
#include <Alka/Convert/Converter.hpp>
#include <Alka/Convert/Primitives.hpp>
#include <Alka/Convert/Records.hpp>
#include <Alka/Core/NameOf.hpp>
#include <Alka/Js/Function.hpp>
#include <Alka/Js/Promise.hpp>
#include <Alka/Js/Value.hpp>
#include <Alka/Runtime/Trackable.hpp>
#include <Alka/Ts/TsTypes.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

namespace Event = CloverNT::Event;

struct DefaultStringEnumPolicy {
    static constexpr auto naming = Alka::naming(Alka::only<Alka::NameKind::EnumValue>(
            [](const std::string_view name) { return Alka::Detail::recase(name, false); }));
};

struct ExposureStringEnumPolicy {
    static constexpr auto naming = Alka::naming(Alka::rename<"MainOnly", "main">, DefaultStringEnumPolicy::naming);
};

template <Alka::Enum E, class NamingPolicy = DefaultStringEnumPolicy>
struct JsStringEnum {
    E value{};

    constexpr JsStringEnum() noexcept = default;
    constexpr JsStringEnum(const E v) noexcept : value(v) {}
    constexpr operator E() const noexcept {
        return value;
    }

    static constexpr auto entries = []<std::size_t... Is>(std::index_sequence<Is...>) {
        return std::array<std::pair<E, Alka::NameText>, sizeof...(Is)>{std::pair<E, Alka::NameText>{
                Alka::enumEntriesOf<E>[Is].mValue,
                NamingPolicy::naming.apply(Alka::NameKind::EnumValue, Alka::enumEntriesOf<E>[Is].mName),
        }...};
    }(std::make_index_sequence<Alka::enumEntriesOf<E>.size()>{});
};

using JsDeliveryMode    = JsStringEnum<Event::DeliveryMode>;
using JsVisibility      = JsStringEnum<Bridge::Visibility>;
using JsExposure        = JsStringEnum<Bridge::Exposure, ExposureStringEnumPolicy>;
using JsExecutionPolicy = JsStringEnum<Bridge::ExecutionPolicy>;
using JsOverflowPolicy  = JsStringEnum<Bridge::OverflowPolicy>;

struct JsAny : Alka::Value {
    using Value::Value;
};

template <class T>
struct JsPromiseValue : Alka::Value {
    using Value::Value;
};

struct JsEventCallback : Alka::Value {
    using Value::Value;
};

struct JsSharedArrayBuffer : Alka::Value {
    using Value::Value;
};

using JsPromiseAny          = JsPromiseValue<JsAny>;
using JsBytesView           = Alka::SharedBufferView;
using JsPromiseBytes        = JsPromiseValue<JsBytesView>;
using JsStreamBatchCallback = Alka::Function<void(std::vector<JsAny>)>;

} // namespace CloverNT::Core::Modules::bridge

template <Alka::Enum E, class NamingPolicy>
struct Alka::Converter<CloverNT::Core::Modules::bridge::JsStringEnum<E, NamingPolicy>> {
    using Wrapper = CloverNT::Core::Modules::bridge::JsStringEnum<E, NamingPolicy>;

    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<Wrapper> {
        auto raw = Converter<std::string>::fromJs(cx, value);
        if (!raw) {
            return std::unexpected(std::move(raw).error());
        }
        for (const auto& [enumVal, jsName]: Wrapper::entries) {
            if (*raw == jsName.view()) {
                return Wrapper{enumVal};
            }
        }
        std::string expected;
        for (std::size_t i = 0; i < Wrapper::entries.size(); ++i) {
            if (i > 0) {
                expected += i + 1 == Wrapper::entries.size() ? ", or " : ", ";
            }
            expected += '\'';
            expected += Wrapper::entries[i].second.view();
            expected += '\'';
        }
        return std::unexpected(ConvertError{"invalid " + std::string(typeNameOf<E>.view()) + " '" + *raw +
                                            "' (expected " + expected + ")"});
    }

    static auto toJs(ConvertCtx& cx, const Wrapper value) -> v8::Local<v8::Value> {
        for (const auto& [enumVal, jsName]: Wrapper::entries) {
            if (value.value == enumVal) {
                return Detail::utf8ToJs(cx, jsName.view());
            }
        }
        return Detail::utf8ToJs(cx, Wrapper::entries.empty() ? std::string_view{} : Wrapper::entries[0].second.view());
    }
};

template <Alka::Enum E, class NamingPolicy>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::JsStringEnum<E, NamingPolicy>> {
    using Wrapper = CloverNT::Core::Modules::bridge::JsStringEnum<E, NamingPolicy>;

    static auto get(const TsNameRegistry&) -> TsType {
        std::string unionText;
        for (std::size_t i = 0; i < Wrapper::entries.size(); ++i) {
            if (i > 0) {
                unionText += " | ";
            }
            unionText += '"';
            unionText += Wrapper::entries[i].second.view();
            unionText += '"';
        }
        return {.mText = unionText.empty() ? "never" : std::move(unionText)};
    }
};

template <>
struct Alka::Converter<CloverNT::Core::Modules::bridge::JsAny> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Modules::bridge::JsAny> {
        return CloverNT::Core::Modules::bridge::JsAny(cx, value);
    }

    static auto toJs(ConvertCtx& cx, const CloverNT::Core::Modules::bridge::JsAny& value) -> v8::Local<v8::Value> {
        return Detail::handleToJs(cx, value, v8::Undefined(cx.mIsolate));
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::JsAny> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "any"};
    }
};

template <class T>
struct Alka::Converter<CloverNT::Core::Modules::bridge::JsPromiseValue<T>> {
    static auto toJs(ConvertCtx& cx, const CloverNT::Core::Modules::bridge::JsPromiseValue<T>& value)
            -> v8::Local<v8::Value> {
        return Detail::handleToJs(cx, value, v8::Undefined(cx.mIsolate));
    }
};

template <class T>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::JsPromiseValue<T>> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        return {.mText = "Promise<" + Detail::tsNameOf<T>(reg).mText + ">"};
    }
};

template <>
struct Alka::Converter<CloverNT::Core::Modules::bridge::JsEventCallback> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Modules::bridge::JsEventCallback> {
        if (value.IsEmpty() || !value->IsFunction()) {
            return std::unexpected(ConvertError::typeMismatch("function", describeJsValue(value)));
        }
        return CloverNT::Core::Modules::bridge::JsEventCallback(cx, value);
    }

    static auto toJs(ConvertCtx& cx, const CloverNT::Core::Modules::bridge::JsEventCallback& value)
            -> v8::Local<v8::Value> {
        return Detail::handleToJs(cx, value, v8::Undefined(cx.mIsolate));
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::JsEventCallback> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "(...args: any[]) => unknown"};
    }
};

template <>
struct Alka::Converter<CloverNT::Core::Modules::bridge::JsSharedArrayBuffer> {
    static auto toJs(ConvertCtx& cx, const CloverNT::Core::Modules::bridge::JsSharedArrayBuffer& value)
            -> v8::Local<v8::Value> {
        return Detail::handleToJs(cx, value, v8::Undefined(cx.mIsolate));
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::JsSharedArrayBuffer> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "SharedArrayBuffer"};
    }
};

template <>
struct Alka::Converter<std::array<std::uint8_t, 16>> {
    static auto toJs(ConvertCtx& cx, const std::array<std::uint8_t, 16>& value) -> v8::Local<v8::Value> {
        return Converter<std::span<const std::uint8_t>>::toJs(cx, std::span<const std::uint8_t>{value});
    }

    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<std::array<std::uint8_t, 16>> {
        auto bytes = Converter<std::vector<std::uint8_t>>::fromJs(cx, value);
        if (!bytes) {
            return std::unexpected(std::move(bytes).error());
        }
        if (bytes->size() != 16) {
            return std::unexpected(ConvertError{"expected a 16-byte Uint8Array"});
        }
        std::array<std::uint8_t, 16> out{};
        std::copy_n(bytes->begin(), out.size(), out.begin());
        return out;
    }
};

template <>
struct Alka::TsTypeName<std::array<std::uint8_t, 16>> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "Uint8Array"};
    }
};
