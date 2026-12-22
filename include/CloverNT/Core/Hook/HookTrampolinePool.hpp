#pragma once

#include <CloverNT/API/Memory/Memory.hpp>

namespace CloverNT::Core::Hook {

[[nodiscard]] auto AllocateRelay(void* initialTarget) noexcept -> Memory::Detail::CoreRelayHandle;
void               RedirectRelay(Memory::Detail::CoreRelayHandle relay, void* newTarget) noexcept;
void               ReleaseRelay(Memory::Detail::CoreRelayHandle relay) noexcept;

} // namespace CloverNT::Core::Hook
