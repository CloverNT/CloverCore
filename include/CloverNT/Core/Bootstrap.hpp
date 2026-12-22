#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>

namespace CloverNT::Core::Bootstrap {

[[nodiscard]] auto InitializeCoreRuntime() -> Expected<void>;

[[nodiscard]] auto AttachNodeEnvironment(const Platform::EnvironmentContext& environment) -> Expected<void>;

void StopNodeBridge() noexcept;

[[nodiscard]] auto ShutdownCoreRuntime() -> Expected<void>;

} // namespace CloverNT::Core::Bootstrap
