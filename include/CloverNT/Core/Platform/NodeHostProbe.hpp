#pragma once

#include <string_view>

namespace CloverNT::Core::Platform {

[[nodiscard]] bool NeedsDllLoadSubscription() noexcept;
[[nodiscard]] bool IsHostRuntimeLoaded() noexcept;
[[nodiscard]] bool MatchesHostModuleBaseName(std::string_view baseName) noexcept;

} // namespace CloverNT::Core::Platform
