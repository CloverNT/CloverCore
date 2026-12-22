#pragma once

#include <CloverNT/API/Logger.hpp>

namespace CloverNT::Core {

[[nodiscard]] inline auto CoreLogger() -> Logger& {
    static auto instance = LoggerRegistry::getInstance().getOrCreate("CloverCore");
    return *instance;
}

} // namespace CloverNT::Core
