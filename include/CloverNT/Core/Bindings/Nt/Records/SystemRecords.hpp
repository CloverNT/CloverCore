#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::RecentContactItem>
    : ReadonlyRecord<CloverNT::Nt::RecentContactItem, "RecentContactItem"> {
    static constexpr auto doc = "Recent conversation list entry.";
};

template <>
struct Alka::Bind<CloverNT::Nt::VersionInfo> : ReadonlyRecord<CloverNT::Nt::VersionInfo, "VersionInfo"> {
    static constexpr auto doc = "Runtime and QQNT version metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::RuntimeStatusInfo>
    : ReadonlyRecord<CloverNT::Nt::RuntimeStatusInfo, "RuntimeStatusInfo"> {
    static constexpr auto doc = "Live runtime health and counters.";
};

template <>
struct Alka::Bind<CloverNT::Nt::DeviceInfo> : ReadonlyRecord<CloverNT::Nt::DeviceInfo, "DeviceInfo"> {
    static constexpr auto doc = "Host / virtualized device descriptor.";
};

template <>
struct Alka::Bind<CloverNT::Nt::MediaResourceInfo>
    : ReadonlyRecord<CloverNT::Nt::MediaResourceInfo, "MediaResourceInfo"> {
    static constexpr auto doc = "Resolved local/remote media info.";
};
