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

class CloverNT_API FileService {
public:
    [[nodiscard]] auto uploadGroupFile(std::int64_t groupId,
                                       std::string  file,
                                       std::string  name           = {},
                                       std::string  parentFolderId = "/") const -> Async::Future<FileUploadResult>;
    [[nodiscard]] auto uploadPrivateFile(std::int64_t userUin, std::string file, std::string name = {}) const
            -> Async::Future<FileUploadResult>;

    [[nodiscard]] auto getGroupRootFiles(std::int64_t groupId) const -> Async::Future<GroupFileListResult>;
    [[nodiscard]] auto getGroupFolderFiles(std::int64_t groupId, std::string folderId) const
            -> Async::Future<GroupFileListResult>;
    [[nodiscard]] auto getGroupFileSpace(std::int64_t groupId) const -> Async::Future<GroupFileSpaceInfo>;
    [[nodiscard]] auto createGroupFolder(std::int64_t groupId,
                                         std::string  folderName,
                                         std::string  parentFolderId = "/") const -> Async::Future<std::string>;
    [[nodiscard]] auto deleteGroupFolder(std::int64_t groupId, std::string folderId) const -> Async::Future<void>;
    [[nodiscard]] auto renameGroupFolder(std::int64_t groupId, std::string folderId, std::string newName) const
            -> Async::Future<void>;
    [[nodiscard]] auto deleteGroupFile(std::int64_t groupId, std::string fileId, std::int32_t busId = 102) const
            -> Async::Future<void>;
    [[nodiscard]] auto renameGroupFile(std::int64_t groupId,
                                       std::string  fileId,
                                       std::string  parentFolderId,
                                       std::string  newName,
                                       std::int32_t busId = 102) const -> Async::Future<void>;
    [[nodiscard]] auto transGroupFile(std::int64_t groupId, std::string fileId) const -> Async::Future<void>;
    [[nodiscard]] auto moveGroupFile(std::int64_t groupId,
                                     std::string  fileId,
                                     std::string  srcFolderId,
                                     std::string  dstFolderId,
                                     std::int32_t busId = 102) const -> Async::Future<void>;

    [[nodiscard]] auto getGroupFileUrl(std::int64_t groupId, std::string fileId, std::int32_t busId = 102) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getPrivateFileUrl(std::int64_t userUin, std::string fileUuid, std::string fileHash = {}) const
            -> Async::Future<std::string>;

    [[nodiscard]] auto getImageInfo(std::string fileIdOrMd5) const -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto getImageUrl(std::string fileIdOrMd5, bool isGroup = true) const -> Async::Future<std::string>;
    [[nodiscard]] auto getRecordInfo(std::string fileId, std::string outFormat = "mp3") const
            -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto getVideoUrl(Peer peer, std::string msgId) const -> Async::Future<std::string>;
    [[nodiscard]] auto downloadUrl(std::string url, std::string destPath = {}) const -> Async::Future<std::string>;
    [[nodiscard]] auto cleanCache() const -> Async::Future<void>;
};

class CloverNT_API UserService {
public:
    [[nodiscard]] auto getProfile(std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<std::optional<UserProfile>>;
    [[nodiscard]] auto getProfileByUid(std::string uid, bool forceRefresh = false) const
            -> Async::Future<std::optional<UserProfile>>;
    [[nodiscard]] auto resolveUid(std::int64_t userUin) const -> Async::Future<std::string>;
    [[nodiscard]] auto resolveUin(std::string uid) const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto resolveUids(std::vector<std::int64_t> uins) const
            -> Async::Future<std::map<std::string, std::string>>;
    [[nodiscard]] auto resolveUins(std::vector<std::string> uids) const
            -> Async::Future<std::map<std::string, std::int64_t>>;
    [[nodiscard]] auto getCachedUin(std::string_view uid) const noexcept -> std::int64_t;
    [[nodiscard]] auto getCachedUid(std::int64_t userUin) const -> std::string;

    [[nodiscard]] auto setSelfProfile(ProfilePatch patch) const -> Async::Future<void>;
    [[nodiscard]] auto setSelfAvatar(std::string imageFile) const -> Async::Future<void>;
    [[nodiscard]] auto setOnlineStatus(OnlineStatusInfo status) const -> Async::Future<void>;

    [[nodiscard]] auto getAvatarUrl(std::int64_t userUin, std::int32_t size = 640) const -> std::string;
    [[nodiscard]] auto getGroupAvatarUrl(std::int64_t groupId, std::int32_t size = 640) const -> std::string;
};

class CloverNT_API OnlineStatusService {
public:
    [[nodiscard]] auto setStatus(OnlineStatusInfo status) const -> Async::Future<void>;
    [[nodiscard]] auto getSelfStatus() const -> Async::Future<UserStatusDetail>;
    [[nodiscard]] auto getUserStatus(std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<UserStatusDetail>;
    [[nodiscard]] auto getOnlineFriendStatuses() const -> Async::Future<std::vector<UserStatusDetail>>;
    [[nodiscard]] auto setLikeStatus(std::int64_t userUin, std::int32_t businessType = 1, bool like = true) const
            -> Async::Future<void>;
};

class CloverNT_API RecentService {
public:
    [[nodiscard]] auto getList(std::int32_t count = 100) const -> Async::Future<std::vector<RecentContactItem>>;
    [[nodiscard]] auto setPinned(Peer peer, bool pinned) const -> Async::Future<void>;
    [[nodiscard]] auto deleteRecentContact(Peer peer) const -> Async::Future<void>;
    [[nodiscard]] auto clearRecentContacts() const -> Async::Future<void>;
    [[nodiscard]] auto markRead(Peer peer) const -> Async::Future<void>;
    [[nodiscard]] auto getUnreadCount() const -> Async::Future<std::int64_t>;
};

class CloverNT_API AvatarService {
public:
    [[nodiscard]] auto getUserAvatarPath(std::int64_t userUin, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto forceDownloadUserAvatar(std::int64_t userUin, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getGroupAvatarPath(std::int64_t groupId, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto forceDownloadGroupAvatar(std::int64_t groupId, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getUserAvatarUrl(std::int64_t userUin, std::int32_t size = 640) const -> std::string;
    [[nodiscard]] auto getGroupAvatarUrl(std::int64_t groupId, std::int32_t size = 640) const -> std::string;
};

class CloverNT_API EmojiService {
public:
    [[nodiscard]] auto getFavEmojis(std::int32_t count = 100) const -> Async::Future<std::vector<CustomFaceInfo>>;
    [[nodiscard]] auto addFavEmoji(std::string imageFile) const -> Async::Future<void>;
    [[nodiscard]] auto deleteFavEmojis(std::vector<std::string> resIds) const -> Async::Future<void>;
    [[nodiscard]] auto fetchSysEmojis() const -> Async::Future<std::vector<BaseEmojiInfo>>;
    [[nodiscard]] auto downloadBaseEmoji(std::string emojiId) const -> Async::Future<std::string>;
    [[nodiscard]] auto fetchMarketFaceInfo(std::string  emojiId,
                                           std::string  key            = {},
                                           std::int32_t emojiPackageId = 0) const -> Async::Future<MarketFaceDetail>;
    [[nodiscard]] auto ocrImage(std::string imageFile) const -> Async::Future<OcrResult>;
    [[nodiscard]] auto joinDragonEmoji(Peer peer, std::string msgId, std::int32_t emojiId) const -> Async::Future<void>;
};

class CloverNT_API SearchService {
public:
    [[nodiscard]] auto searchStranger(std::string keyword) const -> Async::Future<std::vector<SearchUserResult>>;
    [[nodiscard]] auto searchGroup(std::string keyword) const -> Async::Future<std::vector<SearchGroupResult>>;
    [[nodiscard]] auto searchLocalInfo(std::string keyword, std::int32_t searchType = 0) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto clearSearchHistory() const -> Async::Future<void>;
};

} // namespace CloverNT::Nt
