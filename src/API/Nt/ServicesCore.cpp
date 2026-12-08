#include <CloverNT/Core/Nt/Services/ServicesInternal.hpp>

namespace CloverNT::Core::NtEngine {

namespace {
    std::atomic<INtServiceBackend*> gServiceBackend{nullptr};
} // namespace

void setServiceBackend(INtServiceBackend* backend) noexcept {
    gServiceBackend.store(backend, std::memory_order_release);
}

auto getServiceBackend() noexcept -> INtServiceBackend* {
    return gServiceBackend.load(std::memory_order_acquire);
}

} // namespace CloverNT::Core::NtEngine

namespace CloverNT::Nt {

using Detail::backend;
using Detail::noBackendFuture;

auto client() noexcept -> NtClient& {
    static auto* const sClient = new NtClient{};
    return *sClient;
}

bool NtClient::isReady() const noexcept {
    const auto* b = backend();
    return b != nullptr && b->isReady();
}

auto NtClient::invokeKernel(std::string serviceName, std::string methodName, std::string argsJson) const
        -> Async::Future<std::string> {
    if (auto* b = backend()) {
        return b->invokeKernel(std::move(serviceName), std::move(methodName), std::move(argsJson));
    }
    return noBackendFuture<std::string>();
}

auto AuthService::getSelfInfo() const -> Async::Future<AccountInfo> {
    if (auto* b = backend())
        return b->getSelfInfo();
    return noBackendFuture<AccountInfo>();
}

auto AuthService::getLoginState() const -> Async::Future<LoginStateInfo> {
    if (auto* b = backend())
        return b->getLoginState();
    return noBackendFuture<LoginStateInfo>();
}

bool AuthService::isOnline() const noexcept {
    const auto* b = backend();
    return b != nullptr && b->isOnline();
}

auto AuthService::fetchQrCode() const -> Async::Future<QrCodeInfo> {
    if (auto* b = backend())
        return b->fetchQrCode();
    return noBackendFuture<QrCodeInfo>();
}

auto AuthService::startQrPolling() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->startQrPolling();
    return noBackendFuture<void>();
}

auto AuthService::abortQrPolling() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->abortQrPolling();
    return noBackendFuture<void>();
}

auto AuthService::cancelQrLogin() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->cancelQrLogin();
    return noBackendFuture<void>();
}

auto AuthService::loginWithPassword(const std::int64_t uin, std::string passwordMd5Hex) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->loginWithPassword(uin, std::move(passwordMd5Hex));
    return noBackendFuture<void>();
}

auto AuthService::quickLogin(const std::int64_t uin) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->quickLogin(uin);
    return noBackendFuture<void>();
}

auto AuthService::getQuickLoginList() const -> Async::Future<std::vector<QuickLoginAccount>> {
    if (auto* b = backend())
        return b->getQuickLoginList();
    return noBackendFuture<std::vector<QuickLoginAccount>>();
}

auto AuthService::deleteLoginAccount(const std::int64_t uin) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteLoginAccount(uin);
    return noBackendFuture<void>();
}

auto AuthService::resetLoginInfo() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->resetLoginInfo();
    return noBackendFuture<void>();
}

auto AuthService::submitSmsCode(std::string code) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->submitSmsCode(std::move(code));
    return noBackendFuture<void>();
}

auto AuthService::getMachineGuid() const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getMachineGuid();
    return noBackendFuture<std::string>();
}

auto AuthService::setAutoLogin(const bool enable) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setAutoLogin(enable);
    return noBackendFuture<void>();
}

auto AuthService::logout() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->logout();
    return noBackendFuture<void>();
}

auto AuthService::getClientKey() const -> Async::Future<ClientKeyInfo> {
    return client().ticket().forceFetchClientKey();
}

auto AuthService::getWebCredentials(std::string domain) const -> Async::Future<WebCredentials> {
    return client().ticket().getWebCredentials(std::move(domain));
}

auto AuthService::getCookies(std::string domain) const -> Async::Future<std::string> {
    return client().ticket().getCookies(std::move(domain));
}

auto AuthService::getCsrfToken(std::string domain) const -> Async::Future<std::int64_t> {
    return client().ticket().getCsrfToken(std::move(domain));
}

auto AuthService::getSkey() const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getSkey();
    return noBackendFuture<std::string>();
}

auto AuthService::getPskey(std::string domain) const -> Async::Future<std::string> {
    return client().ticket().getPskey(std::move(domain));
}

auto TicketService::forceFetchClientKey() const -> Async::Future<ClientKeyInfo> {
    if (auto* b = backend())
        return b->getClientKey();
    return noBackendFuture<ClientKeyInfo>();
}

auto TicketService::getPskey(std::string domain) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getPskey(std::move(domain));
    return noBackendFuture<std::string>();
}

auto TicketService::getPskeys(std::vector<std::string> domains) const
        -> Async::Future<std::map<std::string, std::string>> {
    if (auto* b = backend())
        return b->getPskeys(std::move(domains));
    return noBackendFuture<std::map<std::string, std::string>>();
}

auto TicketService::getPt4Token(std::string domain) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getPt4Token(std::move(domain));
    return noBackendFuture<std::string>();
}

auto TicketService::getOpenId(const std::int64_t appId, std::string appIdToken) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getOpenId(appId, std::move(appIdToken));
    return noBackendFuture<std::string>();
}

auto TicketService::getThirdPartySig(const std::int32_t sigType, const std::int64_t appId) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getThirdPartySig(sigType, appId);
    return noBackendFuture<std::string>();
}

auto TicketService::getWebCredentials(std::string domain) const -> Async::Future<WebCredentials> {
    if (auto* b = backend())
        return b->getWebCredentials(std::move(domain));
    return noBackendFuture<WebCredentials>();
}

auto TicketService::getCookies(std::string domain) const -> Async::Future<std::string> {
    auto creds = co_await getWebCredentials(std::move(domain));
    if (!creds)
        co_return unexpected(creds.error());
    co_return std::move(creds->cookies);
}

auto TicketService::getCsrfToken(std::string domain) const -> Async::Future<std::int64_t> {
    auto creds = co_await getWebCredentials(std::move(domain));
    if (!creds)
        co_return unexpected(creds.error());
    co_return creds->bkn;
}

auto MsgService::sendMessage(Peer peer, SendableMessage content) const -> Async::Future<SendMessageResult> {
    if (auto* b = backend())
        return b->sendMessage(std::move(peer), std::move(content).take());
    return noBackendFuture<SendMessageResult>();
}

auto MsgService::sendPrivateMessage(const std::int64_t userUin, SendableMessage content) const
        -> Async::Future<SendMessageResult> {
    auto uid = co_await client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return unexpected(makeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("cannot resolve uid for uin {}", userUin)));
    }
    co_return co_await sendMessage(Peer::privatePeer(*uid), std::move(content));
}

auto MsgService::sendGroupMessage(const std::int64_t groupId, SendableMessage content) const
        -> Async::Future<SendMessageResult> {
    return sendMessage(Peer::groupPeer(std::to_string(groupId)), std::move(content));
}

auto MsgService::sendTempMessage(const std::int64_t groupId, const std::int64_t userUin, SendableMessage content) const
        -> Async::Future<SendMessageResult> {
    auto uid = co_await client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return unexpected(makeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("cannot resolve uid for uin {}", userUin)));
    }
    (void) co_await prepareTempChat(groupId, userUin);
    co_return co_await sendMessage(Peer::tempPeer(*uid, std::to_string(groupId)), std::move(content));
}

auto MsgService::prepareTempChat(const std::int64_t groupId, const std::int64_t userUin, std::string peerNickname) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->prepareTempChat(groupId, userUin, std::move(peerNickname));
    return noBackendFuture<void>();
}

auto MsgService::recallMessage(Peer peer, std::string msgId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->recallMessage(std::move(peer), std::move(msgId));
    return noBackendFuture<void>();
}

auto MsgService::recallMessageById(const std::int32_t messageId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->recallMessageById(messageId);
    return noBackendFuture<void>();
}

auto MsgService::recallMessageByRawId(std::string msgId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->recallMessageByRawId(std::move(msgId));
    return noBackendFuture<void>();
}

auto MsgService::deleteMessages(Peer peer, std::vector<std::string> msgIds) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteMessages(std::move(peer), std::move(msgIds));
    return noBackendFuture<void>();
}

auto MsgService::getMessage(Peer peer, std::string msgId) const -> Async::Future<std::optional<MessageRecord>> {
    if (auto* b = backend())
        return b->getMessage(std::move(peer), std::move(msgId));
    return noBackendFuture<std::optional<MessageRecord>>();
}

auto MsgService::getMessageById(const std::int32_t messageId) const -> Async::Future<std::optional<MessageRecord>> {
    if (auto* b = backend())
        return b->getMessageById(messageId);
    return noBackendFuture<std::optional<MessageRecord>>();
}

auto MsgService::getMessageByRawId(std::string msgId) const -> Async::Future<std::optional<MessageRecord>> {
    if (auto* b = backend())
        return b->getMessageByRawId(std::move(msgId));
    return noBackendFuture<std::optional<MessageRecord>>();
}

auto MsgService::getSingleMessageBySeq(Peer peer, const std::int64_t msgSeq) const
        -> Async::Future<std::optional<MessageRecord>> {
    if (auto* b = backend())
        return b->getSingleMessageBySeq(std::move(peer), msgSeq);
    return noBackendFuture<std::optional<MessageRecord>>();
}

auto MsgService::getHistoryMessages(Peer peer, std::string anchorMsgId, const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    if (auto* b = backend())
        return b->getHistoryMessages(std::move(peer), std::move(anchorMsgId), count);
    return noBackendFuture<std::vector<MessageRecord>>();
}

auto MsgService::getGroupHistoryMessages(const std::int64_t groupId,
                                         const std::int64_t startMsgSeq,
                                         const std::int32_t count) const -> Async::Future<std::vector<MessageRecord>> {
    if (auto* b = backend())
        return b->getGroupHistoryMessages(groupId, startMsgSeq, count);
    return noBackendFuture<std::vector<MessageRecord>>();
}

auto MsgService::getFriendHistoryMessages(const std::int64_t userUin,
                                          std::string        anchorMsgId,
                                          const std::int32_t count) const -> Async::Future<std::vector<MessageRecord>> {
    auto uid = co_await client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return std::vector<MessageRecord>{};
    }
    co_return co_await getHistoryMessages(Peer::privatePeer(*uid), std::move(anchorMsgId), count);
}

auto MsgService::getMessagesBySeqAndCount(Peer               peer,
                                          const std::int64_t startMsgSeq,
                                          const std::int32_t count,
                                          const bool         queryDown,
                                          const bool         includeDeleted) const
        -> Async::Future<std::vector<MessageRecord>> {
    if (auto* b = backend()) {
        return b->getMessagesBySeqAndCount(std::move(peer), startMsgSeq, count, queryDown, includeDeleted);
    }
    return noBackendFuture<std::vector<MessageRecord>>();
}

auto MsgService::queryPicOrVideoMessages(Peer peer, std::string anchorMsgId, const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    if (auto* b = backend())
        return b->queryPicOrVideoMessages(std::move(peer), std::move(anchorMsgId), count);
    return noBackendFuture<std::vector<MessageRecord>>();
}

auto MsgService::queryFileMessages(Peer peer, std::string anchorMsgId, const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    if (auto* b = backend())
        return b->queryFileMessages(std::move(peer), std::move(anchorMsgId), count);
    return noBackendFuture<std::vector<MessageRecord>>();
}

auto MsgService::queryFirstMsgSeq(Peer peer, const std::int64_t timestampSec) const -> Async::Future<std::int64_t> {
    if (auto* b = backend())
        return b->queryFirstMsgSeq(std::move(peer), timestampSec);
    return noBackendFuture<std::int64_t>();
}

auto MsgService::setDraft(Peer peer, SendableMessage content) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setDraft(std::move(peer), std::move(content).take());
    return noBackendFuture<void>();
}

auto MsgService::getDraft(Peer peer) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getDraft(std::move(peer));
    return noBackendFuture<std::string>();
}

auto MsgService::deleteDraft(Peer peer) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteDraft(std::move(peer));
    return noBackendFuture<void>();
}

auto MsgService::forwardMessage(Peer srcPeer, Peer dstPeer, std::vector<std::string> msgIds) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->forwardMessage(std::move(srcPeer), std::move(dstPeer), std::move(msgIds));
    return noBackendFuture<void>();
}

auto MsgService::forwardMessageWithComment(Peer                     srcPeer,
                                           Peer                     dstPeer,
                                           std::vector<std::string> msgIds,
                                           SendableMessage          comment) const -> Async::Future<void> {
    if (auto* b = backend()) {
        return b->forwardMessageWithComment(
                std::move(srcPeer), std::move(dstPeer), std::move(msgIds), std::move(comment).take());
    }
    return noBackendFuture<void>();
}

auto MsgService::sendForwardNodes(Peer                     peer,
                                  std::vector<ForwardNode> nodes,
                                  std::string              prompt,
                                  std::string              summary,
                                  std::string              source) const -> Async::Future<SendMessageResult> {
    if (auto* b = backend()) {
        return b->sendForwardNodes(
                std::move(peer), std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
    }
    return noBackendFuture<SendMessageResult>();
}

auto MsgService::sendGroupForwardMessage(const std::int64_t       groupId,
                                         std::vector<ForwardNode> nodes,
                                         std::string              prompt,
                                         std::string              summary,
                                         std::string              source) const -> Async::Future<SendMessageResult> {
    return sendForwardNodes(Peer::groupPeer(std::to_string(groupId)),
                            std::move(nodes),
                            std::move(prompt),
                            std::move(summary),
                            std::move(source));
}

auto MsgService::sendPrivateForwardMessage(const std::int64_t       userUin,
                                           std::vector<ForwardNode> nodes,
                                           std::string              prompt,
                                           std::string              summary,
                                           std::string              source) const -> Async::Future<SendMessageResult> {
    auto uid = co_await client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return unexpected(makeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("cannot resolve uid for uin {}", userUin)));
    }
    co_return co_await sendForwardNodes(
            Peer::privatePeer(*uid), std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
}

auto MsgService::getForwardMessages(std::string resId) const -> Async::Future<std::vector<ForwardMessageItem>> {
    if (auto* b = backend())
        return b->getForwardMessages(std::move(resId));
    return noBackendFuture<std::vector<ForwardMessageItem>>();
}

auto MsgService::fetchLongMsg(Peer peer, std::string msgId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->fetchLongMsg(std::move(peer), std::move(msgId));
    return noBackendFuture<void>();
}

auto MsgService::addLocalRecordMessage(Peer peer, SendableMessage content) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->addLocalRecordMessage(std::move(peer), std::move(content).take());
    return noBackendFuture<void>();
}

auto MsgService::setEmojiLike(Peer peer, std::string msgId, std::string emojiId, const bool set) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->setEmojiLike(std::move(peer), std::move(msgId), std::move(emojiId), set);
    return noBackendFuture<void>();
}

auto MsgService::setEmojiLikeById(const std::int32_t messageId, std::string emojiId, const bool set) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->setEmojiLikeById(messageId, std::move(emojiId), set);
    return noBackendFuture<void>();
}

auto MsgService::getEmojiLikesList(Peer               peer,
                                   const std::int64_t msgSeq,
                                   std::string        emojiId,
                                   const std::int32_t count) const -> Async::Future<std::vector<EmojiLikeUserInfo>> {
    if (auto* b = backend())
        return b->getEmojiLikesList(std::move(peer), msgSeq, std::move(emojiId), count);
    return noBackendFuture<std::vector<EmojiLikeUserInfo>>();
}

auto MsgService::markPeerRead(Peer peer) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->markPeerRead(std::move(peer));
    return noBackendFuture<void>();
}

auto MsgService::markAllRead() const -> Async::Future<void> {
    if (auto* b = backend())
        return b->markAllRead();
    return noBackendFuture<void>();
}

auto MsgService::sendFriendPoke(const std::int64_t userUin) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->sendPoke(userUin, 0);
    return noBackendFuture<void>();
}

auto MsgService::sendGroupPoke(const std::int64_t groupId, const std::int64_t targetUin) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->sendPoke(targetUin, groupId);
    return noBackendFuture<void>();
}

auto MsgService::recallPoke(Peer peer, std::string msgId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->recallPoke(std::move(peer), std::move(msgId));
    return noBackendFuture<void>();
}

auto MsgService::sendTypingStatus(const std::int64_t userUin, const bool typing) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->sendTypingStatus(userUin, typing);
    return noBackendFuture<void>();
}

auto MsgService::translateVoiceToText(Peer peer, std::string msgId) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->translateVoiceToText(std::move(peer), std::move(msgId));
    return noBackendFuture<std::string>();
}

auto MsgService::fetchUrlInfo(std::vector<std::string> urls) const -> Async::Future<std::vector<UrlPreviewInfo>> {
    if (auto* b = backend())
        return b->fetchUrlInfo(std::move(urls));
    return noBackendFuture<std::vector<UrlPreviewInfo>>();
}

auto RichMediaService::downloadMessageMedia(Peer               peer,
                                            std::string        msgId,
                                            std::string        elementId,
                                            const std::int32_t downloadType,
                                            const std::int32_t thumbSize,
                                            std::string        savePath) const -> Async::Future<std::string> {
    if (auto* b = backend()) {
        return b->downloadMessageMedia(
                std::move(peer), std::move(msgId), std::move(elementId), downloadType, thumbSize, std::move(savePath));
    }
    return noBackendFuture<std::string>();
}

auto RichMediaService::downloadMediaByToken(std::string token, std::string savePath) const
        -> Async::Future<MediaResourceInfo> {
    if (auto* b = backend())
        return b->downloadMediaByToken(std::move(token), std::move(savePath));
    return noBackendFuture<MediaResourceInfo>();
}

auto RichMediaService::uploadFileWithoutMsg(Peer peer, std::string filePath, const std::int32_t bizType) const
        -> Async::Future<MediaResourceInfo> {
    if (auto* b = backend())
        return b->uploadFileWithoutMsg(std::move(peer), std::move(filePath), bizType);
    return noBackendFuture<MediaResourceInfo>();
}

auto RichMediaService::getVideoPlayUrl(Peer peer, std::string msgId, std::string elementId) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getVideoPlayUrl(std::move(peer), std::move(msgId), std::move(elementId));
    return noBackendFuture<std::string>();
}

auto RichMediaService::downloadGroupFile(const std::int64_t groupId,
                                         std::string        fileId,
                                         const std::int32_t busId,
                                         std::string        savePath) const -> Async::Future<MediaResourceInfo> {
    if (auto* b = backend())
        return b->downloadGroupFile(groupId, std::move(fileId), busId, std::move(savePath));
    return noBackendFuture<MediaResourceInfo>();
}

auto RichMediaService::downloadPrivateFile(const std::int64_t userUin,
                                           std::string        fileUuid,
                                           std::string        fileName,
                                           const std::int64_t fileSize,
                                           std::string        savePath) const -> Async::Future<MediaResourceInfo> {
    if (auto* b = backend()) {
        return b->downloadPrivateFile(userUin, std::move(fileUuid), std::move(fileName), fileSize, std::move(savePath));
    }
    return noBackendFuture<MediaResourceInfo>();
}

auto RichMediaService::renameGroupFile(const std::int64_t groupId,
                                       std::string        fileId,
                                       std::string        parentFolderId,
                                       std::string        newFileName,
                                       const std::int32_t busId) const -> Async::Future<void> {
    if (auto* b = backend()) {
        return b->renameGroupFile(groupId, std::move(fileId), std::move(parentFolderId), std::move(newFileName), busId);
    }
    return noBackendFuture<void>();
}

auto RichMediaService::transGroupFile(const std::int64_t groupId, std::string fileId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->transGroupFile(groupId, std::move(fileId));
    return noBackendFuture<void>();
}

auto RichMediaService::getGroupFileInfo(const std::int64_t groupId, std::string fileId) const
        -> Async::Future<std::optional<GroupFileInfo>> {
    if (auto* b = backend())
        return b->getGroupFileInfo(groupId, std::move(fileId));
    return noBackendFuture<std::optional<GroupFileInfo>>();
}

auto RichMediaService::searchGroupFiles(std::vector<std::int64_t> groupIds,
                                        std::string               keyword,
                                        const std::int32_t count) const -> Async::Future<std::vector<GroupFileInfo>> {
    if (auto* b = backend())
        return b->searchGroupFiles(std::move(groupIds), std::move(keyword), count);
    return noBackendFuture<std::vector<GroupFileInfo>>();
}

auto RichMediaService::cancelTransferTask(Peer peer, std::vector<std::string> fileModelIds) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->cancelTransferTask(std::move(peer), std::move(fileModelIds));
    return noBackendFuture<void>();
}

auto RichMediaService::translateImage(std::string imageFile, std::string targetLang) const
        -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->translateImage(std::move(imageFile), std::move(targetLang));
    return noBackendFuture<std::string>();
}

auto RichMediaService::getTempDir(std::string kind) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getRichMediaTempDir(std::move(kind));
    return noBackendFuture<std::string>();
}


auto GroupService::getList(const bool forceRefresh) const -> Async::Future<std::vector<GroupInfo>> {
    if (auto* b = backend())
        return b->getGroupList(forceRefresh);
    return noBackendFuture<std::vector<GroupInfo>>();
}

auto GroupService::getInfo(const std::int64_t groupId, const bool forceRefresh) const
        -> Async::Future<std::optional<GroupInfo>> {
    if (auto* b = backend())
        return b->getGroupInfo(groupId, forceRefresh);
    return noBackendFuture<std::optional<GroupInfo>>();
}

auto GroupService::getMemberList(const std::int64_t groupId, const bool forceRefresh) const
        -> Async::Future<std::vector<GroupMemberInfo>> {
    if (auto* b = backend())
        return b->getGroupMemberList(groupId, forceRefresh);
    return noBackendFuture<std::vector<GroupMemberInfo>>();
}

auto GroupService::getMemberInfo(const std::int64_t groupId, const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<GroupMemberInfo>> {
    if (auto* b = backend())
        return b->getGroupMemberInfo(groupId, userUin, forceRefresh);
    return noBackendFuture<std::optional<GroupMemberInfo>>();
}

auto GroupService::searchMembers(const std::int64_t groupId, std::string keyword) const
        -> Async::Future<std::vector<GroupMemberInfo>> {
    if (auto* b = backend())
        return b->searchGroupMembers(groupId, std::move(keyword));
    return noBackendFuture<std::vector<GroupMemberInfo>>();
}

auto GroupService::getShutUpMemberList(const std::int64_t groupId) const
        -> Async::Future<std::vector<GroupMemberInfo>> {
    if (auto* b = backend())
        return b->getGroupShutUpMemberList(groupId);
    return noBackendFuture<std::vector<GroupMemberInfo>>();
}

auto GroupService::getRemainAtAllCount(const std::int64_t groupId) const -> Async::Future<GroupAtAllRemainInfo> {
    if (auto* b = backend())
        return b->getGroupRemainAtAllCount(groupId);
    return noBackendFuture<GroupAtAllRemainInfo>();
}

auto GroupService::kickMember(const std::int64_t groupId,
                              const std::int64_t userUin,
                              const bool         rejectAddAgain,
                              std::string        reason) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->kickGroupMember(groupId, userUin, rejectAddAgain, std::move(reason));
    return noBackendFuture<void>();
}

auto GroupService::muteMember(const std::int64_t groupId,
                              const std::int64_t userUin,
                              const std::int32_t durationSeconds) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->muteGroupMember(groupId, userUin, durationSeconds);
    return noBackendFuture<void>();
}

auto GroupService::muteAll(const std::int64_t groupId, const bool enable) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->muteGroupAll(groupId, enable);
    return noBackendFuture<void>();
}

auto GroupService::setAdmin(const std::int64_t groupId, const std::int64_t userUin, const bool enable) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupAdmin(groupId, userUin, enable);
    return noBackendFuture<void>();
}

auto GroupService::transferGroup(const std::int64_t groupId, const std::int64_t targetUin) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->transferGroup(groupId, targetUin);
    return noBackendFuture<void>();
}

auto GroupService::setCard(const std::int64_t groupId, const std::int64_t userUin, std::string card) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupCard(groupId, userUin, std::move(card));
    return noBackendFuture<void>();
}

auto GroupService::setSpecialTitle(const std::int64_t groupId,
                                   const std::int64_t userUin,
                                   std::string        specialTitle,
                                   const std::int64_t durationSeconds) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupSpecialTitle(groupId, userUin, std::move(specialTitle), durationSeconds);
    return noBackendFuture<void>();
}

auto GroupService::setIdentityTitleInfo(const std::int64_t groupId,
                                        const std::int64_t userUin,
                                        const std::int32_t titleId,
                                        std::string        titleText) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupIdentityTitleInfo(groupId, userUin, titleId, std::move(titleText));
    return noBackendFuture<void>();
}

auto GroupService::setName(const std::int64_t groupId, std::string groupName) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupName(groupId, std::move(groupName));
    return noBackendFuture<void>();
}

auto GroupService::setRemark(const std::int64_t groupId, std::string remark) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupRemark(groupId, std::move(remark));
    return noBackendFuture<void>();
}

auto GroupService::setMsgMask(const std::int64_t groupId, const std::int32_t maskType) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupMsgMask(groupId, maskType);
    return noBackendFuture<void>();
}

auto GroupService::setTop(const std::int64_t groupId, const bool isTop) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupTop(groupId, isTop);
    return noBackendFuture<void>();
}

auto GroupService::setAvatar(const std::int64_t groupId, std::string imageFile) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupAvatar(groupId, std::move(imageFile));
    return noBackendFuture<void>();
}

auto GroupService::quit(const std::int64_t groupId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->quitGroup(groupId);
    return noBackendFuture<void>();
}

auto GroupService::dismiss(const std::int64_t groupId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->dismissGroup(groupId);
    return noBackendFuture<void>();
}

auto GroupService::getAnnouncements(const std::int64_t groupId) const
        -> Async::Future<std::vector<GroupAnnouncementInfo>> {
    if (auto* b = backend())
        return b->getGroupAnnouncements(groupId);
    return noBackendFuture<std::vector<GroupAnnouncementInfo>>();
}

auto GroupService::sendAnnouncement(const std::int64_t groupId,
                                    std::string        content,
                                    std::string        imageFile,
                                    const bool         pinned) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->sendGroupAnnouncement(groupId, std::move(content), std::move(imageFile), pinned);
    return noBackendFuture<std::string>();
}

auto GroupService::deleteAnnouncement(const std::int64_t groupId, std::string noticeId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteGroupAnnouncement(groupId, std::move(noticeId));
    return noBackendFuture<void>();
}

auto GroupService::getEssenceMessages(const std::int64_t groupId) const
        -> Async::Future<std::vector<GroupEssenceMessage>> {
    if (auto* b = backend())
        return b->getGroupEssenceMessages(groupId);
    return noBackendFuture<std::vector<GroupEssenceMessage>>();
}

auto GroupService::addEssenceMessage(const std::int64_t groupId, const std::int32_t messageId) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupEssenceMessage(groupId, messageId, true);
    return noBackendFuture<void>();
}

auto GroupService::removeEssenceMessage(const std::int64_t groupId, const std::int32_t messageId) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->setGroupEssenceMessage(groupId, messageId, false);
    return noBackendFuture<void>();
}

auto GroupService::getHonorInfo(const std::int64_t groupId, std::string type) const -> Async::Future<GroupHonorInfo> {
    if (auto* b = backend())
        return b->getGroupHonorInfo(groupId, std::move(type));
    return noBackendFuture<GroupHonorInfo>();
}

auto GroupService::signIn(const std::int64_t groupId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->groupSignIn(groupId);
    return noBackendFuture<void>();
}

auto GroupService::requestJoinGroup(const std::int64_t groupId, std::string comment) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->requestJoinGroup(groupId, std::move(comment));
    return noBackendFuture<void>();
}

auto GroupService::getShareCardArkJson(const std::int64_t groupId) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getGroupShareCardArkJson(groupId);
    return noBackendFuture<std::string>();
}

auto GroupService::getPendingRequests() const -> Async::Future<std::vector<GroupRequestInfo>> {
    if (auto* b = backend())
        return b->getGroupPendingRequests();
    return noBackendFuture<std::vector<GroupRequestInfo>>();
}

auto GroupService::handleRequest(std::string flag, const bool approve, std::string reason) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->handleGroupRequest(std::move(flag), approve, std::move(reason));
    return noBackendFuture<void>();
}

auto FriendService::getList(const bool forceRefresh) const -> Async::Future<std::vector<FriendInfo>> {
    if (auto* b = backend())
        return b->getFriendList(forceRefresh);
    return noBackendFuture<std::vector<FriendInfo>>();
}

auto FriendService::getCategories() const -> Async::Future<std::vector<FriendCategoryInfo>> {
    if (auto* b = backend())
        return b->getFriendCategories();
    return noBackendFuture<std::vector<FriendCategoryInfo>>();
}

auto FriendService::getByUin(const std::int64_t userUin) const -> Async::Future<std::optional<FriendInfo>> {
    auto list = co_await getList(false);
    if (!list)
        co_return unexpected(list.error());
    for (auto& f: *list) {
        if (f.uin == userUin)
            co_return std::move(f);
    }
    co_return std::nullopt;
}

auto FriendService::isBuddy(const std::int64_t userUin) const -> Async::Future<bool> {
    if (auto* b = backend())
        return b->isBuddy(userUin);
    return noBackendFuture<bool>();
}

auto FriendService::setRemark(const std::int64_t userUin, std::string remark) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setFriendRemark(userUin, std::move(remark));
    return noBackendFuture<void>();
}

auto FriendService::setCategory(const std::int64_t userUin, const std::int32_t categoryId) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->setFriendCategory(userUin, categoryId);
    return noBackendFuture<void>();
}

auto FriendService::addCategory(std::string name) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->addFriendCategory(std::move(name));
    return noBackendFuture<void>();
}

auto FriendService::renameCategory(const std::int32_t categoryId, std::string newName) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->renameFriendCategory(categoryId, std::move(newName));
    return noBackendFuture<void>();
}

auto FriendService::deleteCategory(const std::int32_t categoryId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteFriendCategory(categoryId);
    return noBackendFuture<void>();
}

auto FriendService::setTop(const std::int64_t userUin, const bool isTop) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setFriendTop(userUin, isTop);
    return noBackendFuture<void>();
}

auto FriendService::setSpecialCare(const std::int64_t userUin, const bool enable) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setFriendSpecialCare(userUin, enable);
    return noBackendFuture<void>();
}

auto FriendService::setMsgNotify(const std::int64_t userUin, const bool enable) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setFriendMsgNotify(userUin, enable);
    return noBackendFuture<void>();
}

auto FriendService::deleteFriend(const std::int64_t userUin, const bool block) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteFriend(userUin, block);
    return noBackendFuture<void>();
}

auto FriendService::sendLike(const std::int64_t userUin, const std::int32_t times) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->sendProfileLike(userUin, times);
    return noBackendFuture<void>();
}

auto FriendService::sendPoke(const std::int64_t userUin) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->sendPoke(userUin, 0);
    return noBackendFuture<void>();
}

auto FriendService::isBlacklisted(const std::int64_t userUin) const -> Async::Future<bool> {
    if (auto* b = backend())
        return b->isFriendBlacklisted(userUin);
    return noBackendFuture<bool>();
}

auto FriendService::setBlock(const std::int64_t userUin, const bool block) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->setFriendBlock(userUin, block);
    return noBackendFuture<void>();
}

auto FriendService::requestAddFriend(const std::int64_t userUin,
                                     std::string        message,
                                     std::string        remark,
                                     const std::int32_t categoryId) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->requestAddFriend(userUin, std::move(message), std::move(remark), categoryId);
    return noBackendFuture<void>();
}

auto FriendService::getPendingRequests() const -> Async::Future<std::vector<FriendRequestInfo>> {
    if (auto* b = backend())
        return b->getFriendPendingRequests();
    return noBackendFuture<std::vector<FriendRequestInfo>>();
}

auto FriendService::handleRequest(std::string flag, const bool approve, std::string remark) const
        -> Async::Future<void> {
    if (auto* b = backend())
        return b->handleFriendRequest(std::move(flag), approve, std::move(remark));
    return noBackendFuture<void>();
}

auto FriendService::getDoubtPendingRequests(const std::int32_t count) const
        -> Async::Future<std::vector<FriendRequestInfo>> {
    if (auto* b = backend())
        return b->getDoubtFriendRequests(count);
    return noBackendFuture<std::vector<FriendRequestInfo>>();
}

auto FriendService::approveDoubtRequest(std::string flagOrUid, std::string remark) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->approveDoubtFriendRequest(std::move(flagOrUid), std::move(remark));
    return noBackendFuture<void>();
}

auto FriendService::deleteDoubtRequest(std::string flagOrUid) const -> Async::Future<void> {
    if (auto* b = backend())
        return b->deleteDoubtFriendRequest(std::move(flagOrUid));
    return noBackendFuture<void>();
}

auto FriendService::getShareCardArkJson(const std::int64_t userUin) const -> Async::Future<std::string> {
    if (auto* b = backend())
        return b->getFriendShareCardArkJson(userUin);
    return noBackendFuture<std::string>();
}

} // namespace CloverNT::Nt
