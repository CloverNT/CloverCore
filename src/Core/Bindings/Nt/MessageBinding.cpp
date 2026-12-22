#include <CloverNT/Core/Bindings/Nt/MessageBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtMessageApi::sendMessage(Nt::Peer peer, SendableParam content) const -> Alka::Promise<Nt::SendMessageResult> {
    return FutureToJsPromise(Nt::Client().message().sendMessage(std::move(peer), std::move(content.segments)));
}

auto NtMessageApi::sendPrivateMessage(const UinParam userUin, SendableParam content) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return FutureToJsPromise(Nt::Client().message().sendPrivateMessage(userUin.value, std::move(content.segments)));
}

auto NtMessageApi::sendGroupMessage(const UinParam groupId, SendableParam content) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return FutureToJsPromise(Nt::Client().message().sendGroupMessage(groupId.value, std::move(content.segments)));
}

auto NtMessageApi::sendTempMessage(const UinParam groupId, const UinParam userUin, SendableParam content) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return FutureToJsPromise(
            Nt::Client().message().sendTempMessage(groupId.value, userUin.value, std::move(content.segments)));
}

auto NtMessageApi::prepareTempChat(const UinParam             groupId,
                                   const UinParam             userUin,
                                   std::optional<std::string> peerNickname) const -> Alka::Promise<> {
    return FutureToJsPromise(
            Nt::Client().message().prepareTempChat(groupId.value, userUin.value, peerNickname.value_or("")));
}

auto NtMessageApi::recallMessage(Nt::Peer peer, std::string msgId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().recallMessage(std::move(peer), std::move(msgId)));
}

auto NtMessageApi::recallMessageById(const std::int32_t messageId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().recallMessageById(messageId));
}

auto NtMessageApi::recallMessageByRawId(std::string msgId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().recallMessageByRawId(std::move(msgId)));
}

auto NtMessageApi::deleteMessages(Nt::Peer peer, std::vector<std::string> msgIds) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().deleteMessages(std::move(peer), std::move(msgIds)));
}

auto NtMessageApi::getMessage(Nt::Peer peer, std::string msgId) const
        -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return FutureToJsPromise(Nt::Client().message().getMessage(std::move(peer), std::move(msgId)));
}

auto NtMessageApi::getMessageById(const std::int32_t messageId) const
        -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return FutureToJsPromise(Nt::Client().message().getMessageById(messageId));
}

auto NtMessageApi::getMessageByRawId(std::string msgId) const -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return FutureToJsPromise(Nt::Client().message().getMessageByRawId(std::move(msgId)));
}

auto NtMessageApi::getSingleMessageBySeq(Nt::Peer peer, const std::int64_t msgSeq) const
        -> Alka::Promise<std::optional<Nt::MessageRecord>> {
    return FutureToJsPromise(Nt::Client().message().getSingleMessageBySeq(std::move(peer), msgSeq));
}

auto NtMessageApi::getHistoryMessages(Nt::Peer                    peer,
                                      std::optional<std::string>  anchorMsgId,
                                      std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return FutureToJsPromise(
            Nt::Client().message().getHistoryMessages(std::move(peer), anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMessageApi::getGroupHistoryMessages(const UinParam              groupId,
                                           std::optional<std::int64_t> startMsgSeq,
                                           std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return FutureToJsPromise(
            Nt::Client().message().getGroupHistoryMessages(groupId.value, startMsgSeq.value_or(0), count.value_or(20)));
}

auto NtMessageApi::getFriendHistoryMessages(const UinParam              userUin,
                                            std::optional<std::string>  anchorMsgId,
                                            std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return FutureToJsPromise(Nt::Client().message().getFriendHistoryMessages(
            userUin.value, anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMessageApi::getMessagesBySeqAndCount(Nt::Peer                    peer,
                                            const std::int64_t          startMsgSeq,
                                            std::optional<std::int32_t> count,
                                            std::optional<bool>         queryDown,
                                            std::optional<bool>         includeDeleted) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return FutureToJsPromise(Nt::Client().message().getMessagesBySeqAndCount(std::move(peer),
                                                                             startMsgSeq,
                                                                             count.value_or(20),
                                                                             queryDown.value_or(true),
                                                                             includeDeleted.value_or(false)));
}

auto NtMessageApi::queryPicOrVideoMessages(Nt::Peer                    peer,
                                           std::optional<std::string>  anchorMsgId,
                                           std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return FutureToJsPromise(Nt::Client().message().queryPicOrVideoMessages(
            std::move(peer), anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMessageApi::queryFileMessages(Nt::Peer                    peer,
                                     std::optional<std::string>  anchorMsgId,
                                     std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::MessageRecord>> {
    return FutureToJsPromise(
            Nt::Client().message().queryFileMessages(std::move(peer), anchorMsgId.value_or(""), count.value_or(20)));
}

auto NtMessageApi::queryFirstMsgSeq(Nt::Peer peer, const std::int64_t timestampSec) const
        -> Alka::Promise<std::int64_t> {
    return FutureToJsPromise(Nt::Client().message().queryFirstMsgSeq(std::move(peer), timestampSec));
}

auto NtMessageApi::setDraft(Nt::Peer peer, SendableParam content) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().setDraft(std::move(peer), std::move(content.segments)));
}

auto NtMessageApi::getDraft(Nt::Peer peer) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().message().getDraft(std::move(peer)));
}

auto NtMessageApi::deleteDraft(Nt::Peer peer) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().deleteDraft(std::move(peer)));
}

auto NtMessageApi::forwardMessage(Nt::Peer srcPeer, Nt::Peer dstPeer, std::vector<std::string> msgIds) const
        -> Alka::Promise<> {
    return FutureToJsPromise(
            Nt::Client().message().forwardMessage(std::move(srcPeer), std::move(dstPeer), std::move(msgIds)));
}

auto NtMessageApi::forwardMessageWithComment(Nt::Peer                 srcPeer,
                                             Nt::Peer                 dstPeer,
                                             std::vector<std::string> msgIds,
                                             SendableParam            comment) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().forwardMessageWithComment(
            std::move(srcPeer), std::move(dstPeer), std::move(msgIds), std::move(comment.segments)));
}

auto NtMessageApi::sendForwardNodes(Nt::Peer                     peer,
                                    std::vector<Nt::ForwardNode> nodes,
                                    std::optional<std::string>   prompt,
                                    std::optional<std::string>   summary,
                                    std::optional<std::string>   source) const -> Alka::Promise<Nt::SendMessageResult> {
    return FutureToJsPromise(Nt::Client().message().sendForwardNodes(
            std::move(peer), std::move(nodes), prompt.value_or(""), summary.value_or(""), source.value_or("")));
}

auto NtMessageApi::sendGroupForwardMessage(const UinParam               groupId,
                                           std::vector<Nt::ForwardNode> nodes,
                                           std::optional<std::string>   prompt,
                                           std::optional<std::string>   summary,
                                           std::optional<std::string>   source) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return FutureToJsPromise(Nt::Client().message().sendGroupForwardMessage(
            groupId.value, std::move(nodes), prompt.value_or(""), summary.value_or(""), source.value_or("")));
}

auto NtMessageApi::sendPrivateForwardMessage(const UinParam               userUin,
                                             std::vector<Nt::ForwardNode> nodes,
                                             std::optional<std::string>   prompt,
                                             std::optional<std::string>   summary,
                                             std::optional<std::string>   source) const
        -> Alka::Promise<Nt::SendMessageResult> {
    return FutureToJsPromise(Nt::Client().message().sendPrivateForwardMessage(
            userUin.value, std::move(nodes), prompt.value_or(""), summary.value_or(""), source.value_or("")));
}

auto NtMessageApi::getForwardMessages(std::string resId) const -> Alka::Promise<std::vector<Nt::ForwardMessageItem>> {
    return FutureToJsPromise(Nt::Client().message().getForwardMessages(std::move(resId)));
}

auto NtMessageApi::fetchLongMsg(Nt::Peer peer, std::string msgId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().fetchLongMsg(std::move(peer), std::move(msgId)));
}

auto NtMessageApi::addLocalRecordMessage(Nt::Peer peer, SendableParam content) const -> Alka::Promise<> {
    return FutureToJsPromise(
            Nt::Client().message().addLocalRecordMessage(std::move(peer), std::move(content.segments)));
}

auto NtMessageApi::setEmojiLike(Nt::Peer peer, std::string msgId, std::string emojiId, std::optional<bool> set) const
        -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().setEmojiLike(
            std::move(peer), std::move(msgId), std::move(emojiId), set.value_or(true)));
}

auto NtMessageApi::setEmojiLikeById(const std::int32_t messageId, std::string emojiId, std::optional<bool> set) const
        -> Alka::Promise<> {
    return FutureToJsPromise(
            Nt::Client().message().setEmojiLikeById(messageId, std::move(emojiId), set.value_or(true)));
}

auto NtMessageApi::getEmojiLikesList(Nt::Peer                    peer,
                                     const std::int64_t          msgSeq,
                                     std::string                 emojiId,
                                     std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::EmojiLikeUserInfo>> {
    return FutureToJsPromise(
            Nt::Client().message().getEmojiLikesList(std::move(peer), msgSeq, std::move(emojiId), count.value_or(50)));
}

auto NtMessageApi::markPeerRead(Nt::Peer peer) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().markPeerRead(std::move(peer)));
}

auto NtMessageApi::markAllRead() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().markAllRead());
}

auto NtMessageApi::sendFriendPoke(const UinParam userUin) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().sendFriendPoke(userUin.value));
}

auto NtMessageApi::sendGroupPoke(const UinParam groupId, const UinParam targetUin) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().sendGroupPoke(groupId.value, targetUin.value));
}

auto NtMessageApi::recallPoke(Nt::Peer peer, std::string msgId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().recallPoke(std::move(peer), std::move(msgId)));
}

auto NtMessageApi::sendTypingStatus(const UinParam userUin, std::optional<bool> typing) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().message().sendTypingStatus(userUin.value, typing.value_or(true)));
}

auto NtMessageApi::translateVoiceToText(Nt::Peer peer, std::string msgId) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().message().translateVoiceToText(std::move(peer), std::move(msgId)));
}

auto NtMessageApi::fetchUrlInfo(std::vector<std::string> urls) const -> Alka::Promise<std::vector<Nt::UrlPreviewInfo>> {
    return FutureToJsPromise(Nt::Client().message().fetchUrlInfo(std::move(urls)));
}

} // namespace CloverNT::Core::Bindings
