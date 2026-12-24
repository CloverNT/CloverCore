#pragma once

#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Runtime/Host.h>

#include <Alka/Js/Value.hpp>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace CloverNT::Core::Nt::SessionDetail {

[[nodiscard]] auto BridgeLogger() -> Logger&;

[[nodiscard]] inline auto
WrapV8Value(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) -> Alka::Value {
    if (isolate == nullptr || ctx.IsEmpty() || val.IsEmpty()) {
        return {};
    }
    Alka::ConvertCtx cx{isolate, ctx};
    return {cx, val};
}

[[nodiscard]] inline auto AsV8Object(const Alka::Value& val, v8::Isolate* isolate) -> v8::Local<v8::Object> {
    if (isolate == nullptr || v8::Isolate::TryGetCurrent() != isolate) {
        return {};
    }
    const auto local = val.local(isolate);
    return !local.IsEmpty() && local->IsObject() ? local.As<v8::Object>() : v8::Local<v8::Object>{};
}

void CancelPendingPromiseContinuations(
        std::span<const std::shared_ptr<NtSessionBridge::PromiseContinuationState>> pending,
        std::string_view                                                            reason) noexcept;

struct HeadlessRuntimeMetadata {
    std::string dataDir;
    std::string qqVer;
    std::string appId;
    std::string qua;
    std::string hostName;
    std::string osVer;
    std::string osRel;
    std::string cpuName;
    std::string guid;
};

[[nodiscard]] auto ReadHeadlessSnapshot() -> std::optional<CloverHeadlessConfigSnapshot>;

[[nodiscard]] auto ResolveHeadlessRuntimeMetadata(v8::Isolate*                                       isolate,
                                                  v8::Local<v8::Context>                             ctx,
                                                  v8::Local<v8::Object>                              loginSvc,
                                                  const std::optional<CloverHeadlessConfigSnapshot>& snapOpt)
        -> HeadlessRuntimeMetadata;

} // namespace CloverNT::Core::Nt::SessionDetail
