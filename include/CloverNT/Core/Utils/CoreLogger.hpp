#pragma once

#include <CloverNT/API/Logger.hpp>

namespace CloverNT::Core {

[[nodiscard]] inline auto coreLogger() -> Logger& {
    static auto instance = LoggerRegistry::getInstance().getOrCreate("CloverCore");
    return *instance;
}

} // namespace CloverNT::Core
