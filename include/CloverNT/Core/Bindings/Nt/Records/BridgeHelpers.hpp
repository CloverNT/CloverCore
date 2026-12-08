#pragma once
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/API/Nt/Types.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>

#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

struct UinParam {
    std::int64_t value{};
};

struct SendableParam {
    std::vector<Nt::MessageSegment> segments;
};

[[nodiscard]] auto parseJsUin(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<UinParam>;
[[nodiscard]] auto parseJsSendable(Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<SendableParam>;

[[nodiscard]] auto parseJsPeer(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<Nt::Peer>;
[[nodiscard]] auto toJsPeer(const Alka::ConvertCtx& cx, const Nt::Peer& value) -> v8::Local<v8::Value>;

[[nodiscard]] auto parseJsForwardNode(Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::ForwardNode>;
[[nodiscard]] auto toJsForwardNode(Alka::ConvertCtx& cx, const Nt::ForwardNode& value) -> v8::Local<v8::Value>;

[[nodiscard]] auto parseJsOnlineStatus(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::OnlineStatusInfo>;
[[nodiscard]] auto toJsOnlineStatus(const Alka::ConvertCtx& cx, const Nt::OnlineStatusInfo& value)
        -> v8::Local<v8::Value>;

template <class T>
[[nodiscard]] auto futureToJsPromise(Async::Future<T> fut) -> Alka::Promise<T> {
    auto jsPromise = Alka::Promise<T>::create();
    auto settler   = jsPromise.settler();
    fut.then([settler](Expected<T> res) mutable {
        if (!res) {
            (void) settler.reject(res.error().message);
            return;
        }
        if constexpr (std::is_void_v<T>) {
            (void) settler.resolve();
        } else {
            (void) settler.resolve(std::move(*res));
        }
    });
    return jsPromise;
}

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Converter<CloverNT::Core::Modules::bridge::UinParam> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Modules::bridge::UinParam> {
        return CloverNT::Core::Modules::bridge::parseJsUin(cx, value);
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::UinParam> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "number | string"};
    }
};

template <>
struct Alka::Converter<CloverNT::Core::Modules::bridge::SendableParam> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Modules::bridge::SendableParam> {
        return CloverNT::Core::Modules::bridge::parseJsSendable(cx, value);
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::SendableParam> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        const auto segName = Detail::tsNameOf<CloverNT::Nt::MessageSegment>(reg).mText;
        return {.mText = "string | " + segName + " | ReadonlyArray<" + segName + "> | { build(): " + segName + "[] }"};
    }
};
