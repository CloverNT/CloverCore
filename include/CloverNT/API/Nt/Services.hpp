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

class CloverNT_API AuthService {
public:
    [[nodiscard]] auto getSelfInfo() const -> Async::Future<AccountInfo>;
    [[nodiscard]] auto getLoginState() const -> Async::Future<LoginStateInfo>;
    [[nodiscard]] bool isOnline() const noexcept;

    [[nodiscard]] auto fetchQrCode() const -> Async::Future<QrCodeInfo>;
    [[nodiscard]] auto startQrPolling() const -> Async::Future<void>;
    [[nodiscard]] auto abortQrPolling() const -> Async::Future<void>;
    [[nodiscard]] auto cancelQrLogin() const -> Async::Future<void>;
    [[nodiscard]] auto loginWithPassword(std::int64_t uin, std::string passwordMd5Hex) const -> Async::Future<void>;
    [[nodiscard]] auto quickLogin(std::int64_t uin) const -> Async::Future<void>;
    [[nodiscard]] auto getQuickLoginList() const -> Async::Future<std::vector<QuickLoginAccount>>;
    [[nodiscard]] auto deleteLoginAccount(std::int64_t uin) const -> Async::Future<void>;
    [[nodiscard]] auto resetLoginInfo() const -> Async::Future<void>;
    [[nodiscard]] auto submitSmsCode(std::string code) const -> Async::Future<void>;
    [[nodiscard]] auto getMachineGuid() const -> Async::Future<std::string>;
    [[nodiscard]] auto setAutoLogin(bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto logout() const -> Async::Future<void>;

    [[nodiscard]] auto getClientKey() const -> Async::Future<ClientKeyInfo>;
    [[nodiscard]] auto getWebCredentials(std::string domain = "qun.qq.com") const -> Async::Future<WebCredentials>;
    [[nodiscard]] auto getCookies(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getCsrfToken(std::string domain = "qun.qq.com") const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto getSkey() const -> Async::Future<std::string>;
    [[nodiscard]] auto getPskey(std::string domain) const -> Async::Future<std::string>;
};

class CloverNT_API TicketService {
public:
    [[nodiscard]] auto forceFetchClientKey() const -> Async::Future<ClientKeyInfo>;
    [[nodiscard]] auto getPskey(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getPskeys(std::vector<std::string> domains) const
            -> Async::Future<std::map<std::string, std::string>>;
    [[nodiscard]] auto getPt4Token(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getOpenId(std::int64_t appId, std::string appIdToken = {}) const -> Async::Future<std::string>;
    [[nodiscard]] auto getThirdPartySig(std::int32_t sigType, std::int64_t appId) const -> Async::Future<std::string>;
    [[nodiscard]] auto getWebCredentials(std::string domain = "qun.qq.com") const -> Async::Future<WebCredentials>;
    [[nodiscard]] auto getCookies(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getCsrfToken(std::string domain = "qun.qq.com") const -> Async::Future<std::int64_t>;
};

class CloverNT_API MsgService {
public:
    [[nodiscard]] auto sendMessage(Peer peer, SendableMessage content) const -> Async::Future<SendMessageResult>;
    [[nodiscard]] auto sendPrivateMessage(std::int64_t userUin, SendableMessage content) const
            -> Async::Future<SendMessageResult>;
    [[nodiscard]] auto sendGroupMessage(std::int64_t groupId, SendableMessage content) const
            -> Async::Future<SendMessageResult>;
    [[nodiscard]] auto sendTempMessage(std::int64_t groupId, std::int64_t userUin, SendableMessage content) const
            -> Async::Future<SendMessageResult>;
    [[nodiscard]] auto prepareTempChat(std::int64_t groupId, std::int64_t userUin, std::string peerNickname = {}) const
            -> Async::Future<void>;

    [[nodiscard]] auto recallMessage(Peer peer, std::string msgId) const -> Async::Future<void>;
    [[nodiscard]] auto recallMessageById(std::int32_t messageId) const -> Async::Future<void>;
    [[nodiscard]] auto recallMessageByRawId(std::string msgId) const -> Async::Future<void>;
    [[nodiscard]] auto deleteMessages(Peer peer, std::vector<std::string> msgIds) const -> Async::Future<void>;

    [[nodiscard]] auto getMessage(Peer peer, std::string msgId) const -> Async::Future<std::optional<MessageRecord>>;
    [[nodiscard]] auto getMessageById(std::int32_t messageId) const -> Async::Future<std::optional<MessageRecord>>;
    [[nodiscard]] auto getMessageByRawId(std::string msgId) const -> Async::Future<std::optional<MessageRecord>>;
    [[nodiscard]] auto getSingleMessageBySeq(Peer peer, std::int64_t msgSeq) const
            -> Async::Future<std::optional<MessageRecord>>;
    [[nodiscard]] auto getHistoryMessages(Peer peer, std::string anchorMsgId = {}, std::int32_t count = 20) const
            -> Async::Future<std::vector<MessageRecord>>;
    [[nodiscard]] auto
    getGroupHistoryMessages(std::int64_t groupId, std::int64_t startMsgSeq = 0, std::int32_t count = 20) const
            -> Async::Future<std::vector<MessageRecord>>;
    [[nodiscard]] auto
    getFriendHistoryMessages(std::int64_t userUin, std::string anchorMsgId = {}, std::int32_t count = 20) const
            -> Async::Future<std::vector<MessageRecord>>;
    [[nodiscard]] auto getMessagesBySeqAndCount(Peer         peer,
                                                std::int64_t startMsgSeq,
                                                std::int32_t count          = 20,
                                                bool         queryDown      = true,
                                                bool         includeDeleted = false) const
            -> Async::Future<std::vector<MessageRecord>>;
    [[nodiscard]] auto queryPicOrVideoMessages(Peer peer, std::string anchorMsgId = {}, std::int32_t count = 20) const
            -> Async::Future<std::vector<MessageRecord>>;
    [[nodiscard]] auto queryFileMessages(Peer peer, std::string anchorMsgId = {}, std::int32_t count = 20) const
            -> Async::Future<std::vector<MessageRecord>>;
    [[nodiscard]] auto queryFirstMsgSeq(Peer peer, std::int64_t timestampSec) const -> Async::Future<std::int64_t>;

    [[nodiscard]] auto setDraft(Peer peer, SendableMessage content) const -> Async::Future<void>;
    [[nodiscard]] auto getDraft(Peer peer) const -> Async::Future<std::string>;
    [[nodiscard]] auto deleteDraft(Peer peer) const -> Async::Future<void>;

    [[nodiscard]] auto forwardMessage(Peer srcPeer, Peer dstPeer, std::vector<std::string> msgIds) const
            -> Async::Future<void>;
    [[nodiscard]] auto forwardMessageWithComment(Peer                     srcPeer,
                                                 Peer                     dstPeer,
                                                 std::vector<std::string> msgIds,
                                                 SendableMessage          comment) const -> Async::Future<void>;
    [[nodiscard]] auto sendForwardNodes(Peer                     peer,
                                        std::vector<ForwardNode> nodes,
                                        std::string              prompt  = {},
                                        std::string              summary = {},
                                        std::string              source = {}) const -> Async::Future<SendMessageResult>;
    [[nodiscard]] auto sendGroupForwardMessage(std::int64_t             groupId,
                                               std::vector<ForwardNode> nodes,
                                               std::string              prompt  = {},
                                               std::string              summary = {},
                                               std::string source = {}) const -> Async::Future<SendMessageResult>;
    [[nodiscard]] auto sendPrivateForwardMessage(std::int64_t             userUin,
                                                 std::vector<ForwardNode> nodes,
                                                 std::string              prompt  = {},
                                                 std::string              summary = {},
                                                 std::string source = {}) const -> Async::Future<SendMessageResult>;
    [[nodiscard]] auto getForwardMessages(std::string resId) const -> Async::Future<std::vector<ForwardMessageItem>>;
    [[nodiscard]] auto fetchLongMsg(Peer peer, std::string msgId) const -> Async::Future<void>;
    [[nodiscard]] auto addLocalRecordMessage(Peer peer, SendableMessage content) const -> Async::Future<void>;

    [[nodiscard]] auto setEmojiLike(Peer peer, std::string msgId, std::string emojiId, bool set = true) const
            -> Async::Future<void>;
    [[nodiscard]] auto setEmojiLikeById(std::int32_t messageId, std::string emojiId, bool set = true) const
            -> Async::Future<void>;
    [[nodiscard]] auto
    getEmojiLikesList(Peer peer, std::int64_t msgSeq, std::string emojiId, std::int32_t count = 50) const
            -> Async::Future<std::vector<EmojiLikeUserInfo>>;

    [[nodiscard]] auto markPeerRead(Peer peer) const -> Async::Future<void>;
    [[nodiscard]] auto markAllRead() const -> Async::Future<void>;

    [[nodiscard]] auto sendFriendPoke(std::int64_t userUin) const -> Async::Future<void>;
    [[nodiscard]] auto sendGroupPoke(std::int64_t groupId, std::int64_t targetUin) const -> Async::Future<void>;
    [[nodiscard]] auto recallPoke(Peer peer, std::string msgId) const -> Async::Future<void>;
    [[nodiscard]] auto sendTypingStatus(std::int64_t userUin, bool typing = true) const -> Async::Future<void>;
    [[nodiscard]] auto translateVoiceToText(Peer peer, std::string msgId) const -> Async::Future<std::string>;
    [[nodiscard]] auto fetchUrlInfo(std::vector<std::string> urls) const -> Async::Future<std::vector<UrlPreviewInfo>>;
};

class CloverNT_API RichMediaService {
public:
    [[nodiscard]] auto downloadMessageMedia(Peer         peer,
                                            std::string  msgId,
                                            std::string  elementId    = {},
                                            std::int32_t downloadType = 1,
                                            std::int32_t thumbSize    = 0,
                                            std::string  savePath     = {}) const -> Async::Future<std::string>;
    [[nodiscard]] auto downloadMediaByToken(std::string token, std::string savePath = {}) const
            -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto uploadFileWithoutMsg(Peer peer, std::string filePath, std::int32_t bizType = 0) const
            -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto getVideoPlayUrl(Peer peer, std::string msgId, std::string elementId = {}) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto downloadGroupFile(std::int64_t groupId,
                                         std::string  fileId,
                                         std::int32_t busId    = 102,
                                         std::string  savePath = {}) const -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto downloadPrivateFile(std::int64_t userUin,
                                           std::string  fileUuid,
                                           std::string  fileName = {},
                                           std::int64_t fileSize = 0,
                                           std::string  savePath = {}) const -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto renameGroupFile(std::int64_t groupId,
                                       std::string  fileId,
                                       std::string  parentFolderId,
                                       std::string  newFileName,
                                       std::int32_t busId = 102) const -> Async::Future<void>;
    [[nodiscard]] auto transGroupFile(std::int64_t groupId, std::string fileId) const -> Async::Future<void>;
    [[nodiscard]] auto getGroupFileInfo(std::int64_t groupId, std::string fileId) const
            -> Async::Future<std::optional<GroupFileInfo>>;
    [[nodiscard]] auto searchGroupFiles(std::vector<std::int64_t> groupIds,
                                        std::string               keyword,
                                        std::int32_t count = 50) const -> Async::Future<std::vector<GroupFileInfo>>;
    [[nodiscard]] auto cancelTransferTask(Peer peer, std::vector<std::string> fileModelIds) const
            -> Async::Future<void>;
    [[nodiscard]] auto translateImage(std::string imageFile, std::string targetLang = "zh") const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getTempDir(std::string kind = "pic") const -> Async::Future<std::string>;
};

class CloverNT_API GroupService {
public:
    [[nodiscard]] auto getList(bool forceRefresh = false) const -> Async::Future<std::vector<GroupInfo>>;
    [[nodiscard]] auto getInfo(std::int64_t groupId, bool forceRefresh = false) const
            -> Async::Future<std::optional<GroupInfo>>;
    [[nodiscard]] auto getMemberList(std::int64_t groupId, bool forceRefresh = false) const
            -> Async::Future<std::vector<GroupMemberInfo>>;
    [[nodiscard]] auto getMemberInfo(std::int64_t groupId, std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<std::optional<GroupMemberInfo>>;
    [[nodiscard]] auto searchMembers(std::int64_t groupId, std::string keyword) const
            -> Async::Future<std::vector<GroupMemberInfo>>;
    [[nodiscard]] auto getShutUpMemberList(std::int64_t groupId) const -> Async::Future<std::vector<GroupMemberInfo>>;
    [[nodiscard]] auto getRemainAtAllCount(std::int64_t groupId) const -> Async::Future<GroupAtAllRemainInfo>;

    [[nodiscard]] auto
    kickMember(std::int64_t groupId, std::int64_t userUin, bool rejectAddAgain = false, std::string reason = {}) const
            -> Async::Future<void>;
    [[nodiscard]] auto muteMember(std::int64_t groupId, std::int64_t userUin, std::int32_t durationSeconds) const
            -> Async::Future<void>;
    [[nodiscard]] auto muteAll(std::int64_t groupId, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto setAdmin(std::int64_t groupId, std::int64_t userUin, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto transferGroup(std::int64_t groupId, std::int64_t targetUin) const -> Async::Future<void>;
    [[nodiscard]] auto setCard(std::int64_t groupId, std::int64_t userUin, std::string card) const
            -> Async::Future<void>;
    [[nodiscard]] auto setSpecialTitle(std::int64_t groupId,
                                       std::int64_t userUin,
                                       std::string  specialTitle,
                                       std::int64_t durationSeconds = -1) const -> Async::Future<void>;
    [[nodiscard]] auto setIdentityTitleInfo(std::int64_t groupId,
                                            std::int64_t userUin,
                                            std::int32_t titleId,
                                            std::string  titleText = {}) const -> Async::Future<void>;
    [[nodiscard]] auto setName(std::int64_t groupId, std::string groupName) const -> Async::Future<void>;
    [[nodiscard]] auto setRemark(std::int64_t groupId, std::string remark) const -> Async::Future<void>;
    [[nodiscard]] auto setMsgMask(std::int64_t groupId, std::int32_t maskType) const -> Async::Future<void>;
    [[nodiscard]] auto setTop(std::int64_t groupId, bool isTop) const -> Async::Future<void>;
    [[nodiscard]] auto setAvatar(std::int64_t groupId, std::string imageFile) const -> Async::Future<void>;
    [[nodiscard]] auto quit(std::int64_t groupId) const -> Async::Future<void>;
    [[nodiscard]] auto dismiss(std::int64_t groupId) const -> Async::Future<void>;

    [[nodiscard]] auto getAnnouncements(std::int64_t groupId) const
            -> Async::Future<std::vector<GroupAnnouncementInfo>>;
    [[nodiscard]] auto
    sendAnnouncement(std::int64_t groupId, std::string content, std::string imageFile = {}, bool pinned = false) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto deleteAnnouncement(std::int64_t groupId, std::string noticeId) const -> Async::Future<void>;

    [[nodiscard]] auto getEssenceMessages(std::int64_t groupId) const
            -> Async::Future<std::vector<GroupEssenceMessage>>;
    [[nodiscard]] auto addEssenceMessage(std::int64_t groupId, std::int32_t messageId) const -> Async::Future<void>;
    [[nodiscard]] auto removeEssenceMessage(std::int64_t groupId, std::int32_t messageId) const -> Async::Future<void>;

    [[nodiscard]] auto getHonorInfo(std::int64_t groupId, std::string type = "all") const
            -> Async::Future<GroupHonorInfo>;
    [[nodiscard]] auto signIn(std::int64_t groupId) const -> Async::Future<void>;
    [[nodiscard]] auto requestJoinGroup(std::int64_t groupId, std::string comment = {}) const -> Async::Future<void>;
    [[nodiscard]] auto getShareCardArkJson(std::int64_t groupId) const -> Async::Future<std::string>;

    [[nodiscard]] auto getPendingRequests() const -> Async::Future<std::vector<GroupRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::string reason = {}) const
            -> Async::Future<void>;
};

class CloverNT_API FriendService {
public:
    [[nodiscard]] auto getList(bool forceRefresh = false) const -> Async::Future<std::vector<FriendInfo>>;
    [[nodiscard]] auto getCategories() const -> Async::Future<std::vector<FriendCategoryInfo>>;
    [[nodiscard]] auto getByUin(std::int64_t userUin) const -> Async::Future<std::optional<FriendInfo>>;
    [[nodiscard]] auto isBuddy(std::int64_t userUin) const -> Async::Future<bool>;

    [[nodiscard]] auto setRemark(std::int64_t userUin, std::string remark) const -> Async::Future<void>;
    [[nodiscard]] auto setCategory(std::int64_t userUin, std::int32_t categoryId) const -> Async::Future<void>;
    [[nodiscard]] auto addCategory(std::string name) const -> Async::Future<void>;
    [[nodiscard]] auto renameCategory(std::int32_t categoryId, std::string newName) const -> Async::Future<void>;
    [[nodiscard]] auto deleteCategory(std::int32_t categoryId) const -> Async::Future<void>;
    [[nodiscard]] auto setTop(std::int64_t userUin, bool isTop) const -> Async::Future<void>;
    [[nodiscard]] auto setSpecialCare(std::int64_t userUin, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto setMsgNotify(std::int64_t userUin, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto deleteFriend(std::int64_t userUin, bool block = false) const -> Async::Future<void>;
    [[nodiscard]] auto sendLike(std::int64_t userUin, std::int32_t times = 1) const -> Async::Future<void>;
    [[nodiscard]] auto sendPoke(std::int64_t userUin) const -> Async::Future<void>;

    [[nodiscard]] auto isBlacklisted(std::int64_t userUin) const -> Async::Future<bool>;
    [[nodiscard]] auto setBlock(std::int64_t userUin, bool block) const -> Async::Future<void>;

    [[nodiscard]] auto requestAddFriend(std::int64_t userUin,
                                        std::string  message    = {},
                                        std::string  remark     = {},
                                        std::int32_t categoryId = 0) const -> Async::Future<void>;
    [[nodiscard]] auto getPendingRequests() const -> Async::Future<std::vector<FriendRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::string remark = {}) const
            -> Async::Future<void>;
    [[nodiscard]] auto getDoubtPendingRequests(std::int32_t count = 50) const
            -> Async::Future<std::vector<FriendRequestInfo>>;
    [[nodiscard]] auto approveDoubtRequest(std::string flagOrUid, std::string remark = {}) const -> Async::Future<void>;
    [[nodiscard]] auto deleteDoubtRequest(std::string flagOrUid) const -> Async::Future<void>;
    [[nodiscard]] auto getShareCardArkJson(std::int64_t userUin) const -> Async::Future<std::string>;
};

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
};

class CloverNT_API SystemService {
public:
    [[nodiscard]] auto getVersionInfo() const -> VersionInfo;
    [[nodiscard]] auto getStatus() const -> RuntimeStatusInfo;
    [[nodiscard]] auto getDeviceInfo() const -> DeviceInfo;

    [[nodiscard]] bool canSendImage() const noexcept;
    [[nodiscard]] bool canSendRecord() const noexcept;

    [[nodiscard]] auto getServerTimeMs() const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto getMsfStatus() const -> Async::Future<std::int32_t>;
    [[nodiscard]] auto computeFileMd5(std::string filePath) const -> Async::Future<std::string>;
    [[nodiscard]] auto computeFileSha1(std::string filePath) const -> Async::Future<std::string>;
    [[nodiscard]] auto trimWorkingSet() const -> Async::Future<void>;

    [[nodiscard]] auto callOidb(std::uint32_t             cmd,
                                std::uint32_t             serviceType,
                                std::vector<std::uint8_t> body,
                                std::uint32_t timeoutMs = 10000) const -> Async::Future<std::vector<std::uint8_t>>;
    [[nodiscard]] auto
    sendMsfRequest(std::string command, std::vector<std::uint8_t> body, std::uint32_t timeoutMs = 10000) const
            -> Async::Future<std::vector<std::uint8_t>>;
};

class CloverNT_API NtClient {
public:
    [[nodiscard]] bool isReady() const noexcept;

    [[nodiscard]] auto invokeKernel(std::string serviceName, std::string methodName, std::string argsJson = "[]") const
            -> Async::Future<std::string>;

    [[nodiscard]] auto auth() const noexcept -> const AuthService& {
        return mAuth;
    }
    [[nodiscard]] auto ticket() const noexcept -> const TicketService& {
        return mTicket;
    }
    [[nodiscard]] auto msg() const noexcept -> const MsgService& {
        return mMsg;
    }
    [[nodiscard]] auto richMedia() const noexcept -> const RichMediaService& {
        return mRichMedia;
    }
    [[nodiscard]] auto group() const noexcept -> const GroupService& {
        return mGroup;
    }
    [[nodiscard]] auto friends() const noexcept -> const FriendService& {
        return mFriend;
    }
    [[nodiscard]] auto file() const noexcept -> const FileService& {
        return mFile;
    }
    [[nodiscard]] auto user() const noexcept -> const UserService& {
        return mUser;
    }
    [[nodiscard]] auto profile() const noexcept -> const UserService& {
        return mUser;
    }
    [[nodiscard]] auto onlineStatus() const noexcept -> const OnlineStatusService& {
        return mOnlineStatus;
    }
    [[nodiscard]] auto recent() const noexcept -> const RecentService& {
        return mRecent;
    }
    [[nodiscard]] auto avatar() const noexcept -> const AvatarService& {
        return mAvatar;
    }
    [[nodiscard]] auto emoji() const noexcept -> const EmojiService& {
        return mEmoji;
    }
    [[nodiscard]] auto search() const noexcept -> const SearchService& {
        return mSearch;
    }
    [[nodiscard]] auto collection() const noexcept -> const CollectionService& {
        return mCollection;
    }
    [[nodiscard]] auto album() const noexcept -> const AlbumService& {
        return mAlbum;
    }
    [[nodiscard]] auto fileAssistant() const noexcept -> const FileAssistantService& {
        return mFileAssistant;
    }
    [[nodiscard]] auto flashTransfer() const noexcept -> const FlashTransferService& {
        return mFlashTransfer;
    }
    [[nodiscard]] auto setting() const noexcept -> const SettingService& {
        return mSetting;
    }
    [[nodiscard]] auto storage() const noexcept -> const StorageCleanService& {
        return mStorage;
    }
    [[nodiscard]] auto robot() const noexcept -> const RobotService& {
        return mRobot;
    }
    [[nodiscard]] auto guild() const noexcept -> const GuildService& {
        return mGuild;
    }
    [[nodiscard]] auto system() const noexcept -> const SystemService& {
        return mSystem;
    }

private:
    AuthService          mAuth{};
    TicketService        mTicket{};
    MsgService           mMsg{};
    RichMediaService     mRichMedia{};
    GroupService         mGroup{};
    FriendService        mFriend{};
    FileService          mFile{};
    UserService          mUser{};
    OnlineStatusService  mOnlineStatus{};
    RecentService        mRecent{};
    AvatarService        mAvatar{};
    EmojiService         mEmoji{};
    SearchService        mSearch{};
    CollectionService    mCollection{};
    AlbumService         mAlbum{};
    FileAssistantService mFileAssistant{};
    FlashTransferService mFlashTransfer{};
    SettingService       mSetting{};
    StorageCleanService  mStorage{};
    RobotService         mRobot{};
    GuildService         mGuild{};
    SystemService        mSystem{};
};

[[nodiscard]] CloverNT_API auto client() noexcept -> NtClient&;

} // namespace CloverNT::Nt
