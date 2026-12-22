#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtRobotApi : public Alka::Trackable {
public:
    NtRobotApi() = default;

    [[nodiscard]] auto getAllRobots() const -> Alka::Promise<std::vector<Nt::RobotFriendInfo>>;
    [[nodiscard]] auto getRobotFunctions(Nt::Peer peer, UinParam robotUin) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto resetConversation(UinParam robotUin) const -> Alka::Promise<>;
};

class NtGuildApi : public Alka::Trackable {
public:
    NtGuildApi() = default;

    [[nodiscard]] auto getSelfProfile() const -> Alka::Promise<Nt::GuildSelfProfile>;
    [[nodiscard]] auto getGuildList(std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::vector<Nt::GuildSummaryInfo>>;
    [[nodiscard]] auto getChannelList(std::string guildId, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::vector<Nt::GuildChannelInfo>>;
    [[nodiscard]] auto getUserAvatarPendantUrl(std::string tinyId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds) const
            -> Alka::Promise<std::map<std::string, std::string>>;
    [[nodiscard]] auto getFullAvatarPendantUrl(std::string avatarPendant) const -> Alka::Promise<std::string>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtRobotApi> : Class<CloverNT::Core::Bindings::NtRobotApi, "NtRobotApi"> {
    using R                       = CloverNT::Core::Bindings::NtRobotApi;
    static constexpr auto doc     = "QQNT Robot / QQ Bot friend and command service.";
    static constexpr auto members = Alka::members(Alka::method<&R::getAllRobots>(),
                                                  Alka::method<&R::getRobotFunctions>(arg("peer"), arg("robotUin")),
                                                  Alka::method<&R::resetConversation>(arg("robotUin")));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtGuildApi> : Class<CloverNT::Core::Bindings::NtGuildApi, "NtGuildApi"> {
    using G = CloverNT::Core::Bindings::NtGuildApi;
    static constexpr auto doc =
            "QQNT Guild (GPro QQ Channels) profile, guild list, channel list, and avatar pendant service.";
    static constexpr auto members = Alka::members(Alka::method<&G::getSelfProfile>(),
                                                  Alka::method<&G::getGuildList>(arg("forceRefresh")),
                                                  Alka::method<&G::getChannelList>(arg("guildId"), arg("forceRefresh")),
                                                  Alka::method<&G::getUserAvatarPendantUrl>(arg("tinyId")),
                                                  Alka::method<&G::getBatchUserAvatarPendantUrls>(arg("tinyIds")),
                                                  Alka::method<&G::getFullAvatarPendantUrl>(arg("avatarPendant")));
};
