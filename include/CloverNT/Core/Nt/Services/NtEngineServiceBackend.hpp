#pragma once
#include <CloverNT/Core/Nt/Services/NtServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

namespace CloverNT::Core::NtEngine {

[[nodiscard]] auto makeV8Peer(v8::Isolate* isolate, v8::Local<v8::Context> ctx, const Nt::Peer& peer)
        -> v8::Local<v8::Object>;

class NtEngineServiceBackend final : public INtServiceBackend {
public:
    static auto instance() noexcept -> NtEngineServiceBackend&;

    [[nodiscard]] bool isReady() const noexcept override;
    [[nodiscard]] bool isOnline() const noexcept override;

    [[nodiscard]] auto invokeKernel(std::string serviceName, std::string methodName, std::string argsJson)
            -> Async::Future<std::string> override;

    [[nodiscard]] auto getSelfInfo() -> Async::Future<Nt::AccountInfo> override;
    [[nodiscard]] auto getLoginState() -> Async::Future<Nt::LoginStateInfo> override;
    [[nodiscard]] auto fetchQrCode() -> Async::Future<Nt::QrCodeInfo> override;
    [[nodiscard]] auto startQrPolling() -> Async::Future<void> override;
    [[nodiscard]] auto abortQrPolling() -> Async::Future<void> override;
    [[nodiscard]] auto cancelQrLogin() -> Async::Future<void> override;
    [[nodiscard]] auto loginWithPassword(std::int64_t uin, std::string passwordMd5Hex) -> Async::Future<void> override;
    [[nodiscard]] auto quickLogin(std::int64_t uin) -> Async::Future<void> override;
    [[nodiscard]] auto getQuickLoginList() -> Async::Future<std::vector<Nt::QuickLoginAccount>> override;
    [[nodiscard]] auto deleteLoginAccount(std::int64_t uin) -> Async::Future<void> override;
    [[nodiscard]] auto resetLoginInfo() -> Async::Future<void> override;
    [[nodiscard]] auto submitSmsCode(std::string code) -> Async::Future<void> override;
    [[nodiscard]] auto getMachineGuid() -> Async::Future<std::string> override;
    [[nodiscard]] auto setAutoLogin(bool enable) -> Async::Future<void> override;
    [[nodiscard]] auto logout() -> Async::Future<void> override;

    [[nodiscard]] auto getClientKey() -> Async::Future<Nt::ClientKeyInfo> override;
    [[nodiscard]] auto getWebCredentials(std::string domain) -> Async::Future<Nt::WebCredentials> override;
    [[nodiscard]] auto getSkey() -> Async::Future<std::string> override;
    [[nodiscard]] auto getPskey(std::string domain) -> Async::Future<std::string> override;
    [[nodiscard]] auto getPskeys(std::vector<std::string> domains)
            -> Async::Future<std::map<std::string, std::string>> override;
    [[nodiscard]] auto getPt4Token(std::string domain) -> Async::Future<std::string> override;
    [[nodiscard]] auto getOpenId(std::int64_t appId, std::string appIdToken) -> Async::Future<std::string> override;
    [[nodiscard]] auto getThirdPartySig(std::int32_t sigType, std::int64_t appId)
            -> Async::Future<std::string> override;

    [[nodiscard]] auto sendMessage(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
            -> Async::Future<Nt::SendMessageResult> override;
    [[nodiscard]] auto prepareTempChat(std::int64_t groupId, std::int64_t userUin, std::string peerNickname)
            -> Async::Future<void> override;
    [[nodiscard]] auto recallMessage(Nt::Peer peer, std::string msgId) -> Async::Future<void> override;
    [[nodiscard]] auto recallMessageById(std::int32_t messageId) -> Async::Future<void> override;
    [[nodiscard]] auto recallMessageByRawId(std::string msgId) -> Async::Future<void> override;
    [[nodiscard]] auto deleteMessages(Nt::Peer peer, std::vector<std::string> msgIds) -> Async::Future<void> override;
    [[nodiscard]] auto getMessage(Nt::Peer peer, std::string msgId)
            -> Async::Future<std::optional<Nt::MessageRecord>> override;
    [[nodiscard]] auto getMessageById(std::int32_t messageId)
            -> Async::Future<std::optional<Nt::MessageRecord>> override;
    [[nodiscard]] auto getMessageByRawId(std::string msgId) -> Async::Future<std::optional<Nt::MessageRecord>> override;
    [[nodiscard]] auto getSingleMessageBySeq(Nt::Peer peer, std::int64_t msgSeq)
            -> Async::Future<std::optional<Nt::MessageRecord>> override;
    [[nodiscard]] auto getHistoryMessages(Nt::Peer peer, std::string anchorMsgId, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> override;
    [[nodiscard]] auto getGroupHistoryMessages(std::int64_t groupId, std::int64_t startMsgSeq, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> override;
    [[nodiscard]] auto getMessagesBySeqAndCount(
            Nt::Peer peer, std::int64_t startMsgSeq, std::int32_t count, bool queryDown, bool includeDeleted)
            -> Async::Future<std::vector<Nt::MessageRecord>> override;
    [[nodiscard]] auto queryPicOrVideoMessages(Nt::Peer peer, std::string anchorMsgId, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> override;
    [[nodiscard]] auto queryFileMessages(Nt::Peer peer, std::string anchorMsgId, std::int32_t count)
            -> Async::Future<std::vector<Nt::MessageRecord>> override;
    [[nodiscard]] auto queryFirstMsgSeq(Nt::Peer peer, std::int64_t timestampSec)
            -> Async::Future<std::int64_t> override;
    [[nodiscard]] auto setDraft(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
            -> Async::Future<void> override;
    [[nodiscard]] auto getDraft(Nt::Peer peer) -> Async::Future<std::string> override;
    [[nodiscard]] auto deleteDraft(Nt::Peer peer) -> Async::Future<void> override;
    [[nodiscard]] auto forwardMessage(Nt::Peer srcPeer, Nt::Peer dstPeer, std::vector<std::string> msgIds)
            -> Async::Future<void> override;
    [[nodiscard]] auto forwardMessageWithComment(Nt::Peer                        srcPeer,
                                                 Nt::Peer                        dstPeer,
                                                 std::vector<std::string>        msgIds,
                                                 std::vector<Nt::MessageSegment> comment)
            -> Async::Future<void> override;
    [[nodiscard]] auto sendForwardNodes(Nt::Peer                     peer,
                                        std::vector<Nt::ForwardNode> nodes,
                                        std::string                  prompt,
                                        std::string                  summary,
                                        std::string source) -> Async::Future<Nt::SendMessageResult> override;
    [[nodiscard]] auto getForwardMessages(std::string resId)
            -> Async::Future<std::vector<Nt::ForwardMessageItem>> override;
    [[nodiscard]] auto fetchLongMsg(Nt::Peer peer, std::string msgId) -> Async::Future<void> override;
    [[nodiscard]] auto addLocalRecordMessage(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
            -> Async::Future<void> override;
    [[nodiscard]] auto setEmojiLike(Nt::Peer peer, std::string msgId, std::string emojiId, bool set)
            -> Async::Future<void> override;
    [[nodiscard]] auto setEmojiLikeById(std::int32_t messageId, std::string emojiId, bool set)
            -> Async::Future<void> override;
    [[nodiscard]] auto getEmojiLikesList(Nt::Peer peer, std::int64_t msgSeq, std::string emojiId, std::int32_t count)
            -> Async::Future<std::vector<Nt::EmojiLikeUserInfo>> override;
    [[nodiscard]] auto markPeerRead(Nt::Peer peer) -> Async::Future<void> override;
    [[nodiscard]] auto markAllRead() -> Async::Future<void> override;
    [[nodiscard]] auto sendPoke(std::int64_t targetUin, std::int64_t groupId) -> Async::Future<void> override;
    [[nodiscard]] auto recallPoke(Nt::Peer peer, std::string msgId) -> Async::Future<void> override;
    [[nodiscard]] auto sendTypingStatus(std::int64_t userUin, bool typing) -> Async::Future<void> override;
    [[nodiscard]] auto translateVoiceToText(Nt::Peer peer, std::string msgId) -> Async::Future<std::string> override;
    [[nodiscard]] auto fetchUrlInfo(std::vector<std::string> urls)
            -> Async::Future<std::vector<Nt::UrlPreviewInfo>> override;

    [[nodiscard]] auto getGroupList(bool forceRefresh) -> Async::Future<std::vector<Nt::GroupInfo>> override;
    [[nodiscard]] auto getGroupInfo(std::int64_t groupId, bool forceRefresh)
            -> Async::Future<std::optional<Nt::GroupInfo>> override;
    [[nodiscard]] auto getGroupMemberList(std::int64_t groupId, bool forceRefresh)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>> override;
    [[nodiscard]] auto getGroupMemberInfo(std::int64_t groupId, std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::GroupMemberInfo>> override;
    [[nodiscard]] auto searchGroupMembers(std::int64_t groupId, std::string keyword)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>> override;
    [[nodiscard]] auto getGroupShutUpMemberList(std::int64_t groupId)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>> override;
    [[nodiscard]] auto getGroupRemainAtAllCount(std::int64_t groupId)
            -> Async::Future<Nt::GroupAtAllRemainInfo> override;
    [[nodiscard]] auto
    kickGroupMember(std::int64_t groupId, std::int64_t userUin, bool rejectAddAgain, std::string reason)
            -> Async::Future<void> override;
    [[nodiscard]] auto muteGroupMember(std::int64_t groupId, std::int64_t userUin, std::int32_t durationSeconds)
            -> Async::Future<void> override;
    [[nodiscard]] auto muteGroupAll(std::int64_t groupId, bool enable) -> Async::Future<void> override;
    [[nodiscard]] auto setGroupAdmin(std::int64_t groupId, std::int64_t userUin, bool enable)
            -> Async::Future<void> override;
    [[nodiscard]] auto transferGroup(std::int64_t groupId, std::int64_t targetUin) -> Async::Future<void> override;
    [[nodiscard]] auto setGroupCard(std::int64_t groupId, std::int64_t userUin, std::string card)
            -> Async::Future<void> override;
    [[nodiscard]] auto setGroupSpecialTitle(std::int64_t groupId,
                                            std::int64_t userUin,
                                            std::string  specialTitle,
                                            std::int64_t durationSeconds) -> Async::Future<void> override;
    [[nodiscard]] auto
    setGroupIdentityTitleInfo(std::int64_t groupId, std::int64_t userUin, std::int32_t titleId, std::string titleText)
            -> Async::Future<void> override;
    [[nodiscard]] auto setGroupName(std::int64_t groupId, std::string groupName) -> Async::Future<void> override;
    [[nodiscard]] auto setGroupRemark(std::int64_t groupId, std::string remark) -> Async::Future<void> override;
    [[nodiscard]] auto setGroupMsgMask(std::int64_t groupId, std::int32_t maskType) -> Async::Future<void> override;
    [[nodiscard]] auto setGroupTop(std::int64_t groupId, bool isTop) -> Async::Future<void> override;
    [[nodiscard]] auto setGroupAvatar(std::int64_t groupId, std::string imageFile) -> Async::Future<void> override;
    [[nodiscard]] auto quitGroup(std::int64_t groupId) -> Async::Future<void> override;
    [[nodiscard]] auto dismissGroup(std::int64_t groupId) -> Async::Future<void> override;
    [[nodiscard]] auto getGroupAnnouncements(std::int64_t groupId)
            -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> override;
    [[nodiscard]] auto
    sendGroupAnnouncement(std::int64_t groupId, std::string content, std::string imageFile, bool pinned)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto deleteGroupAnnouncement(std::int64_t groupId, std::string noticeId)
            -> Async::Future<void> override;
    [[nodiscard]] auto getGroupEssenceMessages(std::int64_t groupId)
            -> Async::Future<std::vector<Nt::GroupEssenceMessage>> override;
    [[nodiscard]] auto setGroupEssenceMessage(std::int64_t groupId, std::int32_t messageId, bool add)
            -> Async::Future<void> override;
    [[nodiscard]] auto getGroupHonorInfo(std::int64_t groupId, std::string type)
            -> Async::Future<Nt::GroupHonorInfo> override;
    [[nodiscard]] auto groupSignIn(std::int64_t groupId) -> Async::Future<void> override;
    [[nodiscard]] auto requestJoinGroup(std::int64_t groupId, std::string comment) -> Async::Future<void> override;
    [[nodiscard]] auto getGroupShareCardArkJson(std::int64_t groupId) -> Async::Future<std::string> override;
    [[nodiscard]] auto getGroupPendingRequests() -> Async::Future<std::vector<Nt::GroupRequestInfo>> override;
    [[nodiscard]] auto handleGroupRequest(std::string flag, bool approve, std::string reason)
            -> Async::Future<void> override;

    [[nodiscard]] auto getFriendList(bool forceRefresh) -> Async::Future<std::vector<Nt::FriendInfo>> override;
    [[nodiscard]] auto getFriendCategories() -> Async::Future<std::vector<Nt::FriendCategoryInfo>> override;
    [[nodiscard]] auto isBuddy(std::int64_t userUin) -> Async::Future<bool> override;
    [[nodiscard]] auto setFriendRemark(std::int64_t userUin, std::string remark) -> Async::Future<void> override;
    [[nodiscard]] auto setFriendCategory(std::int64_t userUin, std::int32_t categoryId) -> Async::Future<void> override;
    [[nodiscard]] auto addFriendCategory(std::string name) -> Async::Future<void> override;
    [[nodiscard]] auto renameFriendCategory(std::int32_t categoryId, std::string newName)
            -> Async::Future<void> override;
    [[nodiscard]] auto deleteFriendCategory(std::int32_t categoryId) -> Async::Future<void> override;
    [[nodiscard]] auto setFriendTop(std::int64_t userUin, bool isTop) -> Async::Future<void> override;
    [[nodiscard]] auto setFriendSpecialCare(std::int64_t userUin, bool enable) -> Async::Future<void> override;
    [[nodiscard]] auto setFriendMsgNotify(std::int64_t userUin, bool enable) -> Async::Future<void> override;
    [[nodiscard]] auto deleteFriend(std::int64_t userUin, bool block) -> Async::Future<void> override;
    [[nodiscard]] auto sendProfileLike(std::int64_t userUin, std::int32_t times) -> Async::Future<void> override;
    [[nodiscard]] auto isFriendBlacklisted(std::int64_t userUin) -> Async::Future<bool> override;
    [[nodiscard]] auto setFriendBlock(std::int64_t userUin, bool block) -> Async::Future<void> override;
    [[nodiscard]] auto
    requestAddFriend(std::int64_t userUin, std::string message, std::string remark, std::int32_t categoryId)
            -> Async::Future<void> override;
    [[nodiscard]] auto getFriendPendingRequests() -> Async::Future<std::vector<Nt::FriendRequestInfo>> override;
    [[nodiscard]] auto handleFriendRequest(std::string flag, bool approve, std::string remark)
            -> Async::Future<void> override;
    [[nodiscard]] auto getDoubtFriendRequests(std::int32_t count)
            -> Async::Future<std::vector<Nt::FriendRequestInfo>> override;
    [[nodiscard]] auto approveDoubtFriendRequest(std::string flagOrUid, std::string remark)
            -> Async::Future<void> override;
    [[nodiscard]] auto deleteDoubtFriendRequest(std::string flagOrUid) -> Async::Future<void> override;
    [[nodiscard]] auto getFriendShareCardArkJson(std::int64_t userUin) -> Async::Future<std::string> override;

    [[nodiscard]] auto downloadMessageMedia(Nt::Peer     peer,
                                            std::string  msgId,
                                            std::string  elementId,
                                            std::int32_t downloadType,
                                            std::int32_t thumbSize,
                                            std::string  savePath) -> Async::Future<std::string> override;
    [[nodiscard]] auto downloadMediaByToken(std::string token, std::string savePath)
            -> Async::Future<Nt::MediaResourceInfo> override;
    [[nodiscard]] auto uploadFileWithoutMsg(Nt::Peer peer, std::string filePath, std::int32_t bizType)
            -> Async::Future<Nt::MediaResourceInfo> override;
    [[nodiscard]] auto getVideoPlayUrl(Nt::Peer peer, std::string msgId, std::string elementId)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto
    downloadGroupFile(std::int64_t groupId, std::string fileId, std::int32_t busId, std::string savePath)
            -> Async::Future<Nt::MediaResourceInfo> override;
    [[nodiscard]] auto downloadPrivateFile(std::int64_t userUin,
                                           std::string  fileUuid,
                                           std::string  fileName,
                                           std::int64_t fileSize,
                                           std::string  savePath) -> Async::Future<Nt::MediaResourceInfo> override;
    [[nodiscard]] auto
    uploadGroupFile(std::int64_t groupId, std::string file, std::string name, std::string parentFolderId)
            -> Async::Future<Nt::FileUploadResult> override;
    [[nodiscard]] auto uploadPrivateFile(std::int64_t userUin, std::string file, std::string name)
            -> Async::Future<Nt::FileUploadResult> override;
    [[nodiscard]] auto getGroupFiles(std::int64_t groupId, std::string folderId)
            -> Async::Future<Nt::GroupFileListResult> override;
    [[nodiscard]] auto getGroupFileSpace(std::int64_t groupId) -> Async::Future<Nt::GroupFileSpaceInfo> override;
    [[nodiscard]] auto createGroupFolder(std::int64_t groupId, std::string folderName, std::string parentFolderId)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto deleteGroupFolder(std::int64_t groupId, std::string folderId) -> Async::Future<void> override;
    [[nodiscard]] auto renameGroupFolder(std::int64_t groupId, std::string folderId, std::string newName)
            -> Async::Future<void> override;
    [[nodiscard]] auto deleteGroupFile(std::int64_t groupId, std::string fileId, std::int32_t busId)
            -> Async::Future<void> override;
    [[nodiscard]] auto renameGroupFile(std::int64_t groupId,
                                       std::string  fileId,
                                       std::string  parentFolderId,
                                       std::string  newFileName,
                                       std::int32_t busId) -> Async::Future<void> override;
    [[nodiscard]] auto transGroupFile(std::int64_t groupId, std::string fileId) -> Async::Future<void> override;
    [[nodiscard]] auto getGroupFileInfo(std::int64_t groupId, std::string fileId)
            -> Async::Future<std::optional<Nt::GroupFileInfo>> override;
    [[nodiscard]] auto searchGroupFiles(std::vector<std::int64_t> groupIds, std::string keyword, std::int32_t count)
            -> Async::Future<std::vector<Nt::GroupFileInfo>> override;
    [[nodiscard]] auto moveGroupFile(std::int64_t groupId,
                                     std::string  fileId,
                                     std::string  srcFolderId,
                                     std::string  dstFolderId,
                                     std::int32_t busId) -> Async::Future<void> override;
    [[nodiscard]] auto cancelTransferTask(Nt::Peer peer, std::vector<std::string> fileModelIds)
            -> Async::Future<void> override;
    [[nodiscard]] auto translateImage(std::string imageFile, std::string targetLang)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto getRichMediaTempDir(std::string kind) -> Async::Future<std::string> override;
    [[nodiscard]] auto getGroupFileUrl(std::int64_t groupId, std::string fileId, std::int32_t busId)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto getPrivateFileUrl(std::int64_t userUin, std::string fileUuid, std::string fileHash)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto getImageInfo(std::string fileIdOrMd5) -> Async::Future<Nt::MediaResourceInfo> override;
    [[nodiscard]] auto getImageUrl(std::string fileIdOrMd5, bool isGroup) -> Async::Future<std::string> override;
    [[nodiscard]] auto getRecordInfo(std::string fileId, std::string outFormat)
            -> Async::Future<Nt::MediaResourceInfo> override;
    [[nodiscard]] auto getVideoUrl(Nt::Peer peer, std::string msgId) -> Async::Future<std::string> override;
    [[nodiscard]] auto downloadUrl(std::string url, std::string destPath) -> Async::Future<std::string> override;
    [[nodiscard]] auto cleanCache() -> Async::Future<void> override;

    [[nodiscard]] auto getProfileByUin(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserProfile>> override;
    [[nodiscard]] auto getProfileByUid(std::string uid, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserProfile>> override;
    [[nodiscard]] auto resolveUid(std::int64_t userUin) -> Async::Future<std::string> override;
    [[nodiscard]] auto resolveUin(std::string uid) -> Async::Future<std::int64_t> override;
    [[nodiscard]] auto resolveUids(std::vector<std::int64_t> uins)
            -> Async::Future<std::map<std::string, std::string>> override;
    [[nodiscard]] auto resolveUins(std::vector<std::string> uids)
            -> Async::Future<std::map<std::string, std::int64_t>> override;
    [[nodiscard]] auto getCachedUin(std::string_view uid) const noexcept -> std::int64_t override;
    [[nodiscard]] auto getCachedUid(std::int64_t userUin) const -> std::string override;
    [[nodiscard]] auto setSelfProfile(Nt::ProfilePatch patch) -> Async::Future<void> override;
    [[nodiscard]] auto setSelfAvatar(std::string imageFile) -> Async::Future<void> override;
    [[nodiscard]] auto setOnlineStatus(Nt::OnlineStatusInfo status) -> Async::Future<void> override;
    [[nodiscard]] auto getSelfOnlineStatus() -> Async::Future<Nt::UserStatusDetail> override;
    [[nodiscard]] auto getUserOnlineStatus(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<Nt::UserStatusDetail> override;
    [[nodiscard]] auto getOnlineFriendStatuses() -> Async::Future<std::vector<Nt::UserStatusDetail>> override;
    [[nodiscard]] auto setLikeStatus(std::int64_t userUin, std::int32_t businessType, bool like)
            -> Async::Future<void> override;
    [[nodiscard]] auto getUserAvatarPath(std::int64_t userUin, std::int32_t size, bool forceDownload)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto getGroupAvatarPath(std::int64_t groupId, std::int32_t size, bool forceDownload)
            -> Async::Future<std::string> override;

    [[nodiscard]] auto getRecentList(std::int32_t count) -> Async::Future<std::vector<Nt::RecentContactItem>> override;
    [[nodiscard]] auto setRecentPinned(Nt::Peer peer, bool pinned) -> Async::Future<void> override;
    [[nodiscard]] auto deleteRecentContact(Nt::Peer peer) -> Async::Future<void> override;
    [[nodiscard]] auto clearRecentContacts() -> Async::Future<void> override;
    [[nodiscard]] auto getUnreadCount() -> Async::Future<std::int64_t> override;

    [[nodiscard]] auto getFavEmojis(std::int32_t count) -> Async::Future<std::vector<Nt::CustomFaceInfo>> override;
    [[nodiscard]] auto addFavEmoji(std::string imageFile) -> Async::Future<void> override;
    [[nodiscard]] auto deleteFavEmojis(std::vector<std::string> resIds) -> Async::Future<void> override;
    [[nodiscard]] auto fetchSysEmojis() -> Async::Future<std::vector<Nt::BaseEmojiInfo>> override;
    [[nodiscard]] auto downloadBaseEmoji(std::string emojiId) -> Async::Future<std::string> override;
    [[nodiscard]] auto fetchMarketFaceInfo(std::string emojiId, std::string key, std::int32_t emojiPackageId)
            -> Async::Future<Nt::MarketFaceDetail> override;
    [[nodiscard]] auto ocrImage(std::string imageFile) -> Async::Future<Nt::OcrResult> override;
    [[nodiscard]] auto joinDragonEmoji(Nt::Peer peer, std::string msgId, std::int32_t emojiId)
            -> Async::Future<void> override;

    [[nodiscard]] auto searchStranger(std::string keyword) -> Async::Future<std::vector<Nt::SearchUserResult>> override;
    [[nodiscard]] auto searchGroup(std::string keyword) -> Async::Future<std::vector<Nt::SearchGroupResult>> override;
    [[nodiscard]] auto searchLocalInfo(std::string keyword, std::int32_t searchType)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto clearSearchHistory() -> Async::Future<void> override;

    [[nodiscard]] auto getCollectionList(std::int32_t category, std::int32_t count)
            -> Async::Future<std::vector<Nt::CollectionItemSummary>> override;
    [[nodiscard]] auto createTextCollection(std::string text) -> Async::Future<std::string> override;
    [[nodiscard]] auto deleteCollections(std::vector<std::string> cidList) -> Async::Future<void> override;
    [[nodiscard]] auto searchCollections(std::string keyword)
            -> Async::Future<std::vector<Nt::CollectionItemSummary>> override;

    [[nodiscard]] auto getGroupAlbums(std::int64_t groupId) -> Async::Future<std::vector<Nt::GroupAlbumInfo>> override;
    [[nodiscard]] auto createGroupAlbum(std::int64_t groupId, std::string name, std::string desc)
            -> Async::Future<std::string> override;
    [[nodiscard]] auto deleteGroupAlbum(std::int64_t groupId, std::string albumId) -> Async::Future<void> override;
    [[nodiscard]] auto getGroupAlbumMedias(std::int64_t groupId, std::string albumId)
            -> Async::Future<std::vector<Nt::GroupAlbumMediaInfo>> override;
    [[nodiscard]] auto quoteMessageToGroupAlbum(std::int64_t groupId, std::string albumId, std::string msgId)
            -> Async::Future<void> override;

    [[nodiscard]] auto getFileAssistantItems(std::int32_t count)
            -> Async::Future<std::vector<Nt::FileAssistantItem>> override;
    [[nodiscard]] auto downloadFileAssistantItems(std::vector<std::string> fileIds) -> Async::Future<void> override;
    [[nodiscard]] auto deleteFileAssistantItems(std::vector<std::string> fileIds) -> Async::Future<void> override;
    [[nodiscard]] auto cancelFileAssistantAction(std::string fileId) -> Async::Future<void> override;
    [[nodiscard]] auto saveFileAssistantItemAs(std::string fileId, std::string targetDir)
            -> Async::Future<void> override;

    [[nodiscard]] auto getFlashTransferList(std::int32_t sceneType)
            -> Async::Future<std::vector<Nt::FlashTransferFileSet>> override;
    [[nodiscard]] auto getFlashTransferInfo(std::string fileSetId)
            -> Async::Future<std::optional<Nt::FlashTransferFileSet>> override;
    [[nodiscard]] auto getFlashTransferShareLink(std::string fileSetId) -> Async::Future<std::string> override;
    [[nodiscard]] auto startFlashTransferDownload(std::string fileSetId, std::int32_t sceneType)
            -> Async::Future<void> override;

    [[nodiscard]] auto getAutoLoginSwitch() -> Async::Future<bool> override;
    [[nodiscard]] auto setAutoLoginSwitch(bool enable) -> Async::Future<void> override;
    [[nodiscard]] auto loadUnitedConfig(std::string group) -> Async::Future<std::string> override;
    [[nodiscard]] auto isUnitedConfigSwitchOn(std::string group) -> Async::Future<bool> override;

    [[nodiscard]] auto scanStorageCache() -> Async::Future<std::int64_t> override;
    [[nodiscard]] auto clearChatCache(std::vector<Nt::Peer> peers) -> Async::Future<void> override;

    [[nodiscard]] auto getAllRobots() -> Async::Future<std::vector<Nt::RobotFriendInfo>> override;
    [[nodiscard]] auto getRobotFunctions(Nt::Peer peer, std::int64_t robotUin) -> Async::Future<std::string> override;
    [[nodiscard]] auto resetRobotConversation(std::int64_t robotUin) -> Async::Future<void> override;

    [[nodiscard]] auto getGuildSelfProfile() -> Async::Future<Nt::GuildSelfProfile> override;
    [[nodiscard]] auto getGuildList(bool forceRefresh) -> Async::Future<std::vector<Nt::GuildSummaryInfo>> override;
    [[nodiscard]] auto getGuildChannelList(std::string guildId, bool forceRefresh)
            -> Async::Future<std::vector<Nt::GuildChannelInfo>> override;
    [[nodiscard]] auto getGuildUserAvatarPendantUrl(std::string tinyId) -> Async::Future<std::string> override;
    [[nodiscard]] auto getGuildBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds)
            -> Async::Future<std::map<std::string, std::string>> override;
    [[nodiscard]] auto getGuildFullAvatarPendantUrl(std::string avatarPendant) -> Async::Future<std::string> override;

    [[nodiscard]] auto getUserVasInfo(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserVasInfo>> override;
    [[nodiscard]] auto getUserVasInfoByUid(std::string uid, bool forceRefresh)
            -> Async::Future<std::optional<Nt::UserVasInfo>> override;
    [[nodiscard]] auto getBatchUserVasInfo(std::vector<std::int64_t> userUins, bool forceRefresh)
            -> Async::Future<std::vector<Nt::UserVasInfo>> override;
    [[nodiscard]] auto getVipUserData(std::int64_t userUin)
            -> Async::Future<std::optional<Nt::VasVipUserData>> override;
    [[nodiscard]] auto getBatchVipUserData(std::vector<std::int64_t> userUins)
            -> Async::Future<std::vector<Nt::VasVipUserData>> override;
    [[nodiscard]] auto getAvatarPendantResource(std::int64_t pendantId, bool download)
            -> Async::Future<Nt::AvatarPendantResourceInfo> override;
    [[nodiscard]] auto getUserAvatarPendant(std::int64_t userUin, bool forceRefresh)
            -> Async::Future<std::optional<Nt::AvatarPendantResourceInfo>> override;
    [[nodiscard]] auto getBubbleResource(std::int32_t bubbleId, bool download)
            -> Async::Future<Nt::BubbleResourceInfo> override;
    [[nodiscard]] auto
    getNameplateResource(std::int32_t nameplateId, bool isAlphabetDiy, bool preferAvif, bool download)
            -> Async::Future<Nt::NameplateResourceInfo> override;
    [[nodiscard]] auto queryVasMaterialUrls(std::vector<Nt::VasMaterialQueryItem> items)
            -> Async::Future<std::vector<Nt::VasMaterialUrlInfo>> override;
    [[nodiscard]] auto getVasMaterialLocalInfo(std::int64_t bid, std::string scid)
            -> Async::Future<Nt::VasMaterialLocalInfo> override;
    [[nodiscard]] auto downloadVasMaterial(std::int64_t bid, std::string scid, std::string savePath, bool forceUpdate)
            -> Async::Future<Nt::VasMaterialLocalInfo> override;
    [[nodiscard]] auto getSelfVasSettings() -> Async::Future<Nt::SelfVasSettings> override;
    [[nodiscard]] auto getSelfBubbleId() -> Async::Future<std::int32_t> override;
    [[nodiscard]] auto setSelfBubbleId(std::int32_t bubbleId) -> Async::Future<void> override;
    [[nodiscard]] auto setPersonalizedBubbleSwitch(bool enable) -> Async::Future<void> override;
    [[nodiscard]] auto setSelfFontId(std::int32_t fontId) -> Async::Future<void> override;
    [[nodiscard]] auto setUseMyFontSwitch(bool enable) -> Async::Future<void> override;
    [[nodiscard]] auto getZplanAvatarInfo(std::int64_t userUin)
            -> Async::Future<std::optional<Nt::ZplanAvatarInfo>> override;
    [[nodiscard]] auto getBatchZplanAvatarInfos(std::vector<std::int64_t> userUins)
            -> Async::Future<std::vector<Nt::ZplanAvatarInfo>> override;
    [[nodiscard]] auto getAiAvatarCategories(bool forceFetch) -> Async::Future<std::string> override;
    [[nodiscard]] auto getProfileLikeResources(std::vector<std::string> scids)
            -> Async::Future<std::vector<Nt::ProfileLikeResourceInfo>> override;
    [[nodiscard]] auto getCurrentTheme() -> Async::Future<Nt::SkinThemeInfo> override;
    [[nodiscard]] auto getThemeHistory() -> Async::Future<std::vector<Nt::SkinThemeInfo>> override;
    [[nodiscard]] auto getSystemThemes() -> Async::Future<std::vector<Nt::SkinThemeInfo>> override;
    [[nodiscard]] auto getSystemThemePackages() -> Async::Future<std::vector<Nt::SkinPackageInfo>> override;
    [[nodiscard]] auto getTemplateThemes() -> Async::Future<std::vector<Nt::SkinThemeInfo>> override;
    [[nodiscard]] auto setTheme(std::string themeId) -> Async::Future<void> override;
    [[nodiscard]] auto previewTheme(std::string themeId) -> Async::Future<void> override;
    [[nodiscard]] auto setCustomPrimaryColor(std::string themeId, std::string primaryColor)
            -> Async::Future<void> override;
    [[nodiscard]] auto getThemeFromImage(std::string imagePath) -> Async::Future<Nt::SkinThemeInfo> override;
    [[nodiscard]] auto getRecommendAioColors(std::string baseColor, std::int32_t count)
            -> Async::Future<std::vector<std::string>> override;
    [[nodiscard]] auto getRecommendBubbleColors(std::string baseColor, std::int32_t count)
            -> Async::Future<std::vector<std::string>> override;
    [[nodiscard]] auto getGroupUpgradeQuotas(bool forceRefresh) -> Async::Future<Nt::GroupUpgradeQuotaInfo> override;
    [[nodiscard]] auto refreshGroupUpgradeQuotas() -> Async::Future<void> override;
    [[nodiscard]] auto upgradeGroup(std::int64_t groupId, std::int32_t levelType) -> Async::Future<void> override;
    [[nodiscard]] auto getGroupSkinInfo(std::int64_t groupId) -> Async::Future<Nt::GroupSkinInfo> override;

    [[nodiscard]] auto getVersionInfo() const -> Nt::VersionInfo override;
    [[nodiscard]] auto getStatus() const -> Nt::RuntimeStatusInfo override;
    [[nodiscard]] auto getDeviceInfo() const -> Nt::DeviceInfo override;
    [[nodiscard]] auto getServerTimeMs() -> Async::Future<std::int64_t> override;
    [[nodiscard]] auto getMsfStatus() -> Async::Future<std::int32_t> override;
    [[nodiscard]] auto computeFileMd5(std::string filePath) -> Async::Future<std::string> override;
    [[nodiscard]] auto computeFileSha1(std::string filePath) -> Async::Future<std::string> override;
    [[nodiscard]] auto trimWorkingSet() -> Async::Future<void> override;
    [[nodiscard]] auto
    callOidb(std::uint32_t cmd, std::uint32_t serviceType, std::vector<std::uint8_t> body, std::uint32_t timeoutMs)
            -> Async::Future<std::vector<std::uint8_t>> override;
    [[nodiscard]] auto sendMsfRequest(std::string command, std::vector<std::uint8_t> body, std::uint32_t timeoutMs)
            -> Async::Future<std::vector<std::uint8_t>> override;
};

} // namespace CloverNT::Core::NtEngine
