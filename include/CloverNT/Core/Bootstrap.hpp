#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>

namespace CloverNT::Core::Bootstrap {

[[nodiscard]] auto initializeCoreRuntime() -> Expected<void>;

[[nodiscard]] auto attachNodeEnvironment(const Platform::EnvironmentContext& environment) -> Expected<void>;

void stopNodeBridge() noexcept;

[[nodiscard]] auto shutdownCoreRuntime() -> Expected<void>;

} // namespace CloverNT::Core::Bootstrap
