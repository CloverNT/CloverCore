#include <CloverNT/Core/Bindings/Nt/RobotGuildBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtRobotApi::getAllRobots() const -> Alka::Promise<std::vector<Nt::RobotFriendInfo>> {
    return FutureToJsPromise(Nt::Client().robot().getAllRobots());
}

auto NtRobotApi::getRobotFunctions(Nt::Peer peer, const UinParam robotUin) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().robot().getRobotFunctions(std::move(peer), robotUin.value));
}

auto NtRobotApi::resetConversation(const UinParam robotUin) const -> Alka::Promise<void> {
    return FutureToJsPromise(Nt::Client().robot().resetConversation(robotUin.value));
}

auto NtGuildApi::getSelfProfile() const -> Alka::Promise<Nt::GuildSelfProfile> {
    return FutureToJsPromise(Nt::Client().guild().getSelfProfile());
}

auto NtGuildApi::getGuildList(std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::vector<Nt::GuildSummaryInfo>> {
    return FutureToJsPromise(Nt::Client().guild().getGuildList(forceRefresh.value_or(false)));
}

auto NtGuildApi::getChannelList(std::string guildId, std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::vector<Nt::GuildChannelInfo>> {
    return FutureToJsPromise(Nt::Client().guild().getChannelList(std::move(guildId), forceRefresh.value_or(false)));
}

auto NtGuildApi::getUserAvatarPendantUrl(std::string tinyId) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().guild().getUserAvatarPendantUrl(std::move(tinyId)));
}

auto NtGuildApi::getBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds) const
        -> Alka::Promise<std::map<std::string, std::string>> {
    return FutureToJsPromise(Nt::Client().guild().getBatchUserAvatarPendantUrls(std::move(tinyIds)));
}

auto NtGuildApi::getFullAvatarPendantUrl(std::string avatarPendant) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().guild().getFullAvatarPendantUrl(std::move(avatarPendant)));
}

} // namespace CloverNT::Core::Bindings
