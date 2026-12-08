#pragma once
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API CollectionService {
public:
    [[nodiscard]] auto getList(std::int32_t category = 0, std::int32_t count = 50) const
            -> Async::Future<std::vector<CollectionItemSummary>>;
    [[nodiscard]] auto createTextCollection(std::string text) const -> Async::Future<std::string>;
    [[nodiscard]] auto deleteCollections(std::vector<std::string> cidList) const -> Async::Future<void>;
    [[nodiscard]] auto searchCollections(std::string keyword) const
            -> Async::Future<std::vector<CollectionItemSummary>>;
};

class CloverNT_API AlbumService {
public:
    [[nodiscard]] auto getGroupAlbums(std::int64_t groupId) const -> Async::Future<std::vector<GroupAlbumInfo>>;
    [[nodiscard]] auto createGroupAlbum(std::int64_t groupId, std::string name, std::string desc = {}) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto deleteGroupAlbum(std::int64_t groupId, std::string albumId) const -> Async::Future<void>;
    [[nodiscard]] auto getGroupAlbumMedias(std::int64_t groupId, std::string albumId) const
            -> Async::Future<std::vector<GroupAlbumMediaInfo>>;
    [[nodiscard]] auto quoteMessageToGroupAlbum(std::int64_t groupId, std::string albumId, std::string msgId) const
            -> Async::Future<void>;
};

class CloverNT_API FileAssistantService {
public:
    [[nodiscard]] auto getFiles(std::int32_t count = 50) const -> Async::Future<std::vector<FileAssistantItem>>;
    [[nodiscard]] auto downloadFiles(std::vector<std::string> fileIds) const -> Async::Future<void>;
    [[nodiscard]] auto deleteFiles(std::vector<std::string> fileIds) const -> Async::Future<void>;
    [[nodiscard]] auto cancelFileAction(std::string fileId) const -> Async::Future<void>;
    [[nodiscard]] auto saveFileAs(std::string fileId, std::string targetDir) const -> Async::Future<void>;
};

class CloverNT_API FlashTransferService {
public:
    [[nodiscard]] auto getFileSetList(std::int32_t sceneType = 0) const
            -> Async::Future<std::vector<FlashTransferFileSet>>;
    [[nodiscard]] auto getFileSetInfo(std::string fileSetId) const
            -> Async::Future<std::optional<FlashTransferFileSet>>;
    [[nodiscard]] auto getShareLink(std::string fileSetId) const -> Async::Future<std::string>;
    [[nodiscard]] auto startDownload(std::string fileSetId, std::int32_t sceneType = 11) const -> Async::Future<void>;
};

class CloverNT_API SettingService {
public:
    [[nodiscard]] auto getAutoLoginSwitch() const -> Async::Future<bool>;
    [[nodiscard]] auto setAutoLoginSwitch(bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto loadUnitedConfig(std::string group) const -> Async::Future<std::string>;
    [[nodiscard]] auto isUnitedConfigSwitchOn(std::string group) const -> Async::Future<bool>;
};

class CloverNT_API StorageCleanService {
public:
    [[nodiscard]] auto scanCache() const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto clearChatCache(std::vector<Peer> peers) const -> Async::Future<void>;
    [[nodiscard]] auto clearAllCache() const -> Async::Future<void>;
};

class CloverNT_API RobotService {
public:
    [[nodiscard]] auto getAllRobots() const -> Async::Future<std::vector<RobotFriendInfo>>;
    [[nodiscard]] auto getRobotFunctions(Peer peer, std::int64_t robotUin) const -> Async::Future<std::string>;
    [[nodiscard]] auto resetConversation(std::int64_t robotUin) const -> Async::Future<void>;
};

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
