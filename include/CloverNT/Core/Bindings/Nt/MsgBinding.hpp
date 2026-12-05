#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtMsgApi : public Alka::Trackable {
public:
    NtMsgApi() = default;

    [[nodiscard]] auto sendMessage(Nt::Peer peer, SendableParam content) const -> Alka::Promise<Nt::SendMessageResult>;
    [[nodiscard]] auto sendPrivateMessage(UinParam userUin, SendableParam content) const
            -> Alka::Promise<Nt::SendMessageResult>;
    [[nodiscard]] auto sendGroupMessage(UinParam groupId, SendableParam content) const
            -> Alka::Promise<Nt::SendMessageResult>;
    [[nodiscard]] auto sendTempMessage(UinParam groupId, UinParam userUin, SendableParam content) const
            -> Alka::Promise<Nt::SendMessageResult>;
    [[nodiscard]] auto prepareTempChat(UinParam                   groupId,
                                       UinParam                   userUin,
                                       std::optional<std::string> peerNickname) const -> Alka::Promise<>;

    [[nodiscard]] auto recallMessage(Nt::Peer peer, std::string msgId) const -> Alka::Promise<>;
    [[nodiscard]] auto recallMessageById(std::int32_t messageId) const -> Alka::Promise<>;
    [[nodiscard]] auto recallMessageByRawId(std::string msgId) const -> Alka::Promise<>;
    [[nodiscard]] auto deleteMessages(Nt::Peer peer, std::vector<std::string> msgIds) const -> Alka::Promise<>;

    [[nodiscard]] auto getMessage(Nt::Peer peer, std::string msgId) const
            -> Alka::Promise<std::optional<Nt::MessageRecord>>;
    [[nodiscard]] auto getMessageById(std::int32_t messageId) const -> Alka::Promise<std::optional<Nt::MessageRecord>>;
    [[nodiscard]] auto getMessageByRawId(std::string msgId) const -> Alka::Promise<std::optional<Nt::MessageRecord>>;
    [[nodiscard]] auto getSingleMessageBySeq(Nt::Peer peer, std::int64_t msgSeq) const
            -> Alka::Promise<std::optional<Nt::MessageRecord>>;
    [[nodiscard]] auto
    getHistoryMessages(Nt::Peer peer, std::optional<std::string> anchorMsgId, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::MessageRecord>>;
    [[nodiscard]] auto getGroupHistoryMessages(UinParam                    groupId,
                                               std::optional<std::int64_t> startMsgSeq,
                                               std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::MessageRecord>>;
    [[nodiscard]] auto getFriendHistoryMessages(UinParam                    userUin,
                                                std::optional<std::string>  anchorMsgId,
                                                std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::MessageRecord>>;
    [[nodiscard]] auto getMessagesBySeqAndCount(Nt::Peer                    peer,
                                                std::int64_t                startMsgSeq,
                                                std::optional<std::int32_t> count,
                                                std::optional<bool>         queryDown,
                                                std::optional<bool>         includeDeleted) const
            -> Alka::Promise<std::vector<Nt::MessageRecord>>;
    [[nodiscard]] auto queryPicOrVideoMessages(Nt::Peer                    peer,
                                               std::optional<std::string>  anchorMsgId,
                                               std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::MessageRecord>>;
    [[nodiscard]] auto
    queryFileMessages(Nt::Peer peer, std::optional<std::string> anchorMsgId, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::MessageRecord>>;
    [[nodiscard]] auto queryFirstMsgSeq(Nt::Peer peer, std::int64_t timestampSec) const -> Alka::Promise<std::int64_t>;

    [[nodiscard]] auto setDraft(Nt::Peer peer, SendableParam content) const -> Alka::Promise<>;
    [[nodiscard]] auto getDraft(Nt::Peer peer) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto deleteDraft(Nt::Peer peer) const -> Alka::Promise<>;

    [[nodiscard]] auto forwardMessage(Nt::Peer srcPeer, Nt::Peer dstPeer, std::vector<std::string> msgIds) const
            -> Alka::Promise<>;
    [[nodiscard]] auto forwardMessageWithComment(Nt::Peer                 srcPeer,
                                                 Nt::Peer                 dstPeer,
                                                 std::vector<std::string> msgIds,
                                                 SendableParam            comment) const -> Alka::Promise<>;
    [[nodiscard]] auto sendForwardNodes(Nt::Peer                     peer,
                                        std::vector<Nt::ForwardNode> nodes,
                                        std::optional<std::string>   prompt,
                                        std::optional<std::string>   summary,
                                        std::optional<std::string>   source) const
            -> Alka::Promise<Nt::SendMessageResult>;
    [[nodiscard]] auto sendGroupForwardMessage(UinParam                     groupId,
                                               std::vector<Nt::ForwardNode> nodes,
                                               std::optional<std::string>   prompt,
                                               std::optional<std::string>   summary,
                                               std::optional<std::string>   source) const
            -> Alka::Promise<Nt::SendMessageResult>;
    [[nodiscard]] auto sendPrivateForwardMessage(UinParam                     userUin,
                                                 std::vector<Nt::ForwardNode> nodes,
                                                 std::optional<std::string>   prompt,
                                                 std::optional<std::string>   summary,
                                                 std::optional<std::string>   source) const
            -> Alka::Promise<Nt::SendMessageResult>;
    [[nodiscard]] auto getForwardMessages(std::string resId) const
            -> Alka::Promise<std::vector<Nt::ForwardMessageItem>>;
    [[nodiscard]] auto fetchLongMsg(Nt::Peer peer, std::string msgId) const -> Alka::Promise<>;
    [[nodiscard]] auto addLocalRecordMessage(Nt::Peer peer, SendableParam content) const -> Alka::Promise<>;

    [[nodiscard]] auto
    setEmojiLike(Nt::Peer peer, std::string msgId, std::string emojiId, std::optional<bool> set) const
            -> Alka::Promise<>;
    [[nodiscard]] auto setEmojiLikeById(std::int32_t messageId, std::string emojiId, std::optional<bool> set) const
            -> Alka::Promise<>;
    [[nodiscard]] auto
    getEmojiLikesList(Nt::Peer peer, std::int64_t msgSeq, std::string emojiId, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::EmojiLikeUserInfo>>;
    [[nodiscard]] auto markPeerRead(Nt::Peer peer) const -> Alka::Promise<>;
    [[nodiscard]] auto markAllRead() const -> Alka::Promise<>;

    [[nodiscard]] auto sendFriendPoke(UinParam userUin) const -> Alka::Promise<>;
    [[nodiscard]] auto sendGroupPoke(UinParam groupId, UinParam targetUin) const -> Alka::Promise<>;
    [[nodiscard]] auto recallPoke(Nt::Peer peer, std::string msgId) const -> Alka::Promise<>;
    [[nodiscard]] auto sendTypingStatus(UinParam userUin, std::optional<bool> typing) const -> Alka::Promise<>;
    [[nodiscard]] auto translateVoiceToText(Nt::Peer peer, std::string msgId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto fetchUrlInfo(std::vector<std::string> urls) const
            -> Alka::Promise<std::vector<Nt::UrlPreviewInfo>>;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtMsgApi>
    : Class<CloverNT::Core::Modules::bridge::NtMsgApi, "NtMsgApi"> {
    using M                       = CloverNT::Core::Modules::bridge::NtMsgApi;
    static constexpr auto doc     = "QQNT message sending, recall, history, forward, reaction, and poke service.";
    static constexpr auto members = Alka::members(
            Alka::method<&M::sendMessage>(arg("peer"), arg("content")),
            Alka::method<&M::sendPrivateMessage>(arg("userUin"), arg("content")),
            Alka::method<&M::sendGroupMessage>(arg("groupId"), arg("content")),
            Alka::method<&M::sendTempMessage>(arg("groupId"), arg("userUin"), arg("content")),
            Alka::method<&M::prepareTempChat>(arg("groupId"), arg("userUin"), arg("peerNickname")),
            Alka::method<&M::recallMessage>(arg("peer"), arg("msgId")),
            Alka::method<&M::recallMessageById>(arg("messageId")),
            Alka::method<&M::recallMessageByRawId>(arg("msgId")),
            Alka::method<&M::deleteMessages>(arg("peer"), arg("msgIds")),
            Alka::method<&M::getMessage>(arg("peer"), arg("msgId")),
            Alka::method<&M::getMessageById>(arg("messageId")),
            Alka::method<&M::getMessageByRawId>(arg("msgId")),
            Alka::method<&M::getSingleMessageBySeq>(arg("peer"), arg("msgSeq")),
            Alka::method<&M::getHistoryMessages>(arg("peer"), arg("anchorMsgId"), arg("count")),
            Alka::method<&M::getGroupHistoryMessages>(arg("groupId"), arg("startMsgSeq"), arg("count")),
            Alka::method<&M::getFriendHistoryMessages>(arg("userUin"), arg("anchorMsgId"), arg("count")),
            Alka::method<&M::getMessagesBySeqAndCount>(
                    arg("peer"), arg("startMsgSeq"), arg("count"), arg("queryDown"), arg("includeDeleted")),
            Alka::method<&M::queryPicOrVideoMessages>(arg("peer"), arg("anchorMsgId"), arg("count")),
            Alka::method<&M::queryFileMessages>(arg("peer"), arg("anchorMsgId"), arg("count")),
            Alka::method<&M::queryFirstMsgSeq>(arg("peer"), arg("timestampSec")),
            Alka::method<&M::setDraft>(arg("peer"), arg("content")),
            Alka::method<&M::getDraft>(arg("peer")),
            Alka::method<&M::deleteDraft>(arg("peer")),
            Alka::method<&M::forwardMessage>(arg("srcPeer"), arg("dstPeer"), arg("msgIds")),
            Alka::method<&M::forwardMessageWithComment>(arg("srcPeer"), arg("dstPeer"), arg("msgIds"), arg("comment")),
            Alka::method<&M::sendForwardNodes>(arg("peer"), arg("nodes"), arg("prompt"), arg("summary"), arg("source")),
            Alka::method<&M::sendGroupForwardMessage>(
                    arg("groupId"), arg("nodes"), arg("prompt"), arg("summary"), arg("source")),
            Alka::method<&M::sendPrivateForwardMessage>(
                    arg("userUin"), arg("nodes"), arg("prompt"), arg("summary"), arg("source")),
            Alka::method<&M::getForwardMessages>(arg("resId")),
            Alka::method<&M::fetchLongMsg>(arg("peer"), arg("msgId")),
            Alka::method<&M::addLocalRecordMessage>(arg("peer"), arg("content")),
            Alka::method<&M::setEmojiLike>(arg("peer"), arg("msgId"), arg("emojiId"), arg("set")),
            Alka::method<&M::setEmojiLikeById>(arg("messageId"), arg("emojiId"), arg("set")),
            Alka::method<&M::getEmojiLikesList>(arg("peer"), arg("msgSeq"), arg("emojiId"), arg("count")),
            Alka::method<&M::markPeerRead>(arg("peer")),
            Alka::method<&M::markAllRead>(),
            Alka::method<&M::sendFriendPoke>(arg("userUin")),
            Alka::method<&M::sendGroupPoke>(arg("groupId"), arg("targetUin")),
            Alka::method<&M::recallPoke>(arg("peer"), arg("msgId")),
            Alka::method<&M::sendTypingStatus>(arg("userUin"), arg("typing")),
            Alka::method<&M::translateVoiceToText>(arg("peer"), arg("msgId")),
            Alka::method<&M::fetchUrlInfo>(arg("urls")));
};
