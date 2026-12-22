#pragma once

#include <CloverNT/API/Events/EventTopic.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Event {

struct DllLoadInfo {
    std::string   baseName;
    std::string   fullPath;
    std::uint64_t baseAddress{};
    std::uint64_t imageSize{};

    [[nodiscard]] auto moduleHandle() const noexcept -> void* {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(baseAddress));
    }
};

namespace Events {

    using DllLoad = EventTopic<"clovernt:dll-load",
                               DllLoadInfo,
                               /*Mutable=*/false,
                               /*Cancellable=*/false,
                               /*KernelOnly=*/true>;

} // namespace Events

} // namespace CloverNT::Event
