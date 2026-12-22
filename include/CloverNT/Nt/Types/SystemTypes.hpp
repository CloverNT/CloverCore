#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

struct VersionInfo {
    std::string appName;
    std::string appVersion;
    std::string protocolVersion;
    std::string runtimeMode;
    std::string qqVersion;
    std::string buildId;
};

struct RuntimeStatusInfo {
    bool         online{};
    bool         good{};
    std::string  mode;
    std::string  phase;
    std::int64_t selfUin{};
    std::string  selfUid;
    std::int64_t messagesReceived{};
    std::int64_t messagesSent{};
    std::int64_t lastMessageTime{};
    std::int64_t uptimeMs{};
};

struct DeviceInfo {
    std::string platform;
    std::string arch;
    std::string deviceName;
    std::string osVersion;
    std::string kernelVersion;
};

} // namespace CloverNT::Nt
