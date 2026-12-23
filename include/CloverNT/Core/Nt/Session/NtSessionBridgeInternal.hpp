#pragma once

#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Runtime/Host.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace CloverNT::Core::Nt::SessionDetail {

[[nodiscard]] auto BridgeLogger() -> Logger&;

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
