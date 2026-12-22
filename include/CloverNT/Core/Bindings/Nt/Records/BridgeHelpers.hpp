#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>
#include <CloverNT/Nt/MessageBuilder.hpp>
#include <CloverNT/Nt/Segments.hpp>
#include <CloverNT/Nt/Services.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::Bindings {

struct UinParam {
    std::int64_t value{};
};

struct SendableParam {
    std::vector<Nt::MessageSegment> segments;
};

[[nodiscard]] auto ParseJsUin(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<UinParam>;
[[nodiscard]] auto ParseJsSendable(Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<SendableParam>;

[[nodiscard]] auto ParseJsPeer(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<Nt::Peer>;
[[nodiscard]] auto ToJsPeer(const Alka::ConvertCtx& cx, const Nt::Peer& value) -> v8::Local<v8::Value>;

[[nodiscard]] auto ParseJsMessageSegment(Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::MessageSegment>;
[[nodiscard]] auto ToJsMessageSegment(Alka::ConvertCtx& cx, const Nt::MessageSegment& value) -> v8::Local<v8::Value>;

[[nodiscard]] auto ParseJsForwardNode(Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::ForwardNode>;
[[nodiscard]] auto ToJsForwardNode(Alka::ConvertCtx& cx, const Nt::ForwardNode& value) -> v8::Local<v8::Value>;

[[nodiscard]] auto ParseJsOnlineStatus(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::OnlineStatusInfo>;
[[nodiscard]] auto ToJsOnlineStatus(const Alka::ConvertCtx& cx, const Nt::OnlineStatusInfo& value)
        -> v8::Local<v8::Value>;

template <class T>
[[nodiscard]] auto FutureToJsPromise(Async::Future<T> fut) -> Alka::Promise<T> {
    auto jsPromise = Alka::Promise<T>::create();
    auto settler   = jsPromise.settler();
    std::move(fut).then([settler](Expected<T> res) mutable {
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

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Converter<CloverNT::Core::Bindings::UinParam> {
    static auto fromJs(const ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Bindings::UinParam> {
        return CloverNT::Core::Bindings::ParseJsUin(cx, value);
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Bindings::UinParam> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "number | string"};
    }
};

template <>
struct Alka::Converter<CloverNT::Core::Bindings::SendableParam> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Bindings::SendableParam> {
        return CloverNT::Core::Bindings::ParseJsSendable(cx, value);
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Bindings::SendableParam> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        const auto segName = Detail::tsNameOf<CloverNT::Nt::MessageSegment>(reg).mText;
        return {.mText = "string | " + segName + " | ReadonlyArray<" + segName + "> | { build(): " + segName + "[] }"};
    }
};
