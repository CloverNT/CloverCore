#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Platform/NodeHostProbe.hpp>

#include <Windows.h>

namespace CloverNT::Core::Platform {

bool NeedsDllLoadSubscription() noexcept {
    return true;
}

bool IsHostRuntimeLoaded() noexcept {
    return GetModuleHandleW(L"QQNT.dll") != nullptr;
}

bool MatchesHostModuleBaseName(const std::string_view baseName) noexcept {
    return Utils::IequalsAscii(baseName, "QQNT.dll");
}

} // namespace CloverNT::Core::Platform
