#include <CloverNT/Core/Bindings/Nt/ExtendedBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtSearchApi::searchStranger(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchUserResult>> {
    return futureToJsPromise(Nt::client().search().searchStranger(std::move(keyword)));
}

auto NtSearchApi::searchGroup(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchGroupResult>> {
    return futureToJsPromise(Nt::client().search().searchGroup(std::move(keyword)));
}

auto NtSearchApi::searchLocalInfo(std::string keyword, std::optional<std::int32_t> searchType) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().search().searchLocalInfo(std::move(keyword), searchType.value_or(0)));
}

auto NtSearchApi::clearSearchHistory() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().search().clearSearchHistory());
}

auto NtCollectionApi::getList(std::optional<std::int32_t> category, std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::CollectionItemSummary>> {
    return futureToJsPromise(Nt::client().collection().getList(category.value_or(0), count.value_or(50)));
}

auto NtCollectionApi::createTextCollection(std::string text) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().collection().createTextCollection(std::move(text)));
}

auto NtCollectionApi::deleteCollections(std::vector<std::string> cidList) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().collection().deleteCollections(std::move(cidList)));
}

auto NtCollectionApi::searchCollections(std::string keyword) const
        -> Alka::Promise<std::vector<Nt::CollectionItemSummary>> {
    return futureToJsPromise(Nt::client().collection().searchCollections(std::move(keyword)));
}

auto NtAlbumApi::getGroupAlbums(const UinParam groupId) const -> Alka::Promise<std::vector<Nt::GroupAlbumInfo>> {
    return futureToJsPromise(Nt::client().album().getGroupAlbums(groupId.value));
}

auto NtAlbumApi::createGroupAlbum(const UinParam groupId, std::string name, std::optional<std::string> desc) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().album().createGroupAlbum(groupId.value, std::move(name), desc.value_or("")));
}

auto NtAlbumApi::deleteGroupAlbum(const UinParam groupId, std::string albumId) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().album().deleteGroupAlbum(groupId.value, std::move(albumId)));
}

auto NtAlbumApi::getGroupAlbumMedias(const UinParam groupId, std::string albumId) const
        -> Alka::Promise<std::vector<Nt::GroupAlbumMediaInfo>> {
    return futureToJsPromise(Nt::client().album().getGroupAlbumMedias(groupId.value, std::move(albumId)));
}

auto NtAlbumApi::quoteMessageToGroupAlbum(const UinParam groupId, std::string albumId, std::string msgId) const
        -> Alka::Promise<void> {
    return futureToJsPromise(
            Nt::client().album().quoteMessageToGroupAlbum(groupId.value, std::move(albumId), std::move(msgId)));
}

auto NtFileAssistantApi::getFiles(std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::FileAssistantItem>> {
    return futureToJsPromise(Nt::client().fileAssistant().getFiles(count.value_or(50)));
}

auto NtFileAssistantApi::downloadFiles(std::vector<std::string> fileIds) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().fileAssistant().downloadFiles(std::move(fileIds)));
}

auto NtFileAssistantApi::deleteFiles(std::vector<std::string> fileIds) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().fileAssistant().deleteFiles(std::move(fileIds)));
}

auto NtFileAssistantApi::cancelFileAction(std::string fileId) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().fileAssistant().cancelFileAction(std::move(fileId)));
}

auto NtFileAssistantApi::saveFileAs(std::string fileId, std::string targetDir) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().fileAssistant().saveFileAs(std::move(fileId), std::move(targetDir)));
}

auto NtFlashTransferApi::getFileSetList(std::optional<std::int32_t> sceneType) const
        -> Alka::Promise<std::vector<Nt::FlashTransferFileSet>> {
    return futureToJsPromise(Nt::client().flashTransfer().getFileSetList(sceneType.value_or(0)));
}

auto NtFlashTransferApi::getFileSetInfo(std::string fileSetId) const
        -> Alka::Promise<std::optional<Nt::FlashTransferFileSet>> {
    return futureToJsPromise(Nt::client().flashTransfer().getFileSetInfo(std::move(fileSetId)));
}

auto NtFlashTransferApi::getShareLink(std::string fileSetId) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().flashTransfer().getShareLink(std::move(fileSetId)));
}

auto NtFlashTransferApi::startDownload(std::string fileSetId, std::optional<std::int32_t> sceneType) const
        -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().flashTransfer().startDownload(std::move(fileSetId), sceneType.value_or(11)));
}

auto NtSettingApi::getAutoLoginSwitch() const -> Alka::Promise<bool> {
    return futureToJsPromise(Nt::client().setting().getAutoLoginSwitch());
}

auto NtSettingApi::setAutoLoginSwitch(const bool enable) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().setting().setAutoLoginSwitch(enable));
}

auto NtSettingApi::loadUnitedConfig(std::string group) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().setting().loadUnitedConfig(std::move(group)));
}

auto NtSettingApi::isUnitedConfigSwitchOn(std::string group) const -> Alka::Promise<bool> {
    return futureToJsPromise(Nt::client().setting().isUnitedConfigSwitchOn(std::move(group)));
}

auto NtStorageApi::scanCache() const -> Alka::Promise<std::int64_t> {
    return futureToJsPromise(Nt::client().storage().scanCache());
}

auto NtStorageApi::clearChatCache(std::vector<Nt::Peer> peers) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().storage().clearChatCache(std::move(peers)));
}

auto NtStorageApi::clearAllCache() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().storage().clearAllCache());
}

auto NtRobotApi::getAllRobots() const -> Alka::Promise<std::vector<Nt::RobotFriendInfo>> {
    return futureToJsPromise(Nt::client().robot().getAllRobots());
}

auto NtRobotApi::getRobotFunctions(Nt::Peer peer, const UinParam robotUin) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().robot().getRobotFunctions(std::move(peer), robotUin.value));
}

auto NtRobotApi::resetConversation(const UinParam robotUin) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().robot().resetConversation(robotUin.value));
}

auto NtGuildApi::getSelfProfile() const -> Alka::Promise<Nt::GuildSelfProfile> {
    return futureToJsPromise(Nt::client().guild().getSelfProfile());
}

auto NtGuildApi::getGuildList(std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::vector<Nt::GuildSummaryInfo>> {
    return futureToJsPromise(Nt::client().guild().getGuildList(forceRefresh.value_or(false)));
}

auto NtGuildApi::getChannelList(std::string guildId, std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::vector<Nt::GuildChannelInfo>> {
    return futureToJsPromise(Nt::client().guild().getChannelList(std::move(guildId), forceRefresh.value_or(false)));
}

auto NtGuildApi::getUserAvatarPendantUrl(std::string tinyId) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().guild().getUserAvatarPendantUrl(std::move(tinyId)));
}

auto NtGuildApi::getBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds) const
        -> Alka::Promise<std::map<std::string, std::string>> {
    return futureToJsPromise(Nt::client().guild().getBatchUserAvatarPendantUrls(std::move(tinyIds)));
}

auto NtGuildApi::getFullAvatarPendantUrl(std::string avatarPendant) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().guild().getFullAvatarPendantUrl(std::move(avatarPendant)));
}

} // namespace CloverNT::Core::Modules::bridge
