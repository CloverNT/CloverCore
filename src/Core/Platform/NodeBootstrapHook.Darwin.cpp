#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Platform/NodeHostProbe.hpp>

#include <cstdint>
#include <string_view>

#include <dlfcn.h>
#include <mach-o/dyld.h>

namespace CloverNT::Core::Platform {

bool NeedsDllLoadSubscription() noexcept {
    return true;
}

bool MatchesHostModuleBaseName(const std::string_view baseName) noexcept {
    return Utils::IequalsAscii(baseName, "QQNT") || Utils::IequalsAscii(baseName, "Electron Framework");
}

bool IsHostRuntimeLoaded() noexcept {
    if (::dlsym(RTLD_DEFAULT, "_ZN2v87Isolate10GetCurrentEv") != nullptr) {
        return true;
    }
    const std::uint32_t count = ::_dyld_image_count();
    for (std::uint32_t i = 0; i < count; ++i) {
        const char* const rawPath = ::_dyld_get_image_name(i);
        if (rawPath == nullptr) {
            continue;
        }
        std::string_view leaf{rawPath};
        if (const auto slash = leaf.rfind('/'); slash != std::string_view::npos) {
            leaf.remove_prefix(slash + 1);
        }
        if (MatchesHostModuleBaseName(leaf)) {
            return true;
        }
    }
    return false;
}

} // namespace CloverNT::Core::Platform
