#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

struct GuildSelfProfile {
    std::string tinyId;
    std::string nickname;
    std::string avatarUrl;
};

struct GuildSummaryInfo {
    std::string  guildId;
    std::string  guildName;
    std::string  guildNumber;
    std::string  avatarUrl;
    std::int64_t memberCount{};
    std::int64_t joinTime{};
};

struct GuildChannelInfo {
    std::string  guildId;
    std::string  channelId;
    std::string  channelName;
    std::int32_t channelType{};
    std::string  categoryId;
    std::string  categoryName;
};

} // namespace CloverNT::Nt
