#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::RobotFriendInfo> : ReadonlyRecord<CloverNT::Nt::RobotFriendInfo, "RobotFriendInfo"> {
    static constexpr auto doc = "QQ Bot / Robot friend info.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GuildSelfProfile> : ReadonlyRecord<CloverNT::Nt::GuildSelfProfile, "GuildSelfProfile"> {
    static constexpr auto doc = "Current account's QQ Guild (GPro) profile.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GuildSummaryInfo> : ReadonlyRecord<CloverNT::Nt::GuildSummaryInfo, "GuildSummaryInfo"> {
    static constexpr auto doc = "Joined QQ Guild summary.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GuildChannelInfo> : ReadonlyRecord<CloverNT::Nt::GuildChannelInfo, "GuildChannelInfo"> {
    static constexpr auto doc = "QQ Guild channel entry.";
};
