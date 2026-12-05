#include <CloverNT/Core/Bindings/Nt/MsgBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtMsgApi::sendMessage(Nt::Peer peer, SendableParam content) const -> Alka::Promise<Nt::SendMessageResult> {
    return futureToJsPromise(Nt::client().msg().sendMessage(std::move(peer), std::move(content.segments)));
}

auto NtMsgApi::sendPrivateMessage(const UinParam userUin, SendableParam content) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return futureToJsPromise(Nt::client().msg().sendPrivateMessage(userUin.value, std::move(content.segments)));
}

auto NtMsgApi::sendGroupMessage(const UinParam groupId, SendableParam content) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return futureToJsPromise(Nt::client().msg().sendGroupMessage(groupId.value, std::move(content.segments)));
}

auto NtMsgApi::sendTempMessage(const UinParam groupId, const UinParam userUin, SendableParam content) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return futureToJsPromise(
            Nt::client().msg().sendTempMessage(groupId.value, userUin.value, std::move(content.segments)));
}

auto NtMsgApi::prepareTempChat(const UinParam             groupId,
                               const UinParam             userUin,
                               std::optional<std::string> peerNickname) const -> Alka::Promise<> {
    return futureToJsPromise(
            Nt::client().msg().prepareTempChat(groupId.value, userUin.value, peerNickname.value_or("")));
}

auto NtMsgApi::recallMessage(Nt::Peer peer, std::string msgId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().recallMessage(std::move(peer), std::move(msgId)));
}

auto NtMsgApi::recallMessageById(const std::int32_t messageId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().recallMessageById(messageId));
}

auto NtMsgApi::recallMessageByRawId(std::string msgId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().recallMessageByRawId(std::move(msgId)));
}

auto NtMsgApi::deleteMessages(Nt::Peer peer, std::vector<std::string> msgIds) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().deleteMessages(std::move(peer), std::move(msgIds)));
}

auto NtMsgApi::getMessage(Nt::Peer peer, std::string msgId) const -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return futureToJsPromise(Nt::client().msg().getMessage(std::move(peer), std::move(msgId)));
}

auto NtMsgApi::getMessageById(const std::int32_t messageId) const -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return futureToJsPromise(Nt::client().msg().getMessageById(messageId));
}

auto NtMsgApi::getMessageByRawId(std::string msgId) const -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return futureToJsPromise(Nt::client().msg().getMessageByRawId(std::move(msgId)));
}

auto NtMsgApi::getSingleMessageBySeq(Nt::Peer peer, const std::int64_t msgSeq) const
        -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return futureToJsPromise(Nt::client().msg().getSingleMessageBySeq(std::move(peer), msgSeq));
}

auto NtMsgApi::getHistoryMessages(Nt::Peer                    peer,
                                  std::optional<std::string>  anchorMsgId,
                                  std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return futureToJsPromise(
            Nt::client().msg().getHistoryMessages(std::move(peer), anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMsgApi::getGroupHistoryMessages(const UinParam              groupId,
                                       std::optional<std::int64_t> startMsgSeq,
                                       std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return futureToJsPromise(
            Nt::client().msg().getGroupHistoryMessages(groupId.value, startMsgSeq.value_or(0), count.value_or(20)));
}

auto NtMsgApi::getFriendHistoryMessages(const UinParam              userUin,
                                        std::optional<std::string>  anchorMsgId,
                                        std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return futureToJsPromise(
            Nt::client().msg().getFriendHistoryMessages(userUin.value, anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMsgApi::getMessagesBySeqAndCount(Nt::Peer                    peer,
                                        const std::int64_t          startMsgSeq,
                                        std::optional<std::int32_t> count,
                                        std::optional<bool>         queryDown,
                                        std::optional<bool>         includeDeleted) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return futureToJsPromise(Nt::client().msg().getMessagesBySeqAndCount(std::move(peer),
                                                                         startMsgSeq,
                                                                         count.value_or(20),
                                                                         queryDown.value_or(true),
                                                                         includeDeleted.value_or(false)));
}

auto NtMsgApi::queryPicOrVideoMessages(Nt::Peer                    peer,
                                       std::optional<std::string>  anchorMsgId,
                                       std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return futureToJsPromise(
            Nt::client().msg().queryPicOrVideoMessages(std::move(peer), anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMsgApi::queryFileMessages(Nt::Peer                    peer,
                                 std::optional<std::string>  anchorMsgId,
                                 std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return futureToJsPromise(
            Nt::client().msg().queryFileMessages(std::move(peer), anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMsgApi::queryFirstMsgSeq(Nt::Peer peer, const std::int64_t timestampSec) const -> Alka::Promise<std::int64_t> {
    return futureToJsPromise(Nt::client().msg().queryFirstMsgSeq(std::move(peer), timestampSec));
}

auto NtMsgApi::setDraft(Nt::Peer peer, SendableParam content) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().setDraft(std::move(peer), std::move(content.segments)));
}

auto NtMsgApi::getDraft(Nt::Peer peer) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().msg().getDraft(std::move(peer)));
}

auto NtMsgApi::deleteDraft(Nt::Peer peer) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().deleteDraft(std::move(peer)));
}

auto NtMsgApi::forwardMessage(Nt::Peer srcPeer, Nt::Peer dstPeer, std::vector<std::string> msgIds) const
        -> Alka::Promise<> {
    return futureToJsPromise(
            Nt::client().msg().forwardMessage(std::move(srcPeer), std::move(dstPeer), std::move(msgIds)));
}

auto NtMsgApi::forwardMessageWithComment(Nt::Peer                 srcPeer,
                                         Nt::Peer                 dstPeer,
                                         std::vector<std::string> msgIds,
                                         SendableParam            comment) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().forwardMessageWithComment(
            std::move(srcPeer), std::move(dstPeer), std::move(msgIds), std::move(comment.segments)));
}

auto NtMsgApi::sendForwardNodes(Nt::Peer                     peer,
                                std::vector<Nt::ForwardNode> nodes,
                                std::optional<std::string>   prompt,
                                std::optional<std::string>   summary,
                                std::optional<std::string>   source) const -> Alka::Promise<Nt::SendMessageResult> {
    return futureToJsPromise(Nt::client().msg().sendForwardNodes(
            std::move(peer), std::move(nodes), prompt.value_or(""), summary.value_or(""), source.value_or("")));
}

auto NtMsgApi::sendGroupForwardMessage(const UinParam               groupId,
                                       std::vector<Nt::ForwardNode> nodes,
                                       std::optional<std::string>   prompt,
                                       std::optional<std::string>   summary,
                                       std::optional<std::string>   source) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return futureToJsPromise(Nt::client().msg().sendGroupForwardMessage(
            groupId.value, std::move(nodes), prompt.value_or(""), summary.value_or(""), source.value_or("")));
}

auto NtMsgApi::sendPrivateForwardMessage(const UinParam               userUin,
                                         std::vector<Nt::ForwardNode> nodes,
                                         std::optional<std::string>   prompt,
                                         std::optional<std::string>   summary,
                                         std::optional<std::string>   source) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return futureToJsPromise(Nt::client().msg().sendPrivateForwardMessage(
            userUin.value, std::move(nodes), prompt.value_or(""), summary.value_or(""), source.value_or("")));
}

auto NtMsgApi::getForwardMessages(std::string resId) const -> Alka::Promise<std::vector<Nt::ForwardMessageItem>> {
    return futureToJsPromise(Nt::client().msg().getForwardMessages(std::move(resId)));
}

auto NtMsgApi::fetchLongMsg(Nt::Peer peer, std::string msgId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().fetchLongMsg(std::move(peer), std::move(msgId)));
}

auto NtMsgApi::addLocalRecordMessage(Nt::Peer peer, SendableParam content) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().addLocalRecordMessage(std::move(peer), std::move(content.segments)));
}

auto NtMsgApi::setEmojiLike(Nt::Peer peer, std::string msgId, std::string emojiId, std::optional<bool> set) const
        -> Alka::Promise<> {
    return futureToJsPromise(
            Nt::client().msg().setEmojiLike(std::move(peer), std::move(msgId), std::move(emojiId), set.value_or(true)));
}

auto NtMsgApi::setEmojiLikeById(const std::int32_t messageId, std::string emojiId, std::optional<bool> set) const
        -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().setEmojiLikeById(messageId, std::move(emojiId), set.value_or(true)));
}

auto NtMsgApi::getEmojiLikesList(Nt::Peer                    peer,
                                 const std::int64_t          msgSeq,
                                 std::string                 emojiId,
                                 std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::EmojiLikeUserInfo>> {
    return futureToJsPromise(
            Nt::client().msg().getEmojiLikesList(std::move(peer), msgSeq, std::move(emojiId), count.value_or(50)));
}

auto NtMsgApi::markPeerRead(Nt::Peer peer) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().markPeerRead(std::move(peer)));
}

auto NtMsgApi::markAllRead() const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().markAllRead());
}

auto NtMsgApi::sendFriendPoke(const UinParam userUin) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().sendFriendPoke(userUin.value));
}

auto NtMsgApi::sendGroupPoke(const UinParam groupId, const UinParam targetUin) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().sendGroupPoke(groupId.value, targetUin.value));
}

auto NtMsgApi::recallPoke(Nt::Peer peer, std::string msgId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().recallPoke(std::move(peer), std::move(msgId)));
}

auto NtMsgApi::sendTypingStatus(const UinParam userUin, std::optional<bool> typing) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().msg().sendTypingStatus(userUin.value, typing.value_or(true)));
}

auto NtMsgApi::translateVoiceToText(Nt::Peer peer, std::string msgId) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().msg().translateVoiceToText(std::move(peer), std::move(msgId)));
}

auto NtMsgApi::fetchUrlInfo(std::vector<std::string> urls) const -> Alka::Promise<std::vector<Nt::UrlPreviewInfo>> {
    return futureToJsPromise(Nt::client().msg().fetchUrlInfo(std::move(urls)));
}

} // namespace CloverNT::Core::Modules::bridge
