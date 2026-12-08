#include <CloverNT/Core/Nt/Services/ServicesInternal.hpp>

namespace CloverNT::Nt {

using Detail::backend;
using Detail::noBackendFuture;

auto FileService::uploadGroupFile(const std::int64_t groupId,
                                  std::string        file,
                                  std::string        name,
                                  std::string        parentFolderId) const -> Async::Future<FileUploadResult> {
    if (auto* b = backend()) {
        return b->uploadGroupFile(groupId, std::move(file), std::move(name), std::move(parentFolderId));
    }
    return noBackendFuture<FileUploadResult>();
}

auto FileService::uploadPrivateFile(const std::int64_t userUin, std::string file, std::string name) const
        -> Async::Future<FileUploadResult> {
    if (auto* b = backend())
        return b->uploadPrivateFile(userUin, std::move(file), std::move(name));
    return noBackendFuture<FileUploadResult>();
}

auto FileService::getGroupRootFiles(const std::int64_t groupId) const -> Async::Future<GroupFileListResult> {
    if (auto* b = backend())
        return b->getGroupFiles(groupId, "/");
    return noBackendFuture<GroupFileListResult>();
}

auto FileService::getGroupFolderFiles(const std::int64_t groupId, std::string folderId) const
        -> Async::Future<GroupFileListResult> {
    if (auto* b = backend())
        return b->getGroupFiles(groupId, std::move(folderId));
    return noBackendFuture<GroupFileListResult>();
}

auto FileService::getGroupFileSpace(const std::int64_t groupId) const -> Async::Future<GroupFileSpaceInfo> {
    if (auto* b = backend())
        return b->getGroupFileSpace(groupId);
    return noBackendFuture<GroupFileSpaceInfo>();
}

auto FileService::createGroupFolder(const std::int64_t groupId,
                                    std::string        folderName,
                                    std::string        parentFolderId) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->createGroupFolder(groupId, std::move(folderName), std::move(parentFolderId));
    return noBackendFuture<std::string>();
}

auto FileService::deleteGroupFolder(const std::int64_t groupId, std::string folderId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteGroupFolder(groupId, std::move(folderId));
    return noBackendFuture<void>();
}

auto FileService::renameGroupFolder(const std::int64_t groupId, std::string folderId, std::string newName) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->renameGroupFolder(groupId, std::move(folderId), std::move(newName));
    return noBackendFuture<void>();
}

auto FileService::deleteGroupFile(const std::int64_t groupId, std::string fileId, const std::int32_t busId) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteGroupFile(groupId, std::move(fileId), busId);
    return noBackendFuture<void>();
}

auto FileService::renameGroupFile(const std::int64_t groupId,
                                  std::string        fileId,
                                  std::string        parentFolderId,
                                  std::string        newName,
                                  const std::int32_t busId) const -> Async::Future<void> {
    if (auto* b = backend()) {
        return b->renameGroupFile(groupId, std::move(fileId), std::move(parentFolderId), std::move(newName), busId);
    }
    return noBackendFuture<void>();
}

auto FileService::transGroupFile(const std::int64_t groupId, std::string fileId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->transGroupFile(groupId, std::move(fileId));
    return noBackendFuture<void>();
}

auto FileService::moveGroupFile(const std::int64_t groupId,
                                std::string        fileId,
                                std::string        srcFolderId,
                                std::string        dstFolderId,
                                const std::int32_t busId) const -> Async::Future<void> {
    if (auto* b = backend()) {
        return b->moveGroupFile(groupId, std::move(fileId), std::move(srcFolderId), std::move(dstFolderId), busId);
    }
    return noBackendFuture<void>();
}

auto FileService::getGroupFileUrl(const std::int64_t groupId, std::string fileId, const std::int32_t busId) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getGroupFileUrl(groupId, std::move(fileId), busId);
    return noBackendFuture<std::string>();
}

auto FileService::getPrivateFileUrl(const std::int64_t userUin, std::string fileUuid, std::string fileHash) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getPrivateFileUrl(userUin, std::move(fileUuid), std::move(fileHash));
    return noBackendFuture<std::string>();
}

auto FileService::getImageInfo(std::string fileIdOrMd5) const -> Async::Future<MediaResourceInfo> {
    if (auto* b = backend())
        return b->getImageInfo(std::move(fileIdOrMd5));
    return noBackendFuture<MediaResourceInfo>();
}

auto FileService::getImageUrl(std::string fileIdOrMd5, const bool isGroup) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getImageUrl(std::move(fileIdOrMd5), isGroup);
    return noBackendFuture<std::string>();
}

auto FileService::getRecordInfo(std::string fileId, std::string outFormat) const -> Async::Future<MediaResourceInfo> {
    if (auto* b = backend())
        return b->getRecordInfo(std::move(fileId), std::move(outFormat));
    return noBackendFuture<MediaResourceInfo>();
}

auto FileService::getVideoUrl(Peer peer, std::string msgId) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getVideoUrl(std::move(peer), std::move(msgId));
    return noBackendFuture<std::string>();
}

auto FileService::downloadUrl(std::string url, std::string destPath) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->downloadUrl(std::move(url), std::move(destPath));
    return noBackendFuture<std::string>();
}

auto FileService::cleanCache() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->cleanCache();
    return noBackendFuture<void>();
}

auto UserService::getProfile(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<UserProfile>> {
    if (auto* b = backend())
        return b->getProfileByUin(userUin, forceRefresh);
    return noBackendFuture<std::optional<UserProfile>>();
}

auto UserService::getProfileByUid(std::string uid, const bool forceRefresh) const
        -> Async::Future<std::optional<UserProfile>> {
    if (auto* b = backend())
        return b->getProfileByUid(std::move(uid), forceRefresh);
    return noBackendFuture<std::optional<UserProfile>>();
}

auto UserService::resolveUid(const std::int64_t userUin) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->resolveUid(userUin);
    return noBackendFuture<std::string>();
}

auto UserService::resolveUin(std::string uid) const -> Async::Future<std::int64_t> {
    if (auto* b = backend())
        return b->resolveUin(std::move(uid));
    return noBackendFuture<std::int64_t>();
}

auto UserService::resolveUids(std::vector<std::int64_t> uins) const
        -> Async::Future<std::map<std::string, std::string>> {
    if (auto* b = backend())
        return b->resolveUids(std::move(uins));
    return noBackendFuture<std::map<std::string, std::string>>();
}

auto UserService::resolveUins(std::vector<std::string> uids) const
        -> Async::Future<std::map<std::string, std::int64_t>> {
    if (auto* b = backend())
        return b->resolveUins(std::move(uids));
    return noBackendFuture<std::map<std::string, std::int64_t>>();
}

auto UserService::getCachedUin(const std::string_view uid) const noexcept -> std::int64_t {
    if (const auto* b = backend())
        return b->getCachedUin(uid);
    return 0;
}

auto UserService::getCachedUid(const std::int64_t userUin) const -> std::string {
    if (const auto* b = backend())
        return b->getCachedUid(userUin);
    return {};
}

auto UserService::setSelfProfile(ProfilePatch patch) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setSelfProfile(std::move(patch));
    return noBackendFuture<void>();
}

auto UserService::setSelfAvatar(std::string imageFile) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setSelfAvatar(std::move(imageFile));
    return noBackendFuture<void>();
}

auto UserService::setOnlineStatus(OnlineStatusInfo status) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setOnlineStatus(std::move(status));
    return noBackendFuture<void>();
}

auto UserService::getAvatarUrl(const std::int64_t userUin, const std::int32_t size) const -> std::string {
    return Core::NtEngine::formatUserAvatarUrl(userUin, size);
}

auto UserService::getGroupAvatarUrl(const std::int64_t groupId, const std::int32_t size) const -> std::string {
    return Core::NtEngine::formatGroupAvatarUrl(groupId, size);
}

auto OnlineStatusService::setStatus(OnlineStatusInfo status) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setOnlineStatus(std::move(status));
    return noBackendFuture<void>();
}

auto OnlineStatusService::getSelfStatus() const -> Async::Future<UserStatusDetail> {
    if (auto* b = backend())
        return b->getSelfOnlineStatus();
    return noBackendFuture<UserStatusDetail>();
}

auto OnlineStatusService::getUserStatus(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<UserStatusDetail> {
    if (auto* b = backend())
        return b->getUserOnlineStatus(userUin, forceRefresh);
    return noBackendFuture<UserStatusDetail>();
}

auto OnlineStatusService::getOnlineFriendStatuses() const -> Async::Future<std::vector<UserStatusDetail>> {
    if (auto* b = backend())
        return b->getOnlineFriendStatuses();
    return noBackendFuture<std::vector<UserStatusDetail>>();
}

auto OnlineStatusService::setLikeStatus(const std::int64_t userUin,
                                        const std::int32_t businessType,
                                        const bool         like) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setLikeStatus(userUin, businessType, like);
    return noBackendFuture<void>();
}

auto RecentService::getList(const std::int32_t count) const -> Async::Future<std::vector<RecentContactItem>> {
    if (auto* b = backend())
        return b->getRecentList(count);
    return noBackendFuture<std::vector<RecentContactItem>>();
}

auto RecentService::setPinned(Peer peer, const bool pinned) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setRecentPinned(std::move(peer), pinned);
    return noBackendFuture<void>();
}

auto RecentService::deleteRecentContact(Peer peer) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteRecentContact(std::move(peer));
    return noBackendFuture<void>();
}

auto RecentService::clearRecentContacts() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->clearRecentContacts();
    return noBackendFuture<void>();
}

auto RecentService::markRead(Peer peer) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->markPeerRead(std::move(peer));
    return noBackendFuture<void>();
}

auto RecentService::getUnreadCount() const -> Async::Future<std::int64_t> {
    if (auto* b = backend())
        return b->getUnreadCount();
    return noBackendFuture<std::int64_t>();
}

auto AvatarService::getUserAvatarPath(const std::int64_t userUin, const std::int32_t size) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getUserAvatarPath(userUin, size, false);
    return noBackendFuture<std::string>();
}

auto AvatarService::forceDownloadUserAvatar(const std::int64_t userUin, const std::int32_t size) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getUserAvatarPath(userUin, size, true);
    return noBackendFuture<std::string>();
}

auto AvatarService::getGroupAvatarPath(const std::int64_t groupId, const std::int32_t size) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getGroupAvatarPath(groupId, size, false);
    return noBackendFuture<std::string>();
}

auto AvatarService::forceDownloadGroupAvatar(const std::int64_t groupId, const std::int32_t size) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getGroupAvatarPath(groupId, size, true);
    return noBackendFuture<std::string>();
}

auto AvatarService::getUserAvatarUrl(const std::int64_t userUin, const std::int32_t size) const -> std::string {
    return Core::NtEngine::formatUserAvatarUrl(userUin, size);
}

auto AvatarService::getGroupAvatarUrl(const std::int64_t groupId, const std::int32_t size) const -> std::string {
    return Core::NtEngine::formatGroupAvatarUrl(groupId, size);
}

auto EmojiService::getFavEmojis(const std::int32_t count) const -> Async::Future<std::vector<CustomFaceInfo>> {
    if (auto* b = backend())
        return b->getFavEmojis(count);
    return noBackendFuture<std::vector<CustomFaceInfo>>();
}

auto EmojiService::addFavEmoji(std::string imageFile) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->addFavEmoji(std::move(imageFile));
    return noBackendFuture<void>();
}

auto EmojiService::deleteFavEmojis(std::vector<std::string> resIds) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteFavEmojis(std::move(resIds));
    return noBackendFuture<void>();
}

auto EmojiService::fetchSysEmojis() const -> Async::Future<std::vector<BaseEmojiInfo>> {
    if (auto* b = backend())
        return b->fetchSysEmojis();
    return noBackendFuture<std::vector<BaseEmojiInfo>>();
}

auto EmojiService::downloadBaseEmoji(std::string emojiId) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->downloadBaseEmoji(std::move(emojiId));
    return noBackendFuture<std::string>();
}

auto EmojiService::fetchMarketFaceInfo(std::string emojiId, std::string key, const std::int32_t emojiPackageId) const
        -> Async::Future<MarketFaceDetail> {
    if (auto* b = backend())
        return b->fetchMarketFaceInfo(std::move(emojiId), std::move(key), emojiPackageId);
    return noBackendFuture<MarketFaceDetail>();
}

auto EmojiService::ocrImage(std::string imageFile) const -> Async::Future<OcrResult> {
    if (auto* b = backend())
        return b->ocrImage(std::move(imageFile));
    return noBackendFuture<OcrResult>();
}

auto EmojiService::joinDragonEmoji(Peer peer, std::string msgId, const std::int32_t emojiId) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->joinDragonEmoji(std::move(peer), std::move(msgId), emojiId);
    return noBackendFuture<void>();
}

auto SearchService::searchStranger(std::string keyword) const -> Async::Future<std::vector<SearchUserResult>> {
    if (auto* b = backend())
        return b->searchStranger(std::move(keyword));
    return noBackendFuture<std::vector<SearchUserResult>>();
}

auto SearchService::searchGroup(std::string keyword) const -> Async::Future<std::vector<SearchGroupResult>> {
    if (auto* b = backend())
        return b->searchGroup(std::move(keyword));
    return noBackendFuture<std::vector<SearchGroupResult>>();
}

auto SearchService::searchLocalInfo(std::string keyword, const std::int32_t searchType) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->searchLocalInfo(std::move(keyword), searchType);
    return noBackendFuture<std::string>();
}

auto SearchService::clearSearchHistory() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->clearSearchHistory();
    return noBackendFuture<void>();
}

auto CollectionService::getList(const std::int32_t category, const std::int32_t count) const
        -> Async::Future<std::vector<CollectionItemSummary>> {
    if (auto* b = backend())
        return b->getCollectionList(category, count);
    return noBackendFuture<std::vector<CollectionItemSummary>>();
}

auto CollectionService::createTextCollection(std::string text) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->createTextCollection(std::move(text));
    return noBackendFuture<std::string>();
}

auto CollectionService::deleteCollections(std::vector<std::string> cidList) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteCollections(std::move(cidList));
    return noBackendFuture<void>();
}

auto CollectionService::searchCollections(std::string keyword) const
        -> Async::Future<std::vector<CollectionItemSummary>> {
    if (auto* b = backend())
        return b->searchCollections(std::move(keyword));
    return noBackendFuture<std::vector<CollectionItemSummary>>();
}

auto AlbumService::getGroupAlbums(const std::int64_t groupId) const -> Async::Future<std::vector<GroupAlbumInfo>> {
    if (auto* b = backend())
        return b->getGroupAlbums(groupId);
    return noBackendFuture<std::vector<GroupAlbumInfo>>();
}

auto AlbumService::createGroupAlbum(const std::int64_t groupId, std::string name, std::string desc) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->createGroupAlbum(groupId, std::move(name), std::move(desc));
    return noBackendFuture<std::string>();
}

auto AlbumService::deleteGroupAlbum(const std::int64_t groupId, std::string albumId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteGroupAlbum(groupId, std::move(albumId));
    return noBackendFuture<void>();
}

auto AlbumService::getGroupAlbumMedias(const std::int64_t groupId, std::string albumId) const
        -> Async::Future<std::vector<GroupAlbumMediaInfo>> {
    if (auto* b = backend())
        return b->getGroupAlbumMedias(groupId, std::move(albumId));
    return noBackendFuture<std::vector<GroupAlbumMediaInfo>>();
}

auto AlbumService::quoteMessageToGroupAlbum(const std::int64_t groupId, std::string albumId, std::string msgId) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->quoteMessageToGroupAlbum(groupId, std::move(albumId), std::move(msgId));
    return noBackendFuture<void>();
}

auto FileAssistantService::getFiles(const std::int32_t count) const -> Async::Future<std::vector<FileAssistantItem>> {
    if (auto* b = backend())
        return b->getFileAssistantItems(count);
    return noBackendFuture<std::vector<FileAssistantItem>>();
}

auto FileAssistantService::downloadFiles(std::vector<std::string> fileIds) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->downloadFileAssistantItems(std::move(fileIds));
    return noBackendFuture<void>();
}

auto FileAssistantService::deleteFiles(std::vector<std::string> fileIds) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteFileAssistantItems(std::move(fileIds));
    return noBackendFuture<void>();
}

auto FileAssistantService::cancelFileAction(std::string fileId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->cancelFileAssistantAction(std::move(fileId));
    return noBackendFuture<void>();
}

auto FileAssistantService::saveFileAs(std::string fileId, std::string targetDir) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->saveFileAssistantItemAs(std::move(fileId), std::move(targetDir));
    return noBackendFuture<void>();
}

auto FlashTransferService::getFileSetList(const std::int32_t sceneType) const
        -> Async::Future<std::vector<FlashTransferFileSet>> {
    if (auto* b = backend())
        return b->getFlashTransferList(sceneType);
    return noBackendFuture<std::vector<FlashTransferFileSet>>();
}

auto FlashTransferService::getFileSetInfo(std::string fileSetId) const
        -> Async::Future<std::optional<FlashTransferFileSet>> {
    if (auto* b = backend())
        return b->getFlashTransferInfo(std::move(fileSetId));
    return noBackendFuture<std::optional<FlashTransferFileSet>>();
}

auto FlashTransferService::getShareLink(std::string fileSetId) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getFlashTransferShareLink(std::move(fileSetId));
    return noBackendFuture<std::string>();
}

auto FlashTransferService::startDownload(std::string fileSetId, const std::int32_t sceneType) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->startFlashTransferDownload(std::move(fileSetId), sceneType);
    return noBackendFuture<void>();
}

auto SettingService::getAutoLoginSwitch() const -> Async::Future<bool> {
    if (auto* b = backend())
        return b->getAutoLoginSwitch();
    return noBackendFuture<bool>();
}

auto SettingService::setAutoLoginSwitch(const bool enable) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setAutoLoginSwitch(enable);
    return noBackendFuture<void>();
}

auto SettingService::loadUnitedConfig(std::string group) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->loadUnitedConfig(std::move(group));
    return noBackendFuture<std::string>();
}

auto SettingService::isUnitedConfigSwitchOn(std::string group) const -> Async::Future<bool> {
    if (auto* b = backend())
        return b->isUnitedConfigSwitchOn(std::move(group));
    return noBackendFuture<bool>();
}

auto StorageCleanService::scanCache() const -> Async::Future<std::int64_t> {
    if (auto* b = backend())
        return b->scanStorageCache();
    return noBackendFuture<std::int64_t>();
}

auto StorageCleanService::clearChatCache(std::vector<Peer> peers) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->clearChatCache(std::move(peers));
    return noBackendFuture<void>();
}

auto StorageCleanService::clearAllCache() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->cleanCache();
    return noBackendFuture<void>();
}

auto RobotService::getAllRobots() const -> Async::Future<std::vector<RobotFriendInfo>> {
    if (auto* b = backend())
        return b->getAllRobots();
    return noBackendFuture<std::vector<RobotFriendInfo>>();
}

auto RobotService::getRobotFunctions(Peer peer, const std::int64_t robotUin) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getRobotFunctions(std::move(peer), robotUin);
    return noBackendFuture<std::string>();
}

auto RobotService::resetConversation(const std::int64_t robotUin) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->resetRobotConversation(robotUin);
    return noBackendFuture<void>();
}

auto GuildService::getSelfProfile() const -> Async::Future<GuildSelfProfile> {
    if (auto* b = backend())
        return b->getGuildSelfProfile();
    return noBackendFuture<GuildSelfProfile>();
}

auto GuildService::getGuildList(const bool forceRefresh) const -> Async::Future<std::vector<GuildSummaryInfo>> {
    if (auto* b = backend())
        return b->getGuildList(forceRefresh);
    return noBackendFuture<std::vector<GuildSummaryInfo>>();
}

auto GuildService::getChannelList(std::string guildId, const bool forceRefresh) const
        -> Async::Future<std::vector<GuildChannelInfo>> {
    if (auto* b = backend())
        return b->getGuildChannelList(std::move(guildId), forceRefresh);
    return noBackendFuture<std::vector<GuildChannelInfo>>();
}

auto GuildService::getUserAvatarPendantUrl(std::string tinyId) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getGuildUserAvatarPendantUrl(std::move(tinyId));
    return noBackendFuture<std::string>();
}

auto GuildService::getBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds) const
        -> Async::Future<std::map<std::string, std::string>> {
    if (auto* b = backend())
        return b->getGuildBatchUserAvatarPendantUrls(std::move(tinyIds));
    return noBackendFuture<std::map<std::string, std::string>>();
}

auto GuildService::getFullAvatarPendantUrl(std::string avatarPendant) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getGuildFullAvatarPendantUrl(std::move(avatarPendant));
    return noBackendFuture<std::string>();
}

auto VasService::getUserVasInfo(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<UserVasInfo>> {
    if (auto* b = backend())
        return b->getUserVasInfo(userUin, forceRefresh);
    return noBackendFuture<std::optional<UserVasInfo>>();
}

auto VasService::getUserVasInfoByUid(std::string uid, const bool forceRefresh) const
        -> Async::Future<std::optional<UserVasInfo>> {
    if (auto* b = backend())
        return b->getUserVasInfoByUid(std::move(uid), forceRefresh);
    return noBackendFuture<std::optional<UserVasInfo>>();
}

auto VasService::getBatchUserVasInfo(std::vector<std::int64_t> userUins, const bool forceRefresh) const
        -> Async::Future<std::vector<UserVasInfo>> {
    if (auto* b = backend())
        return b->getBatchUserVasInfo(std::move(userUins), forceRefresh);
    return noBackendFuture<std::vector<UserVasInfo>>();
}

auto VasService::getVipUserData(const std::int64_t userUin) const -> Async::Future<std::optional<VasVipUserData>> {
    if (auto* b = backend())
        return b->getVipUserData(userUin);
    return noBackendFuture<std::optional<VasVipUserData>>();
}

auto VasService::getBatchVipUserData(std::vector<std::int64_t> userUins) const
        -> Async::Future<std::vector<VasVipUserData>> {
    if (auto* b = backend())
        return b->getBatchVipUserData(std::move(userUins));
    return noBackendFuture<std::vector<VasVipUserData>>();
}

auto VasService::getAvatarPendantResource(const std::int64_t pendantId, const bool download) const
        -> Async::Future<AvatarPendantResourceInfo> {
    if (auto* b = backend())
        return b->getAvatarPendantResource(pendantId, download);
    return noBackendFuture<AvatarPendantResourceInfo>();
}

auto VasService::getUserAvatarPendant(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<AvatarPendantResourceInfo>> {
    if (auto* b = backend())
        return b->getUserAvatarPendant(userUin, forceRefresh);
    return noBackendFuture<std::optional<AvatarPendantResourceInfo>>();
}

auto VasService::getBubbleResource(const std::int32_t bubbleId, const bool download) const
        -> Async::Future<BubbleResourceInfo> {
    if (auto* b = backend())
        return b->getBubbleResource(bubbleId, download);
    return noBackendFuture<BubbleResourceInfo>();
}

auto VasService::getNameplateResource(const std::int32_t nameplateId,
                                      const bool         isAlphabetDiy,
                                      const bool         preferAvif,
                                      const bool         download) const -> Async::Future<NameplateResourceInfo> {
    if (auto* b = backend())
        return b->getNameplateResource(nameplateId, isAlphabetDiy, preferAvif, download);
    return noBackendFuture<NameplateResourceInfo>();
}

auto VasService::queryMaterialUrls(std::vector<VasMaterialQueryItem> items) const
        -> Async::Future<std::vector<VasMaterialUrlInfo>> {
    if (auto* b = backend())
        return b->queryVasMaterialUrls(std::move(items));
    return noBackendFuture<std::vector<VasMaterialUrlInfo>>();
}

auto VasService::getMaterialLocalInfo(const std::int64_t bid, std::string scid) const
        -> Async::Future<VasMaterialLocalInfo> {
    if (auto* b = backend())
        return b->getVasMaterialLocalInfo(bid, std::move(scid));
    return noBackendFuture<VasMaterialLocalInfo>();
}

auto VasService::downloadMaterial(const std::int64_t bid,
                                  std::string        scid,
                                  std::string        savePath,
                                  const bool         forceUpdate) const -> Async::Future<VasMaterialLocalInfo> {
    if (auto* b = backend())
        return b->downloadVasMaterial(bid, std::move(scid), std::move(savePath), forceUpdate);
    return noBackendFuture<VasMaterialLocalInfo>();
}

auto VasService::getSelfVasSettings() const -> Async::Future<SelfVasSettings> {
    if (auto* b = backend())
        return b->getSelfVasSettings();
    return noBackendFuture<SelfVasSettings>();
}

auto VasService::getSelfBubbleId() const -> Async::Future<std::int32_t> {
    if (auto* b = backend())
        return b->getSelfBubbleId();
    return noBackendFuture<std::int32_t>();
}

auto VasService::setSelfBubbleId(const std::int32_t bubbleId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setSelfBubbleId(bubbleId);
    return noBackendFuture<void>();
}

auto VasService::setPersonalizedBubbleSwitch(const bool enable) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setPersonalizedBubbleSwitch(enable);
    return noBackendFuture<void>();
}

auto VasService::setSelfFontId(const std::int32_t fontId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setSelfFontId(fontId);
    return noBackendFuture<void>();
}

auto VasService::setUseMyFontSwitch(const bool enable) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setUseMyFontSwitch(enable);
    return noBackendFuture<void>();
}

auto VasService::getZplanAvatarInfo(const std::int64_t userUin) const -> Async::Future<std::optional<ZplanAvatarInfo>> {
    if (auto* b = backend())
        return b->getZplanAvatarInfo(userUin);
    return noBackendFuture<std::optional<ZplanAvatarInfo>>();
}

auto VasService::getBatchZplanAvatarInfos(std::vector<std::int64_t> userUins) const
        -> Async::Future<std::vector<ZplanAvatarInfo>> {
    if (auto* b = backend())
        return b->getBatchZplanAvatarInfos(std::move(userUins));
    return noBackendFuture<std::vector<ZplanAvatarInfo>>();
}

auto VasService::getAiAvatarCategories(const bool forceFetch) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getAiAvatarCategories(forceFetch);
    return noBackendFuture<std::string>();
}

auto VasService::getProfileLikeResources(std::vector<std::string> scids) const
        -> Async::Future<std::vector<ProfileLikeResourceInfo>> {
    if (auto* b = backend())
        return b->getProfileLikeResources(std::move(scids));
    return noBackendFuture<std::vector<ProfileLikeResourceInfo>>();
}

auto VasService::getCurrentTheme() const -> Async::Future<SkinThemeInfo> {
    if (auto* b = backend())
        return b->getCurrentTheme();
    return noBackendFuture<SkinThemeInfo>();
}

auto VasService::getThemeHistory() const -> Async::Future<std::vector<SkinThemeInfo>> {
    if (auto* b = backend())
        return b->getThemeHistory();
    return noBackendFuture<std::vector<SkinThemeInfo>>();
}

auto VasService::getSystemThemes() const -> Async::Future<std::vector<SkinThemeInfo>> {
    if (auto* b = backend())
        return b->getSystemThemes();
    return noBackendFuture<std::vector<SkinThemeInfo>>();
}

auto VasService::getSystemThemePackages() const -> Async::Future<std::vector<SkinPackageInfo>> {
    if (auto* b = backend())
        return b->getSystemThemePackages();
    return noBackendFuture<std::vector<SkinPackageInfo>>();
}

auto VasService::getTemplateThemes() const -> Async::Future<std::vector<SkinThemeInfo>> {
    if (auto* b = backend())
        return b->getTemplateThemes();
    return noBackendFuture<std::vector<SkinThemeInfo>>();
}

auto VasService::setTheme(std::string themeId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setTheme(std::move(themeId));
    return noBackendFuture<void>();
}

auto VasService::previewTheme(std::string themeId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->previewTheme(std::move(themeId));
    return noBackendFuture<void>();
}

auto VasService::setCustomPrimaryColor(std::string themeId, std::string primaryColor) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setCustomPrimaryColor(std::move(themeId), std::move(primaryColor));
    return noBackendFuture<void>();
}

auto VasService::getThemeFromImage(std::string imagePath) const -> Async::Future<SkinThemeInfo> {
    if (auto* b = backend())
        return b->getThemeFromImage(std::move(imagePath));
    return noBackendFuture<SkinThemeInfo>();
}

auto VasService::getRecommendAioColors(std::string baseColor, const std::int32_t count) const
        -> Async::Future<std::vector<std::string>> {
    if (auto* b = backend())
        return b->getRecommendAioColors(std::move(baseColor), count);
    return noBackendFuture<std::vector<std::string>>();
}

auto VasService::getRecommendBubbleColors(std::string baseColor, const std::int32_t count) const
        -> Async::Future<std::vector<std::string>> {
    if (auto* b = backend())
        return b->getRecommendBubbleColors(std::move(baseColor), count);
    return noBackendFuture<std::vector<std::string>>();
}

auto VasService::getGroupUpgradeQuotas(const bool forceRefresh) const -> Async::Future<GroupUpgradeQuotaInfo> {
    if (auto* b = backend())
        return b->getGroupUpgradeQuotas(forceRefresh);
    return noBackendFuture<GroupUpgradeQuotaInfo>();
}

auto VasService::refreshGroupUpgradeQuotas() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->refreshGroupUpgradeQuotas();
    return noBackendFuture<void>();
}

auto VasService::upgradeGroup(const std::int64_t groupId, const std::int32_t levelType) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->upgradeGroup(groupId, levelType);
    return noBackendFuture<void>();
}

auto VasService::getGroupSkinInfo(const std::int64_t groupId) const -> Async::Future<GroupSkinInfo> {
    if (auto* b = backend())
        return b->getGroupSkinInfo(groupId);
    return noBackendFuture<GroupSkinInfo>();
}

auto SystemService::getVersionInfo() const -> VersionInfo {
    if (const auto* b = backend())
        return b->getVersionInfo();
    const auto env = Host::environment();
    return VersionInfo{
            .appName         = "CloverNT",
            .appVersion      = CLOVERNT_VERSION_FULL,
            .protocolVersion = env.qqVersion,
            .runtimeMode     = env.mode,
            .qqVersion       = env.qqVersion,
            .buildId         = env.buildId,
    };
}

auto SystemService::getStatus() const -> RuntimeStatusInfo {
    if (const auto* b = backend())
        return b->getStatus();
    const auto env = Host::environment();
    return RuntimeStatusInfo{
            .online = false,
            .good   = false,
            .mode   = env.mode,
            .phase  = Host::phase(),
    };
}

auto SystemService::getDeviceInfo() const -> DeviceInfo {
    if (const auto* b = backend())
        return b->getDeviceInfo();
    const auto env = Host::environment();
    return DeviceInfo{
            .platform      = env.platform,
            .arch          = env.arch,
            .deviceName    = "CloverNT",
            .osVersion     = {},
            .kernelVersion = env.qqVersion,
    };
}

bool SystemService::canSendImage() const noexcept {
    return client().isReady();
}

bool SystemService::canSendRecord() const noexcept {
    return client().isReady();
}

auto SystemService::getServerTimeMs() const -> Async::Future<std::int64_t> {
    if (auto* b = backend())
        return b->getServerTimeMs();
    return noBackendFuture<std::int64_t>();
}

auto SystemService::getMsfStatus() const -> Async::Future<std::int32_t> {
    if (auto* b = backend())
        return b->getMsfStatus();
    return noBackendFuture<std::int32_t>();
}

auto SystemService::computeFileMd5(std::string filePath) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->computeFileMd5(std::move(filePath));
    return noBackendFuture<std::string>();
}

auto SystemService::computeFileSha1(std::string filePath) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->computeFileSha1(std::move(filePath));
    return noBackendFuture<std::string>();
}

auto SystemService::trimWorkingSet() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->trimWorkingSet();
    return noBackendFuture<void>();
}

auto SystemService::callOidb(const std::uint32_t       cmd,
                             const std::uint32_t       serviceType,
                             std::vector<std::uint8_t> body,
                             const std::uint32_t       timeoutMs) const -> Async::Future<std::vector<std::uint8_t>> {
    if (auto* b = backend())
        return b->callOidb(cmd, serviceType, std::move(body), timeoutMs);
    return noBackendFuture<std::vector<std::uint8_t>>();
}

auto SystemService::sendMsfRequest(std::string               command,
                                   std::vector<std::uint8_t> body,
                                   const std::uint32_t timeoutMs) const -> Async::Future<std::vector<std::uint8_t>> {
    if (auto* b = backend())
        return b->sendMsfRequest(std::move(command), std::move(body), timeoutMs);
    return noBackendFuture<std::vector<std::uint8_t>>();
}

} // namespace CloverNT::Nt
