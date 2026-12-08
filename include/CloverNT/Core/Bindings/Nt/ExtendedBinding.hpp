#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtSearchApi : public Alka::Trackable {
public:
    NtSearchApi() = default;

    [[nodiscard]] auto searchStranger(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchUserResult>>;
    [[nodiscard]] auto searchGroup(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchGroupResult>>;
    [[nodiscard]] auto searchLocalInfo(std::string keyword, std::optional<std::int32_t> searchType) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto clearSearchHistory() const -> Alka::Promise<>;
};

class NtCollectionApi : public Alka::Trackable {
public:
    NtCollectionApi() = default;

    [[nodiscard]] auto getList(std::optional<std::int32_t> category, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::CollectionItemSummary>>;
    [[nodiscard]] auto createTextCollection(std::string text) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto deleteCollections(std::vector<std::string> cidList) const -> Alka::Promise<>;
    [[nodiscard]] auto searchCollections(std::string keyword) const
            -> Alka::Promise<std::vector<Nt::CollectionItemSummary>>;
};

class NtAlbumApi : public Alka::Trackable {
public:
    NtAlbumApi() = default;

    [[nodiscard]] auto getGroupAlbums(UinParam groupId) const -> Alka::Promise<std::vector<Nt::GroupAlbumInfo>>;
    [[nodiscard]] auto createGroupAlbum(UinParam groupId, std::string name, std::optional<std::string> desc) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto deleteGroupAlbum(UinParam groupId, std::string albumId) const -> Alka::Promise<>;
    [[nodiscard]] auto getGroupAlbumMedias(UinParam groupId, std::string albumId) const
            -> Alka::Promise<std::vector<Nt::GroupAlbumMediaInfo>>;
    [[nodiscard]] auto quoteMessageToGroupAlbum(UinParam groupId, std::string albumId, std::string msgId) const
            -> Alka::Promise<>;
};

class NtFileAssistantApi : public Alka::Trackable {
public:
    NtFileAssistantApi() = default;

    [[nodiscard]] auto getFiles(std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::FileAssistantItem>>;
    [[nodiscard]] auto downloadFiles(std::vector<std::string> fileIds) const -> Alka::Promise<>;
    [[nodiscard]] auto deleteFiles(std::vector<std::string> fileIds) const -> Alka::Promise<>;
    [[nodiscard]] auto cancelFileAction(std::string fileId) const -> Alka::Promise<>;
    [[nodiscard]] auto saveFileAs(std::string fileId, std::string targetDir) const -> Alka::Promise<>;
};

class NtFlashTransferApi : public Alka::Trackable {
public:
    NtFlashTransferApi() = default;

    [[nodiscard]] auto getFileSetList(std::optional<std::int32_t> sceneType) const
            -> Alka::Promise<std::vector<Nt::FlashTransferFileSet>>;
    [[nodiscard]] auto getFileSetInfo(std::string fileSetId) const
            -> Alka::Promise<std::optional<Nt::FlashTransferFileSet>>;
    [[nodiscard]] auto getShareLink(std::string fileSetId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto startDownload(std::string fileSetId, std::optional<std::int32_t> sceneType) const
            -> Alka::Promise<>;
};

class NtSettingApi : public Alka::Trackable {
public:
    NtSettingApi() = default;

    [[nodiscard]] auto getAutoLoginSwitch() const -> Alka::Promise<bool>;
    [[nodiscard]] auto setAutoLoginSwitch(bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto loadUnitedConfig(std::string group) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto isUnitedConfigSwitchOn(std::string group) const -> Alka::Promise<bool>;
};

class NtStorageApi : public Alka::Trackable {
public:
    NtStorageApi() = default;

    [[nodiscard]] auto scanCache() const -> Alka::Promise<std::int64_t>;
    [[nodiscard]] auto clearChatCache(std::vector<Nt::Peer> peers) const -> Alka::Promise<>;
    [[nodiscard]] auto clearAllCache() const -> Alka::Promise<>;
};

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

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtSearchApi>
    : Class<CloverNT::Core::Modules::bridge::NtSearchApi, "NtSearchApi"> {
    using S                       = CloverNT::Core::Modules::bridge::NtSearchApi;
    static constexpr auto doc     = "QQNT stranger, group, and local chat search service.";
    static constexpr auto members = Alka::members(Alka::method<&S::searchStranger>(arg("keyword")),
                                                  Alka::method<&S::searchGroup>(arg("keyword")),
                                                  Alka::method<&S::searchLocalInfo>(arg("keyword"), arg("searchType")),
                                                  Alka::method<&S::clearSearchHistory>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtCollectionApi>
    : Class<CloverNT::Core::Modules::bridge::NtCollectionApi, "NtCollectionApi"> {
    using C                       = CloverNT::Core::Modules::bridge::NtCollectionApi;
    static constexpr auto doc     = "QQNT Collection (Weiyun favorites) service.";
    static constexpr auto members = Alka::members(Alka::method<&C::getList>(arg("category"), arg("count")),
                                                  Alka::method<&C::createTextCollection>(arg("text")),
                                                  Alka::method<&C::deleteCollections>(arg("cidList")),
                                                  Alka::method<&C::searchCollections>(arg("keyword")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtAlbumApi>
    : Class<CloverNT::Core::Modules::bridge::NtAlbumApi, "NtAlbumApi"> {
    using A                   = CloverNT::Core::Modules::bridge::NtAlbumApi;
    static constexpr auto doc = "QQNT Group photo album service.";
    static constexpr auto members =
            Alka::members(Alka::method<&A::getGroupAlbums>(arg("groupId")),
                          Alka::method<&A::createGroupAlbum>(arg("groupId"), arg("name"), arg("desc")),
                          Alka::method<&A::deleteGroupAlbum>(arg("groupId"), arg("albumId")),
                          Alka::method<&A::getGroupAlbumMedias>(arg("groupId"), arg("albumId")),
                          Alka::method<&A::quoteMessageToGroupAlbum>(arg("groupId"), arg("albumId"), arg("msgId")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtFileAssistantApi>
    : Class<CloverNT::Core::Modules::bridge::NtFileAssistantApi, "NtFileAssistantApi"> {
    using F                       = CloverNT::Core::Modules::bridge::NtFileAssistantApi;
    static constexpr auto doc     = "QQNT File Assistant service.";
    static constexpr auto members = Alka::members(Alka::method<&F::getFiles>(arg("count")),
                                                  Alka::method<&F::downloadFiles>(arg("fileIds")),
                                                  Alka::method<&F::deleteFiles>(arg("fileIds")),
                                                  Alka::method<&F::cancelFileAction>(arg("fileId")),
                                                  Alka::method<&F::saveFileAs>(arg("fileId"), arg("targetDir")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtFlashTransferApi>
    : Class<CloverNT::Core::Modules::bridge::NtFlashTransferApi, "NtFlashTransferApi"> {
    using F                       = CloverNT::Core::Modules::bridge::NtFlashTransferApi;
    static constexpr auto doc     = "QQNT FlashTransfer large-file set service.";
    static constexpr auto members = Alka::members(Alka::method<&F::getFileSetList>(arg("sceneType")),
                                                  Alka::method<&F::getFileSetInfo>(arg("fileSetId")),
                                                  Alka::method<&F::getShareLink>(arg("fileSetId")),
                                                  Alka::method<&F::startDownload>(arg("fileSetId"), arg("sceneType")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtSettingApi>
    : Class<CloverNT::Core::Modules::bridge::NtSettingApi, "NtSettingApi"> {
    using S                       = CloverNT::Core::Modules::bridge::NtSettingApi;
    static constexpr auto doc     = "QQNT Setting and UnitedConfig service.";
    static constexpr auto members = Alka::members(Alka::method<&S::getAutoLoginSwitch>(),
                                                  Alka::method<&S::setAutoLoginSwitch>(arg("enable")),
                                                  Alka::method<&S::loadUnitedConfig>(arg("group")),
                                                  Alka::method<&S::isUnitedConfigSwitchOn>(arg("group")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtStorageApi>
    : Class<CloverNT::Core::Modules::bridge::NtStorageApi, "NtStorageApi"> {
    using S                       = CloverNT::Core::Modules::bridge::NtStorageApi;
    static constexpr auto doc     = "QQNT StorageClean cache inspection and cleanup service.";
    static constexpr auto members = Alka::members(Alka::method<&S::scanCache>(),
                                                  Alka::method<&S::clearChatCache>(arg("peers")),
                                                  Alka::method<&S::clearAllCache>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtRobotApi>
    : Class<CloverNT::Core::Modules::bridge::NtRobotApi, "NtRobotApi"> {
    using R                       = CloverNT::Core::Modules::bridge::NtRobotApi;
    static constexpr auto doc     = "QQNT Robot / QQ Bot friend and command service.";
    static constexpr auto members = Alka::members(Alka::method<&R::getAllRobots>(),
                                                  Alka::method<&R::getRobotFunctions>(arg("peer"), arg("robotUin")),
                                                  Alka::method<&R::resetConversation>(arg("robotUin")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtGuildApi>
    : Class<CloverNT::Core::Modules::bridge::NtGuildApi, "NtGuildApi"> {
    using G = CloverNT::Core::Modules::bridge::NtGuildApi;
    static constexpr auto doc =
            "QQNT Guild (GPro QQ Channels) profile, guild list, channel list, and avatar pendant service.";
    static constexpr auto members = Alka::members(Alka::method<&G::getSelfProfile>(),
                                                  Alka::method<&G::getGuildList>(arg("forceRefresh")),
                                                  Alka::method<&G::getChannelList>(arg("guildId"), arg("forceRefresh")),
                                                  Alka::method<&G::getUserAvatarPendantUrl>(arg("tinyId")),
                                                  Alka::method<&G::getBatchUserAvatarPendantUrls>(arg("tinyIds")),
                                                  Alka::method<&G::getFullAvatarPendantUrl>(arg("avatarPendant")));
};
