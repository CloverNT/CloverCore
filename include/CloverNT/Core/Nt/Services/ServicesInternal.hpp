#pragma once
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtServiceBackend.hpp>

#include <atomic>
#include <format>
#include <utility>

#include "CloverNT/Runtime/Kernel.h"

namespace CloverNT::Nt::Detail {

template <class T>
[[nodiscard]] inline auto noBackendFuture() -> Async::Future<T> {
    return Async::Future<T>::rejected(
            makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "QQNT session is not active"));
}

[[nodiscard]] inline auto backend() noexcept -> Core::NtEngine::INtServiceBackend* {
    return Core::NtEngine::getServiceBackend();
}

} // namespace CloverNT::Nt::Detail
