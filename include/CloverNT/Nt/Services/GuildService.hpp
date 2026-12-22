#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/GuildTypes.hpp>

#include <map>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API GuildService {
public:
    [[nodiscard]] auto getSelfProfile() const -> Async::Future<GuildSelfProfile>;
    [[nodiscard]] auto getGuildList(bool forceRefresh = false) const -> Async::Future<std::vector<GuildSummaryInfo>>;
    [[nodiscard]] auto getChannelList(std::string guildId, bool forceRefresh = false) const
            -> Async::Future<std::vector<GuildChannelInfo>>;
    [[nodiscard]] auto getUserAvatarPendantUrl(std::string tinyId) const -> Async::Future<std::string>;
    [[nodiscard]] auto getBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds) const
            -> Async::Future<std::map<std::string, std::string>>;
    [[nodiscard]] auto getFullAvatarPendantUrl(std::string avatarPendant) const -> Async::Future<std::string>;
};

} // namespace CloverNT::Nt
