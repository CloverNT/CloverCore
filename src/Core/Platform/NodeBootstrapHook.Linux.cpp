#include <CloverNT/Core/Platform/NodeHostProbe.hpp>

namespace CloverNT::Core::Platform {

bool NeedsDllLoadSubscription() noexcept {
    return false;
}

bool IsHostRuntimeLoaded() noexcept {
    return true;
}

bool MatchesHostModuleBaseName(const std::string_view) noexcept {
    return false;
}

} // namespace CloverNT::Core::Platform
