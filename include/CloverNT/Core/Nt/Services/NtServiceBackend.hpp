#pragma once
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Nt/Services.hpp>

namespace CloverNT::Core::NtEngine {

class INtServiceBackend {
public:
    virtual ~INtServiceBackend() = default;

    [[nodiscard]] virtual bool isReady() const noexcept  = 0;
    [[nodiscard]] virtual bool isOnline() const noexcept = 0;

    [[nodiscard]] virtual auto invokeKernel(std::string serviceName, std::string methodName, std::string argsJson)
            -> Async::Future<std::string> = 0;

    [[nodiscard]] virtual auto getSelfInfo() -> Async::Future<Nt::AccountInfo>      = 0;
    [[nodiscard]] virtual auto getLoginState() -> Async::Future<Nt::LoginStateInfo> = 0;
    [[nodiscard]] virtual auto fetchQrCode() -> Async::Future<Nt::QrCodeInfo>       = 0;
    [[nodiscard]] virtual auto startQrPolling() -> Async::Future<void>              = 0;
    [[nodiscard]] virtual auto abortQrPolling() -> Async::Future<void>              = 0;
    [[nodiscard]] virtual auto cancelQrLogin() -> Async::Future<void>               = 0;
    [[nodiscard]] virtual auto loginWithPassword(std::int64_t uin, std::string passwordMd5Hex)
            -> Async::Future<void>                                                                      = 0;
    [[nodiscard]] virtual auto quickLogin(std::int64_t uin) -> Async::Future<void>                      = 0;
    [[nodiscard]] virtual auto getQuickLoginList() -> Async::Future<std::vector<Nt::QuickLoginAccount>> = 0;
    [[nodiscard]] virtual auto deleteLoginAccount(std::int64_t uin) -> Async::Future<void>              = 0;
    [[nodiscard]] virtual auto resetLoginInfo() -> Async::Future<void>                                  = 0;
    [[nodiscard]] virtual auto submitSmsCode(std::string code) -> Async::Future<void>                   = 0;
    [[nodiscard]] virtual auto getMachineGuid() -> Async::Future<std::string>                           = 0;
    [[nodiscard]] virtual auto setAutoLogin(bool enable) -> Async::Future<void>                         = 0;
    [[nodiscard]] virtual auto logout() -> Async::Future<void>                                          = 0;

    [[nodiscard]] virtual auto getClientKey() -> Async::Future<Nt::ClientKeyInfo>                         = 0;
    [[nodiscard]] virtual auto getWebCredentials(std::string domain) -> Async::Future<Nt::WebCredentials> = 0;
    [[nodiscard]] virtual auto getSkey() -> Async::Future<std::string>                                    = 0;
    [[nodiscard]] virtual auto getPskey(std::string domain) -> Async::Future<std::string>                 = 0;
    [[nodiscard]] virtual auto getPskeys(std::vector<std::string> domains)
            -> Async::Future<std::map<std::string, std::string>>                                                   = 0;
    [[nodiscard]] virtual auto getPt4Token(std::string domain) -> Async::Future<std::string>                       = 0;
    [[nodiscard]] virtual auto getOpenId(std::int64_t appId, std::string appIdToken) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto getThirdPartySig(std::int32_t sigType, std::int64_t appId)
            -> Async::Future<std::string> = 0;

    [[nodiscard]] virtual auto sendMessage(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
            -> Async::Future<Nt::SendMessageResult> = 0;
    [[nodiscard]] virtual auto prepareTempChat(std::int64_t groupId, std::int64_t userUin, std::string peerNickname)
            -> Async::Future<void>                                                                    = 0;
    [[nodiscard]] virtual auto recallMessage(Nt::Peer peer, std::string msgId) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto recallMessageById(std::int32_t messageId) -> Async::Future<void>       = 0;
    [[nodiscard]] virtual auto recallMessageByRawId(std::string msgId) -> Async::Future<void>         = 0;
    [[nodiscard]] virtual auto deleteMessages(Nt::Peer peer, std::vector<std::string> msgIds)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getMessage(Nt::Peer peer, std::string msgId)
            -> Async::Future<std::optional<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto getMessageById(std::int32_t messageId)
            -> Async::Future<std::optional<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto getMessageByRawId(std::string msgId)
            -> Async::Future<std::optional<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto getSingleMessageBySeq(Nt::Peer peer, std::int64_t msgSeq)
            -> Async::Future<std::optional<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto getHistoryMessages(Nt::Peer peer, std::string anchorMsgId, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto
    getGroupHistoryMessages(std::int64_t groupId, std::int64_t startMsgSeq, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto getMessagesBySeqAndCount(
            Nt::Peer peer, std::int64_t startMsgSeq, std::int32_t count, bool queryDown, bool includeDeleted)
            -> Async::Future<std::vector<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto queryPicOrVideoMessages(Nt::Peer peer, std::string anchorMsgId, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto queryFileMessages(Nt::Peer peer, std::string anchorMsgId, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> = 0;
    [[nodiscard]] virtual auto queryFirstMsgSeq(Nt::Peer peer, std::int64_t timestampSec)
            -> Async::Future<std::int64_t> = 0;
    [[nodiscard]] virtual auto setDraft(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
            -> Async::Future<void>                                                   = 0;
    [[nodiscard]] virtual auto getDraft(Nt::Peer peer) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto deleteDraft(Nt::Peer peer) -> Async::Future<void>     = 0;
    [[nodiscard]] virtual auto forwardMessage(Nt::Peer srcPeer, Nt::Peer dstPeer, std::vector<std::string> msgIds)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto forwardMessageWithComment(Nt::Peer                        srcPeer,
                                                         Nt::Peer                        dstPeer,
                                                         std::vector<std::string>        msgIds,
                                                         std::vector<Nt::MessageSegment> comment)
            -> Async::Future<void>                                                                          = 0;
    [[nodiscard]] virtual auto sendForwardNodes(Nt::Peer                     peer,
                                                std::vector<Nt::ForwardNode> nodes,
                                                std::string                  prompt,
                                                std::string                  summary,
                                                std::string source) -> Async::Future<Nt::SendMessageResult> = 0;
    [[nodiscard]] virtual auto getForwardMessages(std::string resId)
            -> Async::Future<std::vector<Nt::ForwardMessageItem>>                                    = 0;
    [[nodiscard]] virtual auto fetchLongMsg(Nt::Peer peer, std::string msgId) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto addLocalRecordMessage(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto setEmojiLike(Nt::Peer peer, std::string msgId, std::string emojiId, bool set)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto setEmojiLikeById(std::int32_t messageId, std::string emojiId, bool set)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto
    getEmojiLikesList(Nt::Peer peer, std::int64_t msgSeq, std::string emojiId, std::int32_t count)
            -> Async::Future<std::vector<Nt::EmojiLikeUserInfo>>                                                    = 0;
    [[nodiscard]] virtual auto markPeerRead(Nt::Peer peer) -> Async::Future<void>                                   = 0;
    [[nodiscard]] virtual auto markAllRead() -> Async::Future<void>                                                 = 0;
    [[nodiscard]] virtual auto sendPoke(std::int64_t targetUin, std::int64_t groupId) -> Async::Future<void>        = 0;
    [[nodiscard]] virtual auto recallPoke(Nt::Peer peer, std::string msgId) -> Async::Future<void>                  = 0;
    [[nodiscard]] virtual auto sendTypingStatus(std::int64_t userUin, bool typing) -> Async::Future<void>           = 0;
    [[nodiscard]] virtual auto translateVoiceToText(Nt::Peer peer, std::string msgId) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto fetchUrlInfo(std::vector<std::string> urls)
            -> Async::Future<std::vector<Nt::UrlPreviewInfo>> = 0;

    [[nodiscard]] virtual auto getGroupList(bool forceRefresh) -> Async::Future<std::vector<Nt::GroupInfo>> = 0;
    [[nodiscard]] virtual auto getGroupInfo(std::int64_t groupId, bool forceRefresh)
            -> Async::Future<std::optional<Nt::GroupInfo>> = 0;
    [[nodiscard]] virtual auto getGroupMemberList(std::int64_t groupId, bool forceRefresh)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>> = 0;
    [[nodiscard]] virtual auto getGroupMemberInfo(std::int64_t groupId, std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::GroupMemberInfo>> = 0;
    [[nodiscard]] virtual auto searchGroupMembers(std::int64_t groupId, std::string keyword)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>> = 0;
    [[nodiscard]] virtual auto getGroupShutUpMemberList(std::int64_t groupId)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>> = 0;
    [[nodiscard]] virtual auto getGroupRemainAtAllCount(std::int64_t groupId)
            -> Async::Future<Nt::GroupAtAllRemainInfo> = 0;
    [[nodiscard]] virtual auto
    kickGroupMember(std::int64_t groupId, std::int64_t userUin, bool rejectAddAgain, std::string reason)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto muteGroupMember(std::int64_t groupId, std::int64_t userUin, std::int32_t durationSeconds)
            -> Async::Future<void>                                                                    = 0;
    [[nodiscard]] virtual auto muteGroupAll(std::int64_t groupId, bool enable) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto setGroupAdmin(std::int64_t groupId, std::int64_t userUin, bool enable)
            -> Async::Future<void>                                                                                = 0;
    [[nodiscard]] virtual auto transferGroup(std::int64_t groupId, std::int64_t targetUin) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto setGroupCard(std::int64_t groupId, std::int64_t userUin, std::string card)
            -> Async::Future<void>                                                                       = 0;
    [[nodiscard]] virtual auto setGroupSpecialTitle(std::int64_t groupId,
                                                    std::int64_t userUin,
                                                    std::string  specialTitle,
                                                    std::int64_t durationSeconds) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto
    setGroupIdentityTitleInfo(std::int64_t groupId, std::int64_t userUin, std::int32_t titleId, std::string titleText)
            -> Async::Future<void>                                                                                 = 0;
    [[nodiscard]] virtual auto setGroupName(std::int64_t groupId, std::string groupName) -> Async::Future<void>    = 0;
    [[nodiscard]] virtual auto setGroupRemark(std::int64_t groupId, std::string remark) -> Async::Future<void>     = 0;
    [[nodiscard]] virtual auto setGroupMsgMask(std::int64_t groupId, std::int32_t maskType) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto setGroupTop(std::int64_t groupId, bool isTop) -> Async::Future<void>                = 0;
    [[nodiscard]] virtual auto setGroupAvatar(std::int64_t groupId, std::string imageFile) -> Async::Future<void>  = 0;
    [[nodiscard]] virtual auto quitGroup(std::int64_t groupId) -> Async::Future<void>                              = 0;
    [[nodiscard]] virtual auto dismissGroup(std::int64_t groupId) -> Async::Future<void>                           = 0;
    [[nodiscard]] virtual auto getGroupAnnouncements(std::int64_t groupId)
            -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> = 0;
    [[nodiscard]] virtual auto
    sendGroupAnnouncement(std::int64_t groupId, std::string content, std::string imageFile, bool pinned)
            -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto deleteGroupAnnouncement(std::int64_t groupId, std::string noticeId)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getGroupEssenceMessages(std::int64_t groupId)
            -> Async::Future<std::vector<Nt::GroupEssenceMessage>> = 0;
    [[nodiscard]] virtual auto setGroupEssenceMessage(std::int64_t groupId, std::int32_t messageId, bool add)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getGroupHonorInfo(std::int64_t groupId, std::string type)
            -> Async::Future<Nt::GroupHonorInfo>                                                                  = 0;
    [[nodiscard]] virtual auto groupSignIn(std::int64_t groupId) -> Async::Future<void>                           = 0;
    [[nodiscard]] virtual auto requestJoinGroup(std::int64_t groupId, std::string comment) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getGroupShareCardArkJson(std::int64_t groupId) -> Async::Future<std::string>       = 0;
    [[nodiscard]] virtual auto getGroupPendingRequests() -> Async::Future<std::vector<Nt::GroupRequestInfo>>      = 0;
    [[nodiscard]] virtual auto handleGroupRequest(std::string flag, bool approve, std::string reason)
            -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto getFriendList(bool forceRefresh) -> Async::Future<std::vector<Nt::FriendInfo>>   = 0;
    [[nodiscard]] virtual auto getFriendCategories() -> Async::Future<std::vector<Nt::FriendCategoryInfo>>      = 0;
    [[nodiscard]] virtual auto isBuddy(std::int64_t userUin) -> Async::Future<bool>                             = 0;
    [[nodiscard]] virtual auto setFriendRemark(std::int64_t userUin, std::string remark) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto setFriendCategory(std::int64_t userUin, std::int32_t categoryId)
            -> Async::Future<void>                                                        = 0;
    [[nodiscard]] virtual auto addFriendCategory(std::string name) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto renameFriendCategory(std::int32_t categoryId, std::string newName)
            -> Async::Future<void>                                                                              = 0;
    [[nodiscard]] virtual auto deleteFriendCategory(std::int32_t categoryId) -> Async::Future<void>             = 0;
    [[nodiscard]] virtual auto setFriendTop(std::int64_t userUin, bool isTop) -> Async::Future<void>            = 0;
    [[nodiscard]] virtual auto setFriendSpecialCare(std::int64_t userUin, bool enable) -> Async::Future<void>   = 0;
    [[nodiscard]] virtual auto setFriendMsgNotify(std::int64_t userUin, bool enable) -> Async::Future<void>     = 0;
    [[nodiscard]] virtual auto deleteFriend(std::int64_t userUin, bool block) -> Async::Future<void>            = 0;
    [[nodiscard]] virtual auto sendProfileLike(std::int64_t userUin, std::int32_t times) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto isFriendBlacklisted(std::int64_t userUin) -> Async::Future<bool>                 = 0;
    [[nodiscard]] virtual auto setFriendBlock(std::int64_t userUin, bool block) -> Async::Future<void>          = 0;
    [[nodiscard]] virtual auto
    requestAddFriend(std::int64_t userUin, std::string message, std::string remark, std::int32_t categoryId)
            -> Async::Future<void>                                                                             = 0;
    [[nodiscard]] virtual auto getFriendPendingRequests() -> Async::Future<std::vector<Nt::FriendRequestInfo>> = 0;
    [[nodiscard]] virtual auto handleFriendRequest(std::string flag, bool approve, std::string remark)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getDoubtFriendRequests(std::int32_t count)
            -> Async::Future<std::vector<Nt::FriendRequestInfo>> = 0;
    [[nodiscard]] virtual auto approveDoubtFriendRequest(std::string flagOrUid, std::string remark)
            -> Async::Future<void>                                                                           = 0;
    [[nodiscard]] virtual auto deleteDoubtFriendRequest(std::string flagOrUid) -> Async::Future<void>        = 0;
    [[nodiscard]] virtual auto getFriendShareCardArkJson(std::int64_t userUin) -> Async::Future<std::string> = 0;

    [[nodiscard]] virtual auto downloadMessageMedia(Nt::Peer     peer,
                                                    std::string  msgId,
                                                    std::string  elementId,
                                                    std::int32_t downloadType,
                                                    std::int32_t thumbSize,
                                                    std::string  savePath) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto downloadMediaByToken(std::string token, std::string savePath)
            -> Async::Future<Nt::MediaResourceInfo> = 0;
    [[nodiscard]] virtual auto uploadFileWithoutMsg(Nt::Peer peer, std::string filePath, std::int32_t bizType)
            -> Async::Future<Nt::MediaResourceInfo> = 0;
    [[nodiscard]] virtual auto getVideoPlayUrl(Nt::Peer peer, std::string msgId, std::string elementId)
            -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto
    downloadGroupFile(std::int64_t groupId, std::string fileId, std::int32_t busId, std::string savePath)
            -> Async::Future<Nt::MediaResourceInfo>                                                               = 0;
    [[nodiscard]] virtual auto downloadPrivateFile(std::int64_t userUin,
                                                   std::string  fileUuid,
                                                   std::string  fileName,
                                                   std::int64_t fileSize,
                                                   std::string  savePath) -> Async::Future<Nt::MediaResourceInfo> = 0;
    [[nodiscard]] virtual auto
    uploadGroupFile(std::int64_t groupId, std::string file, std::string name, std::string parentFolderId)
            -> Async::Future<Nt::FileUploadResult> = 0;
    [[nodiscard]] virtual auto uploadPrivateFile(std::int64_t userUin, std::string file, std::string name)
            -> Async::Future<Nt::FileUploadResult> = 0;
    [[nodiscard]] virtual auto getGroupFiles(std::int64_t groupId, std::string folderId)
            -> Async::Future<Nt::GroupFileListResult>                                                               = 0;
    [[nodiscard]] virtual auto getGroupFileSpace(std::int64_t groupId) -> Async::Future<Nt::GroupFileSpaceInfo>     = 0;
    [[nodiscard]] virtual auto createGroupFolder(std::int64_t groupId,
                                                 std::string  folderName,
                                                 std::string  parentFolderId) -> Async::Future<std::string>         = 0;
    [[nodiscard]] virtual auto deleteGroupFolder(std::int64_t groupId, std::string folderId) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto renameGroupFolder(std::int64_t groupId, std::string folderId, std::string newName)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto deleteGroupFile(std::int64_t groupId, std::string fileId, std::int32_t busId)
            -> Async::Future<void>                                                                             = 0;
    [[nodiscard]] virtual auto renameGroupFile(std::int64_t groupId,
                                               std::string  fileId,
                                               std::string  parentFolderId,
                                               std::string  newFileName,
                                               std::int32_t busId) -> Async::Future<void>                      = 0;
    [[nodiscard]] virtual auto transGroupFile(std::int64_t groupId, std::string fileId) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getGroupFileInfo(std::int64_t groupId, std::string fileId)
            -> Async::Future<std::optional<Nt::GroupFileInfo>> = 0;
    [[nodiscard]] virtual auto
    searchGroupFiles(std::vector<std::int64_t> groupIds, std::string keyword, std::int32_t count)
            -> Async::Future<std::vector<Nt::GroupFileInfo>>                            = 0;
    [[nodiscard]] virtual auto moveGroupFile(std::int64_t groupId,
                                             std::string  fileId,
                                             std::string  srcFolderId,
                                             std::string  dstFolderId,
                                             std::int32_t busId) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto cancelTransferTask(Nt::Peer peer, std::vector<std::string> fileModelIds)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto translateImage(std::string imageFile, std::string targetLang)
            -> Async::Future<std::string>                                                          = 0;
    [[nodiscard]] virtual auto getRichMediaTempDir(std::string kind) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto getGroupFileUrl(std::int64_t groupId, std::string fileId, std::int32_t busId)
            -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto getPrivateFileUrl(std::int64_t userUin, std::string fileUuid, std::string fileHash)
            -> Async::Future<std::string>                                                                       = 0;
    [[nodiscard]] virtual auto getImageInfo(std::string fileIdOrMd5) -> Async::Future<Nt::MediaResourceInfo>    = 0;
    [[nodiscard]] virtual auto getImageUrl(std::string fileIdOrMd5, bool isGroup) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto getRecordInfo(std::string fileId, std::string outFormat)
            -> Async::Future<Nt::MediaResourceInfo>                                                             = 0;
    [[nodiscard]] virtual auto getVideoUrl(Nt::Peer peer, std::string msgId) -> Async::Future<std::string>      = 0;
    [[nodiscard]] virtual auto downloadUrl(std::string url, std::string destPath) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto cleanCache() -> Async::Future<void>                                              = 0;

    [[nodiscard]] virtual auto getProfileByUin(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserProfile>> = 0;
    [[nodiscard]] virtual auto getProfileByUid(std::string uid, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserProfile>>                                  = 0;
    [[nodiscard]] virtual auto resolveUid(std::int64_t userUin) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto resolveUin(std::string uid) -> Async::Future<std::int64_t>     = 0;
    [[nodiscard]] virtual auto resolveUids(std::vector<std::int64_t> uins)
            -> Async::Future<std::map<std::string, std::string>> = 0;
    [[nodiscard]] virtual auto resolveUins(std::vector<std::string> uids)
            -> Async::Future<std::map<std::string, std::int64_t>>                                  = 0;
    [[nodiscard]] virtual auto getCachedUin(std::string_view uid) const noexcept -> std::int64_t   = 0;
    [[nodiscard]] virtual auto getCachedUid(std::int64_t userUin) const -> std::string             = 0;
    [[nodiscard]] virtual auto setSelfProfile(Nt::ProfilePatch patch) -> Async::Future<void>       = 0;
    [[nodiscard]] virtual auto setSelfAvatar(std::string imageFile) -> Async::Future<void>         = 0;
    [[nodiscard]] virtual auto setOnlineStatus(Nt::OnlineStatusInfo status) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getSelfOnlineStatus() -> Async::Future<Nt::UserStatusDetail>        = 0;
    [[nodiscard]] virtual auto getUserOnlineStatus(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<Nt::UserStatusDetail>                                                           = 0;
    [[nodiscard]] virtual auto getOnlineFriendStatuses() -> Async::Future<std::vector<Nt::UserStatusDetail>> = 0;
    [[nodiscard]] virtual auto setLikeStatus(std::int64_t userUin, std::int32_t businessType, bool like)
            -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getUserAvatarPath(std::int64_t userUin, std::int32_t size, bool forceDownload)
            -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto getGroupAvatarPath(std::int64_t groupId, std::int32_t size, bool forceDownload)
            -> Async::Future<std::string> = 0;

    [[nodiscard]] virtual auto getRecentList(std::int32_t count)
            -> Async::Future<std::vector<Nt::RecentContactItem>>                                  = 0;
    [[nodiscard]] virtual auto setRecentPinned(Nt::Peer peer, bool pinned) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto deleteRecentContact(Nt::Peer peer) -> Async::Future<void>          = 0;
    [[nodiscard]] virtual auto clearRecentContacts() -> Async::Future<void>                       = 0;
    [[nodiscard]] virtual auto getUnreadCount() -> Async::Future<std::int64_t>                    = 0;

    [[nodiscard]] virtual auto getFavEmojis(std::int32_t count) -> Async::Future<std::vector<Nt::CustomFaceInfo>> = 0;
    [[nodiscard]] virtual auto addFavEmoji(std::string imageFile) -> Async::Future<void>                          = 0;
    [[nodiscard]] virtual auto deleteFavEmojis(std::vector<std::string> resIds) -> Async::Future<void>            = 0;
    [[nodiscard]] virtual auto fetchSysEmojis() -> Async::Future<std::vector<Nt::BaseEmojiInfo>>                  = 0;
    [[nodiscard]] virtual auto downloadBaseEmoji(std::string emojiId) -> Async::Future<std::string>               = 0;
    [[nodiscard]] virtual auto fetchMarketFaceInfo(std::string emojiId, std::string key, std::int32_t emojiPackageId)
            -> Async::Future<Nt::MarketFaceDetail>                                             = 0;
    [[nodiscard]] virtual auto ocrImage(std::string imageFile) -> Async::Future<Nt::OcrResult> = 0;
    [[nodiscard]] virtual auto joinDragonEmoji(Nt::Peer peer, std::string msgId, std::int32_t emojiId)
            -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto searchStranger(std::string keyword)
            -> Async::Future<std::vector<Nt::SearchUserResult>> = 0;
    [[nodiscard]] virtual auto searchGroup(std::string keyword)
            -> Async::Future<std::vector<Nt::SearchGroupResult>> = 0;
    [[nodiscard]] virtual auto searchLocalInfo(std::string keyword, std::int32_t searchType)
            -> Async::Future<std::string>                                  = 0;
    [[nodiscard]] virtual auto clearSearchHistory() -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto getCollectionList(std::int32_t category, std::int32_t count)
            -> Async::Future<std::vector<Nt::CollectionItemSummary>>                                      = 0;
    [[nodiscard]] virtual auto createTextCollection(std::string text) -> Async::Future<std::string>       = 0;
    [[nodiscard]] virtual auto deleteCollections(std::vector<std::string> cidList) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto searchCollections(std::string keyword)
            -> Async::Future<std::vector<Nt::CollectionItemSummary>> = 0;

    [[nodiscard]] virtual auto getGroupAlbums(std::int64_t groupId)
            -> Async::Future<std::vector<Nt::GroupAlbumInfo>> = 0;
    [[nodiscard]] virtual auto createGroupAlbum(std::int64_t groupId, std::string name, std::string desc)
            -> Async::Future<std::string>                                                                         = 0;
    [[nodiscard]] virtual auto deleteGroupAlbum(std::int64_t groupId, std::string albumId) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto getGroupAlbumMedias(std::int64_t groupId, std::string albumId)
            -> Async::Future<std::vector<Nt::GroupAlbumMediaInfo>> = 0;
    [[nodiscard]] virtual auto quoteMessageToGroupAlbum(std::int64_t groupId, std::string albumId, std::string msgId)
            -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto getFileAssistantItems(std::int32_t count)
            -> Async::Future<std::vector<Nt::FileAssistantItem>>                                                   = 0;
    [[nodiscard]] virtual auto downloadFileAssistantItems(std::vector<std::string> fileIds) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto deleteFileAssistantItems(std::vector<std::string> fileIds) -> Async::Future<void>   = 0;
    [[nodiscard]] virtual auto cancelFileAssistantAction(std::string fileId) -> Async::Future<void>                = 0;
    [[nodiscard]] virtual auto saveFileAssistantItemAs(std::string fileId, std::string targetDir)
            -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto getFlashTransferList(std::int32_t sceneType)
            -> Async::Future<std::vector<Nt::FlashTransferFileSet>> = 0;
    [[nodiscard]] virtual auto getFlashTransferInfo(std::string fileSetId)
            -> Async::Future<std::optional<Nt::FlashTransferFileSet>>                                         = 0;
    [[nodiscard]] virtual auto getFlashTransferShareLink(std::string fileSetId) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto startFlashTransferDownload(std::string fileSetId, std::int32_t sceneType)
            -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto getAutoLoginSwitch() -> Async::Future<bool>                       = 0;
    [[nodiscard]] virtual auto setAutoLoginSwitch(bool enable) -> Async::Future<void>            = 0;
    [[nodiscard]] virtual auto loadUnitedConfig(std::string group) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto isUnitedConfigSwitchOn(std::string group) -> Async::Future<bool>  = 0;

    [[nodiscard]] virtual auto scanStorageCache() -> Async::Future<std::int64_t>                  = 0;
    [[nodiscard]] virtual auto clearChatCache(std::vector<Nt::Peer> peers) -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto getAllRobots() -> Async::Future<std::vector<Nt::RobotFriendInfo>> = 0;
    [[nodiscard]] virtual auto getRobotFunctions(Nt::Peer peer, std::int64_t robotUin)
            -> Async::Future<std::string>                                                           = 0;
    [[nodiscard]] virtual auto resetRobotConversation(std::int64_t robotUin) -> Async::Future<void> = 0;

    [[nodiscard]] virtual auto getGuildSelfProfile() -> Async::Future<Nt::GuildSelfProfile>                        = 0;
    [[nodiscard]] virtual auto getGuildList(bool forceRefresh) -> Async::Future<std::vector<Nt::GuildSummaryInfo>> = 0;
    [[nodiscard]] virtual auto getGuildChannelList(std::string guildId, bool forceRefresh)
            -> Async::Future<std::vector<Nt::GuildChannelInfo>> = 0;

    [[nodiscard]] virtual auto getGuildUserAvatarPendantUrl(std::string tinyId) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto getGuildBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds)
            -> Async::Future<std::map<std::string, std::string>> = 0;
    [[nodiscard]] virtual auto getGuildFullAvatarPendantUrl(std::string avatarPendant)
            -> Async::Future<std::string> = 0;

    [[nodiscard]] virtual auto getUserVasInfo(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserVasInfo>> = 0;
    [[nodiscard]] virtual auto getUserVasInfoByUid(std::string uid, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserVasInfo>> = 0;
    [[nodiscard]] virtual auto getBatchUserVasInfo(std::vector<std::int64_t> userUins, bool forceRefresh)
            -> Async::Future<std::vector<Nt::UserVasInfo>> = 0;
    [[nodiscard]] virtual auto getVipUserData(std::int64_t userUin)
            -> Async::Future<std::optional<Nt::VasVipUserData>> = 0;
    [[nodiscard]] virtual auto getBatchVipUserData(std::vector<std::int64_t> userUins)
            -> Async::Future<std::vector<Nt::VasVipUserData>> = 0;
    [[nodiscard]] virtual auto getAvatarPendantResource(std::int64_t pendantId, bool download)
            -> Async::Future<Nt::AvatarPendantResourceInfo> = 0;
    [[nodiscard]] virtual auto getUserAvatarPendant(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::AvatarPendantResourceInfo>> = 0;
    [[nodiscard]] virtual auto getBubbleResource(std::int32_t bubbleId, bool download)
            -> Async::Future<Nt::BubbleResourceInfo> = 0;
    [[nodiscard]] virtual auto
    getNameplateResource(std::int32_t nameplateId, bool isAlphabetDiy, bool preferAvif, bool download)
            -> Async::Future<Nt::NameplateResourceInfo> = 0;
    [[nodiscard]] virtual auto queryVasMaterialUrls(std::vector<Nt::VasMaterialQueryItem> items)
            -> Async::Future<std::vector<Nt::VasMaterialUrlInfo>> = 0;
    [[nodiscard]] virtual auto getVasMaterialLocalInfo(std::int64_t bid, std::string scid)
            -> Async::Future<Nt::VasMaterialLocalInfo> = 0;
    [[nodiscard]] virtual auto
    downloadVasMaterial(std::int64_t bid, std::string scid, std::string savePath, bool forceUpdate)
            -> Async::Future<Nt::VasMaterialLocalInfo>                                         = 0;
    [[nodiscard]] virtual auto getSelfVasSettings() -> Async::Future<Nt::SelfVasSettings>      = 0;
    [[nodiscard]] virtual auto getSelfBubbleId() -> Async::Future<std::int32_t>                = 0;
    [[nodiscard]] virtual auto setSelfBubbleId(std::int32_t bubbleId) -> Async::Future<void>   = 0;
    [[nodiscard]] virtual auto setPersonalizedBubbleSwitch(bool enable) -> Async::Future<void> = 0;
    [[nodiscard]] virtual auto setSelfFontId(std::int32_t fontId) -> Async::Future<void>       = 0;
    [[nodiscard]] virtual auto setUseMyFontSwitch(bool enable) -> Async::Future<void>          = 0;
    [[nodiscard]] virtual auto getZplanAvatarInfo(std::int64_t userUin)
            -> Async::Future<std::optional<Nt::ZplanAvatarInfo>> = 0;
    [[nodiscard]] virtual auto getBatchZplanAvatarInfos(std::vector<std::int64_t> userUins)
            -> Async::Future<std::vector<Nt::ZplanAvatarInfo>>                                      = 0;
    [[nodiscard]] virtual auto getAiAvatarCategories(bool forceFetch) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto getProfileLikeResources(std::vector<std::string> scids)
            -> Async::Future<std::vector<Nt::ProfileLikeResourceInfo>>                                     = 0;
    [[nodiscard]] virtual auto getCurrentTheme() -> Async::Future<Nt::SkinThemeInfo>                       = 0;
    [[nodiscard]] virtual auto getThemeHistory() -> Async::Future<std::vector<Nt::SkinThemeInfo>>          = 0;
    [[nodiscard]] virtual auto getSystemThemes() -> Async::Future<std::vector<Nt::SkinThemeInfo>>          = 0;
    [[nodiscard]] virtual auto getSystemThemePackages() -> Async::Future<std::vector<Nt::SkinPackageInfo>> = 0;
    [[nodiscard]] virtual auto getTemplateThemes() -> Async::Future<std::vector<Nt::SkinThemeInfo>>        = 0;
    [[nodiscard]] virtual auto setTheme(std::string themeId) -> Async::Future<void>                        = 0;
    [[nodiscard]] virtual auto previewTheme(std::string themeId) -> Async::Future<void>                    = 0;
    [[nodiscard]] virtual auto setCustomPrimaryColor(std::string themeId, std::string primaryColor)
            -> Async::Future<void>                                                                          = 0;
    [[nodiscard]] virtual auto getThemeFromImage(std::string imagePath) -> Async::Future<Nt::SkinThemeInfo> = 0;
    [[nodiscard]] virtual auto getRecommendAioColors(std::string baseColor, std::int32_t count)
            -> Async::Future<std::vector<std::string>> = 0;
    [[nodiscard]] virtual auto getRecommendBubbleColors(std::string baseColor, std::int32_t count)
            -> Async::Future<std::vector<std::string>>                                                              = 0;
    [[nodiscard]] virtual auto getGroupUpgradeQuotas(bool forceRefresh) -> Async::Future<Nt::GroupUpgradeQuotaInfo> = 0;
    [[nodiscard]] virtual auto refreshGroupUpgradeQuotas() -> Async::Future<void>                                   = 0;
    [[nodiscard]] virtual auto upgradeGroup(std::int64_t groupId, std::int32_t levelType) -> Async::Future<void>    = 0;
    [[nodiscard]] virtual auto getGroupSkinInfo(std::int64_t groupId) -> Async::Future<Nt::GroupSkinInfo>           = 0;

    [[nodiscard]] virtual auto getVersionInfo() const -> Nt::VersionInfo                           = 0;
    [[nodiscard]] virtual auto getStatus() const -> Nt::RuntimeStatusInfo                          = 0;
    [[nodiscard]] virtual auto getDeviceInfo() const -> Nt::DeviceInfo                             = 0;
    [[nodiscard]] virtual auto getServerTimeMs() -> Async::Future<std::int64_t>                    = 0;
    [[nodiscard]] virtual auto getMsfStatus() -> Async::Future<std::int32_t>                       = 0;
    [[nodiscard]] virtual auto computeFileMd5(std::string filePath) -> Async::Future<std::string>  = 0;
    [[nodiscard]] virtual auto computeFileSha1(std::string filePath) -> Async::Future<std::string> = 0;
    [[nodiscard]] virtual auto trimWorkingSet() -> Async::Future<void>                             = 0;
    [[nodiscard]] virtual auto
    callOidb(std::uint32_t cmd, std::uint32_t serviceType, std::vector<std::uint8_t> body, std::uint32_t timeoutMs)
            -> Async::Future<std::vector<std::uint8_t>>                                                            = 0;
    [[nodiscard]] virtual auto sendMsfRequest(std::string               command,
                                              std::vector<std::uint8_t> body,
                                              std::uint32_t timeoutMs) -> Async::Future<std::vector<std::uint8_t>> = 0;
};

CloverNT_API void               setServiceBackend(INtServiceBackend* backend) noexcept;
[[nodiscard]] CloverNT_API auto getServiceBackend() noexcept -> INtServiceBackend*;

} // namespace CloverNT::Core::NtEngine
