#pragma once

#include <CloverNT/API/Events/EventTopic.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Event {

struct CommandExecutedEvent {
    std::string  commandName;
    std::string  qualifiedName;
    std::string  subcommandPath;
    std::string  originKind; // "group" | "private" | "temp" | "self" | "console" | "programmatic" | "remoteDebug"
    std::string  status;     // "ok" | "unknownCommand" | "parseError" | "permissionDenied" | ...
    std::int64_t senderUin{};
    std::int64_t groupId{};
    std::string  rawLine;
    std::string  errorMessage;
    double       durationMs{};
    bool         succeeded{};
};

namespace Events {

    using CommandExecuted = EventTopic<"clovernt:command-executed",
                                       CommandExecutedEvent,
                                       /*Mutable=*/false,
                                       /*Cancellable=*/false,
                                       /*KernelOnly=*/true>;

} // namespace Events

} // namespace CloverNT::Event
