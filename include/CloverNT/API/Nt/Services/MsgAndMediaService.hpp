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

} // namespace CloverNT::Nt
