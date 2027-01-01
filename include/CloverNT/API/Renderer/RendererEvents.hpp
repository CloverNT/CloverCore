#pragma once

#include <CloverNT/API/Events/EventTopic.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Renderer {

struct ContextReadyEvent {
    std::uint64_t contextId{};
    std::string   origin;
    std::string   url;
    bool          isMainWorld{true};
};

struct ContextUnloadEvent {
    std::uint64_t contextId{};
    std::string   origin;
    std::string   url;
};

struct BridgeStateEvent {
    bool          connected{false};
    std::uint32_t mainPid{};
};

namespace Events {

    using ContextReady = Event::EventTopic<"renderer:context_ready",
                                           ContextReadyEvent,
                                           /*Mutable=*/false,
                                           /*Cancellable=*/false,
                                           /*KernelOnly=*/true>;

    using ContextUnload = Event::EventTopic<"renderer:context_unload",
                                            ContextUnloadEvent,
                                            /*Mutable=*/false,
                                            /*Cancellable=*/false,
                                            /*KernelOnly=*/true>;

    using BridgeState = Event::EventTopic<"renderer:bridge_state",
                                          BridgeStateEvent,
                                          /*Mutable=*/false,
                                          /*Cancellable=*/false,
                                          /*KernelOnly=*/true>;

} // namespace Events

} // namespace CloverNT::Renderer
