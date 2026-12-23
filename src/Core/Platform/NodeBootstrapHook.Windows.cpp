#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Platform/NodeHostProbe.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <Windows.h>

namespace CloverNT::Core::Platform {

bool NeedsDllLoadSubscription() noexcept {
    return true;
}

bool IsHostRuntimeLoaded() noexcept {
    using ModuleBaseFn = CloverAddress(CloverNT_KERNEL_CALL*)(const char*);
    if (const auto fn = reinterpret_cast<ModuleBaseFn>(Host::ResolveHostSymbol("CloverModuleBase")); fn != nullptr) {
        return fn("QQNT.dll") != 0;
    }
    return GetModuleHandleW(L"QQNT.dll") != nullptr;
}

bool MatchesHostModuleBaseName(const std::string_view baseName) noexcept {
    return Utils::IequalsAscii(baseName, "QQNT.dll");
}

} // namespace CloverNT::Core::Platform
