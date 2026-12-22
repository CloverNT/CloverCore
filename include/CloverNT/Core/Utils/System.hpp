#pragma once

#include <CloverNT/API/Utils/System.hpp>

namespace CloverNT::Core::Utils::System {

using CloverNT::Utils::System::GetCurrentModuleHandle;
using CloverNT::Utils::System::GetModuleHandleOf;
using CloverNT::Utils::System::Detail::InitializeProcessShutdownProbe;
using CloverNT::Utils::System::Detail::IsProcessShuttingDown;
using CloverNT::Utils::System::Detail::MarkProcessTerminating;

} // namespace CloverNT::Core::Utils::System
