#pragma once
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/API/Nt/Types.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>

#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

struct UinParam {
    std::int64_t value{};
};

struct SendableParam {
    std::vector<Nt::MessageSegment> segments;
};

[[nodiscard]] auto parseJsUin(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<UinParam>;
[[nodiscard]] auto parseJsSendable(Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<SendableParam>;

[[nodiscard]] auto parseJsPeer(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value) -> Alka::Result<Nt::Peer>;
[[nodiscard]] auto toJsPeer(const Alka::ConvertCtx& cx, const Nt::Peer& value) -> v8::Local<v8::Value>;

[[nodiscard]] auto parseJsForwardNode(Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::ForwardNode>;
[[nodiscard]] auto toJsForwardNode(Alka::ConvertCtx& cx, const Nt::ForwardNode& value) -> v8::Local<v8::Value>;

[[nodiscard]] auto parseJsOnlineStatus(const Alka::ConvertCtx& cx, v8::Local<v8::Value> value)
        -> Alka::Result<Nt::OnlineStatusInfo>;
[[nodiscard]] auto toJsOnlineStatus(const Alka::ConvertCtx& cx, const Nt::OnlineStatusInfo& value)
        -> v8::Local<v8::Value>;

template <class T>
[[nodiscard]] auto futureToJsPromise(Async::Future<T> fut) -> Alka::Promise<T> {
    auto jsPromise = Alka::Promise<T>::create();
    auto settler   = jsPromise.settler();
    fut.then([settler](Expected<T> res) mutable {
        if (!res) {
            (void) settler.reject(res.error().message);
            return;
        }
        if constexpr (std::is_void_v<T>) {
            (void) settler.resolve();
        } else {
            (void) settler.resolve(std::move(*res));
        }
    });
    return jsPromise;
}

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Converter<CloverNT::Core::Modules::bridge::UinParam> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Modules::bridge::UinParam> {
        return CloverNT::Core::Modules::bridge::parseJsUin(cx, value);
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::UinParam> {
    static auto get(const TsNameRegistry&) -> TsType {
        return {.mText = "number | string"};
    }
};

template <>
struct Alka::Converter<CloverNT::Core::Modules::bridge::SendableParam> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value)
            -> Result<CloverNT::Core::Modules::bridge::SendableParam> {
        return CloverNT::Core::Modules::bridge::parseJsSendable(cx, value);
    }
};

template <>
struct Alka::TsTypeName<CloverNT::Core::Modules::bridge::SendableParam> {
    static auto get(const TsNameRegistry& reg) -> TsType {
        const auto segName = Detail::tsNameOf<CloverNT::Nt::MessageSegment>(reg).mText;
        return {.mText = "string | " + segName + " | ReadonlyArray<" + segName + "> | { build(): " + segName + "[] }"};
    }
};

// --- Bound Nt DTO Records ---

template <>
struct Alka::Bind<CloverNT::Nt::Peer> : Record<CloverNT::Nt::Peer, "Peer"> {
    using T                       = CloverNT::Nt::Peer;
    static constexpr auto doc     = "QQNT conversation peer identifier.";
    static constexpr auto members = Alka::members(Alka::prop<&T::chatType>(),
                                                  Alka::prop<&T::peerUid>(),
                                                  Alka::prop<&T::guildId>(tsType<"string | undefined">));
};

template <>
struct Alka::Converter<CloverNT::Nt::Peer> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::Peer> {
        return CloverNT::Core::Modules::bridge::parseJsPeer(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::Peer& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Modules::bridge::toJsPeer(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::AccountInfo> : Record<CloverNT::Nt::AccountInfo, "AccountInfo"> {
    using T                       = CloverNT::Nt::AccountInfo;
    static constexpr auto doc     = "Authenticated QQNT account profile.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::online>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::QrCodeInfo> : Record<CloverNT::Nt::QrCodeInfo, "QrCodeInfo"> {
    using T                       = CloverNT::Nt::QrCodeInfo;
    static constexpr auto doc     = "Login QR code payload.";
    static constexpr auto members = Alka::members(Alka::prop<&T::pngBase64>(readonly),
                                                  Alka::prop<&T::qrcodeUrl>(readonly),
                                                  Alka::prop<&T::expireSeconds>(readonly),
                                                  Alka::prop<&T::pngPath>(readonly),
                                                  Alka::prop<&T::terminalText>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::LoginStateInfo> : Record<CloverNT::Nt::LoginStateInfo, "LoginStateInfo"> {
    using T                       = CloverNT::Nt::LoginStateInfo;
    static constexpr auto doc     = "Current login and session status.";
    static constexpr auto members = Alka::members(Alka::prop<&T::loggedIn>(readonly),
                                                  Alka::prop<&T::online>(readonly),
                                                  Alka::prop<&T::status>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::phase>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::QuickLoginAccount> : Record<CloverNT::Nt::QuickLoginAccount, "QuickLoginAccount"> {
    using T                       = CloverNT::Nt::QuickLoginAccount;
    static constexpr auto doc     = "Locally cached quick-login account.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::avatarPath>(readonly),
                                                  Alka::prop<&T::autoLogin>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::ClientKeyInfo> : Record<CloverNT::Nt::ClientKeyInfo, "ClientKeyInfo"> {
    using T                   = CloverNT::Nt::ClientKeyInfo;
    static constexpr auto doc = "Web SSO clientKey credential.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::clientKey>(readonly), Alka::prop<&T::expireTime>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::WebCredentials> : Record<CloverNT::Nt::WebCredentials, "WebCredentials"> {
    using T                       = CloverNT::Nt::WebCredentials;
    static constexpr auto doc     = "Web cookies, skey, pskey, and CSRF bkn.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::domain>(readonly),
                                                  Alka::prop<&T::skey>(readonly),
                                                  Alka::prop<&T::pskey>(readonly),
                                                  Alka::prop<&T::bkn>(readonly),
                                                  Alka::prop<&T::cookies>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::SendMessageResult> : Record<CloverNT::Nt::SendMessageResult, "SendMessageResult"> {
    using T                       = CloverNT::Nt::SendMessageResult;
    static constexpr auto doc     = "Outbound message receipt.";
    static constexpr auto members = Alka::members(Alka::prop<&T::messageId>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::chatType>(readonly),
                                                  Alka::prop<&T::peerUid>(readonly),
                                                  Alka::prop<&T::forwardResId>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::QuotedMessage> : Record<CloverNT::Nt::QuotedMessage, "QuotedMessage"> {
    using T                       = CloverNT::Nt::QuotedMessage;
    static constexpr auto doc     = "Quoted reply reference.";
    static constexpr auto members = Alka::members(Alka::prop<&T::messageId>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::senderUid>(readonly),
                                                  Alka::prop<&T::senderName>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::rawText>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::EmojiLikeUserInfo> : Record<CloverNT::Nt::EmojiLikeUserInfo, "EmojiLikeUserInfo"> {
    using T                       = CloverNT::Nt::EmojiLikeUserInfo;
    static constexpr auto doc     = "User reaction entry on a message.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::nickName>(readonly),
                                                  Alka::prop<&T::emojiId>(readonly),
                                                  Alka::prop<&T::emojiType>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::UrlPreviewInfo> : Record<CloverNT::Nt::UrlPreviewInfo, "UrlPreviewInfo"> {
    using T                       = CloverNT::Nt::UrlPreviewInfo;
    static constexpr auto doc     = "Checked URL safety and preview metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::url>(readonly),
                                                  Alka::prop<&T::title>(readonly),
                                                  Alka::prop<&T::summary>(readonly),
                                                  Alka::prop<&T::imageUrl>(readonly),
                                                  Alka::prop<&T::siteName>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageSegment> : Record<CloverNT::Nt::MessageSegment, "MessageSegment"> {
    using T                       = CloverNT::Nt::MessageSegment;
    static constexpr auto doc     = "Structured QQNT message segment.";
    static constexpr auto members = Alka::members(Alka::prop<&T::type>(),
                                                  Alka::prop<&T::text>(),
                                                  Alka::prop<&T::uin>(),
                                                  Alka::prop<&T::uid>(),
                                                  Alka::prop<&T::name>(),
                                                  Alka::prop<&T::id>(),
                                                  Alka::prop<&T::file>(),
                                                  Alka::prop<&T::url>(),
                                                  Alka::prop<&T::md5>(),
                                                  Alka::prop<&T::summary>(),
                                                  Alka::prop<&T::size>(),
                                                  Alka::prop<&T::width>(),
                                                  Alka::prop<&T::height>(),
                                                  Alka::prop<&T::duration>(),
                                                  Alka::prop<&T::subType>(),
                                                  Alka::prop<&T::extra>());
};

template <>
struct Alka::Bind<CloverNT::Nt::ForwardNode> : Record<CloverNT::Nt::ForwardNode, "ForwardNode"> {
    using T                       = CloverNT::Nt::ForwardNode;
    static constexpr auto doc     = "Synthetic or referenced forward message node.";
    static constexpr auto members = Alka::members(Alka::prop<&T::senderUin>(tsType<"number | undefined">),
                                                  Alka::prop<&T::senderUid>(tsType<"string | undefined">),
                                                  Alka::prop<&T::senderName>(tsType<"string | undefined">),
                                                  Alka::prop<&T::timestamp>(tsType<"number | undefined">),
                                                  Alka::prop<&T::messageId>(tsType<"number | undefined">),
                                                  Alka::prop<&T::msgId>(tsType<"string | undefined">),
                                                  Alka::prop<&T::segments>());
};

template <>
struct Alka::Converter<CloverNT::Nt::ForwardNode> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::ForwardNode> {
        return CloverNT::Core::Modules::bridge::parseJsForwardNode(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::ForwardNode& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Modules::bridge::toJsForwardNode(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::ForwardMessageItem> : Record<CloverNT::Nt::ForwardMessageItem, "ForwardMessageItem"> {
    using T                       = CloverNT::Nt::ForwardMessageItem;
    static constexpr auto doc     = "Unpacked message inside a merged forward chain.";
    static constexpr auto members = Alka::members(Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::senderUid>(readonly),
                                                  Alka::prop<&T::senderName>(readonly),
                                                  Alka::prop<&T::rawText>(readonly),
                                                  Alka::prop<&T::segments>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageRecord> : Record<CloverNT::Nt::MessageRecord, "MessageRecord"> {
    using T                       = CloverNT::Nt::MessageRecord;
    static constexpr auto doc     = "Hydrated QQNT message record.";
    static constexpr auto members = Alka::members(Alka::prop<&T::messageId>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::msgRandom>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::chatType>(readonly),
                                                  Alka::prop<&T::subType>(readonly),
                                                  Alka::prop<&T::peerUid>(readonly),
                                                  Alka::prop<&T::peerUin>(readonly),
                                                  Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::groupName>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::senderUid>(readonly),
                                                  Alka::prop<&T::senderName>(readonly),
                                                  Alka::prop<&T::senderCard>(readonly),
                                                  Alka::prop<&T::senderRole>(readonly),
                                                  Alka::prop<&T::senderTitle>(readonly),
                                                  Alka::prop<&T::senderSex>(readonly),
                                                  Alka::prop<&T::senderAge>(readonly),
                                                  Alka::prop<&T::senderLevel>(readonly),
                                                  Alka::prop<&T::senderArea>(readonly),
                                                  Alka::prop<&T::rawText>(readonly),
                                                  Alka::prop<&T::segments>(readonly),
                                                  Alka::prop<&T::quote>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupInfo> : Record<CloverNT::Nt::GroupInfo, "GroupInfo"> {
    using T                       = CloverNT::Nt::GroupInfo;
    static constexpr auto doc     = "QQ group summary and metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::groupCode>(readonly),
                                                  Alka::prop<&T::groupName>(readonly),
                                                  Alka::prop<&T::memberCount>(readonly),
                                                  Alka::prop<&T::maxMemberCount>(readonly),
                                                  Alka::prop<&T::groupLevel>(readonly),
                                                  Alka::prop<&T::ownerUin>(readonly),
                                                  Alka::prop<&T::ownerUid>(readonly),
                                                  Alka::prop<&T::isAdmin>(readonly),
                                                  Alka::prop<&T::isOwner>(readonly),
                                                  Alka::prop<&T::wholeMuted>(readonly),
                                                  Alka::prop<&T::remark>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::createTime>(readonly),
                                                  Alka::prop<&T::description>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupMemberInfo> : Record<CloverNT::Nt::GroupMemberInfo, "GroupMemberInfo"> {
    using T                       = CloverNT::Nt::GroupMemberInfo;
    static constexpr auto doc     = "QQ group member profile.";
    static constexpr auto members = Alka::members(Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::card>(readonly),
                                                  Alka::prop<&T::role>(readonly),
                                                  Alka::prop<&T::specialTitle>(readonly),
                                                  Alka::prop<&T::specialTitleExpireTime>(readonly),
                                                  Alka::prop<&T::joinTime>(readonly),
                                                  Alka::prop<&T::lastSpeakTime>(readonly),
                                                  Alka::prop<&T::shutUpTimestamp>(readonly),
                                                  Alka::prop<&T::level>(readonly),
                                                  Alka::prop<&T::sex>(readonly),
                                                  Alka::prop<&T::age>(readonly),
                                                  Alka::prop<&T::area>(readonly),
                                                  Alka::prop<&T::unfriendly>(readonly),
                                                  Alka::prop<&T::cardChangeable>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAtAllRemainInfo>
    : Record<CloverNT::Nt::GroupAtAllRemainInfo, "GroupAtAllRemainInfo"> {
    using T                       = CloverNT::Nt::GroupAtAllRemainInfo;
    static constexpr auto doc     = "Remaining @all quota in a group.";
    static constexpr auto members = Alka::members(Alka::prop<&T::canAtAll>(readonly),
                                                  Alka::prop<&T::remainAtAllCountForGroup>(readonly),
                                                  Alka::prop<&T::remainAtAllCountForUin>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupHonorMember> : Record<CloverNT::Nt::GroupHonorMember, "GroupHonorMember"> {
    using T                       = CloverNT::Nt::GroupHonorMember;
    static constexpr auto doc     = "Group honor entry.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::description>(readonly),
                                                  Alka::prop<&T::dayCount>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupHonorInfo> : Record<CloverNT::Nt::GroupHonorInfo, "GroupHonorInfo"> {
    using T                       = CloverNT::Nt::GroupHonorInfo;
    static constexpr auto doc     = "Group honor leaderboard.";
    static constexpr auto members = Alka::members(Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::currentTalkative>(readonly),
                                                  Alka::prop<&T::talkativeList>(readonly),
                                                  Alka::prop<&T::performerList>(readonly),
                                                  Alka::prop<&T::legendList>(readonly),
                                                  Alka::prop<&T::strongNewbieList>(readonly),
                                                  Alka::prop<&T::emotionList>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAnnouncementInfo>
    : Record<CloverNT::Nt::GroupAnnouncementInfo, "GroupAnnouncementInfo"> {
    using T                       = CloverNT::Nt::GroupAnnouncementInfo;
    static constexpr auto doc     = "Group bulletin announcement.";
    static constexpr auto members = Alka::members(Alka::prop<&T::noticeId>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::publishTime>(readonly),
                                                  Alka::prop<&T::content>(readonly),
                                                  Alka::prop<&T::imageId>(readonly),
                                                  Alka::prop<&T::imageWidth>(readonly),
                                                  Alka::prop<&T::imageHeight>(readonly),
                                                  Alka::prop<&T::pinned>(readonly),
                                                  Alka::prop<&T::confirmedCount>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupEssenceMessage>
    : Record<CloverNT::Nt::GroupEssenceMessage, "GroupEssenceMessage"> {
    using T                       = CloverNT::Nt::GroupEssenceMessage;
    static constexpr auto doc     = "Group essence (pinned digest) message.";
    static constexpr auto members = Alka::members(Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::messageId>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgSeq>(readonly),
                                                  Alka::prop<&T::msgRandom>(readonly),
                                                  Alka::prop<&T::senderUin>(readonly),
                                                  Alka::prop<&T::senderName>(readonly),
                                                  Alka::prop<&T::operatorUin>(readonly),
                                                  Alka::prop<&T::operatorName>(readonly),
                                                  Alka::prop<&T::addTime>(readonly),
                                                  Alka::prop<&T::contentSummary>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFileInfo> : Record<CloverNT::Nt::GroupFileInfo, "GroupFileInfo"> {
    using T                       = CloverNT::Nt::GroupFileInfo;
    static constexpr auto doc     = "Group file metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::fileId>(readonly),
                                                  Alka::prop<&T::fileName>(readonly),
                                                  Alka::prop<&T::fileSize>(readonly),
                                                  Alka::prop<&T::busId>(readonly),
                                                  Alka::prop<&T::parentFolderId>(readonly),
                                                  Alka::prop<&T::uploadTime>(readonly),
                                                  Alka::prop<&T::deadTime>(readonly),
                                                  Alka::prop<&T::modifyTime>(readonly),
                                                  Alka::prop<&T::downloadTimes>(readonly),
                                                  Alka::prop<&T::uploaderUin>(readonly),
                                                  Alka::prop<&T::uploaderName>(readonly),
                                                  Alka::prop<&T::sha1>(readonly),
                                                  Alka::prop<&T::md5>(readonly),
                                                  Alka::prop<&T::localPath>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFolderInfo> : Record<CloverNT::Nt::GroupFolderInfo, "GroupFolderInfo"> {
    using T                       = CloverNT::Nt::GroupFolderInfo;
    static constexpr auto doc     = "Group file folder metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::folderId>(readonly),
                                                  Alka::prop<&T::parentFolderId>(readonly),
                                                  Alka::prop<&T::folderName>(readonly),
                                                  Alka::prop<&T::createTime>(readonly),
                                                  Alka::prop<&T::modifyTime>(readonly),
                                                  Alka::prop<&T::creatorUin>(readonly),
                                                  Alka::prop<&T::creatorName>(readonly),
                                                  Alka::prop<&T::totalFileCount>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFileListResult>
    : Record<CloverNT::Nt::GroupFileListResult, "GroupFileListResult"> {
    using T                       = CloverNT::Nt::GroupFileListResult;
    static constexpr auto doc     = "Group files and subfolders listing.";
    static constexpr auto members = Alka::members(Alka::prop<&T::files>(readonly), Alka::prop<&T::folders>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFileSpaceInfo> : Record<CloverNT::Nt::GroupFileSpaceInfo, "GroupFileSpaceInfo"> {
    using T                   = CloverNT::Nt::GroupFileSpaceInfo;
    static constexpr auto doc = "Group file storage quota.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::totalSpace>(readonly), Alka::prop<&T::usedSpace>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::FileUploadResult> : Record<CloverNT::Nt::FileUploadResult, "FileUploadResult"> {
    using T                       = CloverNT::Nt::FileUploadResult;
    static constexpr auto doc     = "Uploaded file receipt.";
    static constexpr auto members = Alka::members(Alka::prop<&T::fileId>(readonly),
                                                  Alka::prop<&T::fileName>(readonly),
                                                  Alka::prop<&T::fileSize>(readonly),
                                                  Alka::prop<&T::md5>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::FriendInfo> : Record<CloverNT::Nt::FriendInfo, "FriendInfo"> {
    using T                       = CloverNT::Nt::FriendInfo;
    static constexpr auto doc     = "Buddy / friend entry.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::remark>(readonly),
                                                  Alka::prop<&T::categoryId>(readonly),
                                                  Alka::prop<&T::categoryName>(readonly),
                                                  Alka::prop<&T::signature>(readonly),
                                                  Alka::prop<&T::qid>(readonly),
                                                  Alka::prop<&T::sex>(readonly),
                                                  Alka::prop<&T::age>(readonly),
                                                  Alka::prop<&T::level>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::FriendCategoryInfo> : Record<CloverNT::Nt::FriendCategoryInfo, "FriendCategoryInfo"> {
    using T                       = CloverNT::Nt::FriendCategoryInfo;
    static constexpr auto doc     = "Buddy category group.";
    static constexpr auto members = Alka::members(Alka::prop<&T::categoryId>(readonly),
                                                  Alka::prop<&T::categoryName>(readonly),
                                                  Alka::prop<&T::friendCount>(readonly),
                                                  Alka::prop<&T::sortId>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::FriendRequestInfo> : Record<CloverNT::Nt::FriendRequestInfo, "FriendRequestInfo"> {
    using T                       = CloverNT::Nt::FriendRequestInfo;
    static constexpr auto doc     = "Incoming friend request.";
    static constexpr auto members = Alka::members(Alka::prop<&T::flag>(readonly),
                                                  Alka::prop<&T::initiatorUid>(readonly),
                                                  Alka::prop<&T::initiatorUin>(readonly),
                                                  Alka::prop<&T::initiatorName>(readonly),
                                                  Alka::prop<&T::comment>(readonly),
                                                  Alka::prop<&T::source>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::state>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupRequestInfo> : Record<CloverNT::Nt::GroupRequestInfo, "GroupRequestInfo"> {
    using T                       = CloverNT::Nt::GroupRequestInfo;
    static constexpr auto doc     = "Incoming group join or invitation request.";
    static constexpr auto members = Alka::members(Alka::prop<&T::flag>(readonly),
                                                  Alka::prop<&T::seq>(readonly),
                                                  Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::groupName>(readonly),
                                                  Alka::prop<&T::subType>(readonly),
                                                  Alka::prop<&T::initiatorUid>(readonly),
                                                  Alka::prop<&T::initiatorUin>(readonly),
                                                  Alka::prop<&T::initiatorName>(readonly),
                                                  Alka::prop<&T::invitorUid>(readonly),
                                                  Alka::prop<&T::invitorUin>(readonly),
                                                  Alka::prop<&T::invitorName>(readonly),
                                                  Alka::prop<&T::actorUin>(readonly),
                                                  Alka::prop<&T::comment>(readonly),
                                                  Alka::prop<&T::timestamp>(readonly),
                                                  Alka::prop<&T::state>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::UserProfile> : Record<CloverNT::Nt::UserProfile, "UserProfile"> {
    using T                       = CloverNT::Nt::UserProfile;
    static constexpr auto doc     = "Detailed QQ user profile.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::remark>(readonly),
                                                  Alka::prop<&T::qid>(readonly),
                                                  Alka::prop<&T::signature>(readonly),
                                                  Alka::prop<&T::sex>(readonly),
                                                  Alka::prop<&T::age>(readonly),
                                                  Alka::prop<&T::birthdayYear>(readonly),
                                                  Alka::prop<&T::birthdayMonth>(readonly),
                                                  Alka::prop<&T::birthdayDay>(readonly),
                                                  Alka::prop<&T::country>(readonly),
                                                  Alka::prop<&T::province>(readonly),
                                                  Alka::prop<&T::city>(readonly),
                                                  Alka::prop<&T::level>(readonly),
                                                  Alka::prop<&T::loginDays>(readonly),
                                                  Alka::prop<&T::registerTime>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::isBuddy>(readonly),
                                                  Alka::prop<&T::isVip>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::ProfilePatch> : Record<CloverNT::Nt::ProfilePatch, "ProfilePatch"> {
    using T                       = CloverNT::Nt::ProfilePatch;
    static constexpr auto doc     = "Editable fields on the current account's profile.";
    static constexpr auto members = Alka::members(Alka::prop<&T::nickname>(),
                                                  Alka::prop<&T::signature>(),
                                                  Alka::prop<&T::sex>(),
                                                  Alka::prop<&T::birthdayYear>(),
                                                  Alka::prop<&T::birthdayMonth>(),
                                                  Alka::prop<&T::birthdayDay>());
};

template <>
struct Alka::Bind<CloverNT::Nt::OnlineStatusInfo> : Record<CloverNT::Nt::OnlineStatusInfo, "OnlineStatusInfo"> {
    using T                       = CloverNT::Nt::OnlineStatusInfo;
    static constexpr auto doc     = "Account online presence status.";
    static constexpr auto members = Alka::members(Alka::prop<&T::status>(),
                                                  Alka::prop<&T::extStatus>(tsType<"number | undefined">),
                                                  Alka::prop<&T::batteryStatus>(tsType<"number | undefined">),
                                                  Alka::prop<&T::customText>(tsType<"string | undefined">),
                                                  Alka::prop<&T::customFaceId>(tsType<"number | undefined">));
};

template <>
struct Alka::Converter<CloverNT::Nt::OnlineStatusInfo> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::OnlineStatusInfo> {
        return CloverNT::Core::Modules::bridge::parseJsOnlineStatus(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::OnlineStatusInfo& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Modules::bridge::toJsOnlineStatus(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::UserStatusDetail> : Record<CloverNT::Nt::UserStatusDetail, "UserStatusDetail"> {
    using T                       = CloverNT::Nt::UserStatusDetail;
    static constexpr auto doc     = "Detailed online status of a user.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::status>(readonly),
                                                  Alka::prop<&T::extStatus>(readonly),
                                                  Alka::prop<&T::batteryStatus>(readonly),
                                                  Alka::prop<&T::customText>(readonly),
                                                  Alka::prop<&T::customFaceId>(readonly),
                                                  Alka::prop<&T::termDesc>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::CustomFaceInfo> : Record<CloverNT::Nt::CustomFaceInfo, "CustomFaceInfo"> {
    using T                       = CloverNT::Nt::CustomFaceInfo;
    static constexpr auto doc     = "Saved favorite sticker / custom face.";
    static constexpr auto members = Alka::members(Alka::prop<&T::emojiId>(readonly),
                                                  Alka::prop<&T::resId>(readonly),
                                                  Alka::prop<&T::filePath>(readonly),
                                                  Alka::prop<&T::url>(readonly),
                                                  Alka::prop<&T::md5>(readonly),
                                                  Alka::prop<&T::width>(readonly),
                                                  Alka::prop<&T::height>(readonly),
                                                  Alka::prop<&T::isAnimated>(readonly),
                                                  Alka::prop<&T::packageId>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::BaseEmojiInfo> : Record<CloverNT::Nt::BaseEmojiInfo, "BaseEmojiInfo"> {
    using T                       = CloverNT::Nt::BaseEmojiInfo;
    static constexpr auto doc     = "System QQ face resource metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::emojiId>(readonly),
                                                  Alka::prop<&T::emojiName>(readonly),
                                                  Alka::prop<&T::qzoneCode>(readonly),
                                                  Alka::prop<&T::pngPath>(readonly),
                                                  Alka::prop<&T::apngPath>(readonly),
                                                  Alka::prop<&T::lottiePath>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::MarketFaceDetail> : Record<CloverNT::Nt::MarketFaceDetail, "MarketFaceDetail"> {
    using T                       = CloverNT::Nt::MarketFaceDetail;
    static constexpr auto doc     = "Marketplace sticker metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::emojiId>(readonly),
                                                  Alka::prop<&T::emojiPackageId>(readonly),
                                                  Alka::prop<&T::key>(readonly),
                                                  Alka::prop<&T::faceName>(readonly),
                                                  Alka::prop<&T::width>(readonly),
                                                  Alka::prop<&T::height>(readonly),
                                                  Alka::prop<&T::path>(readonly),
                                                  Alka::prop<&T::url>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::OcrTextDetection> : Record<CloverNT::Nt::OcrTextDetection, "OcrTextDetection"> {
    using T                       = CloverNT::Nt::OcrTextDetection;
    static constexpr auto doc     = "Detected text line from image OCR.";
    static constexpr auto members = Alka::members(Alka::prop<&T::text>(readonly), Alka::prop<&T::confidence>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::OcrResult> : Record<CloverNT::Nt::OcrResult, "OcrResult"> {
    using T                   = CloverNT::Nt::OcrResult;
    static constexpr auto doc = "Image OCR result.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::fullText>(readonly), Alka::prop<&T::detections>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::RecentContactItem> : Record<CloverNT::Nt::RecentContactItem, "RecentContactItem"> {
    using T                       = CloverNT::Nt::RecentContactItem;
    static constexpr auto doc     = "Recent conversation list entry.";
    static constexpr auto members = Alka::members(Alka::prop<&T::contactId>(readonly),
                                                  Alka::prop<&T::chatType>(readonly),
                                                  Alka::prop<&T::peerUid>(readonly),
                                                  Alka::prop<&T::peerUin>(readonly),
                                                  Alka::prop<&T::peerName>(readonly),
                                                  Alka::prop<&T::remark>(readonly),
                                                  Alka::prop<&T::msgId>(readonly),
                                                  Alka::prop<&T::msgTime>(readonly),
                                                  Alka::prop<&T::unreadCount>(readonly),
                                                  Alka::prop<&T::pinned>(readonly),
                                                  Alka::prop<&T::summary>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::VersionInfo> : Record<CloverNT::Nt::VersionInfo, "VersionInfo"> {
    using T                       = CloverNT::Nt::VersionInfo;
    static constexpr auto doc     = "Runtime and QQNT version metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::appName>(readonly),
                                                  Alka::prop<&T::appVersion>(readonly),
                                                  Alka::prop<&T::protocolVersion>(readonly),
                                                  Alka::prop<&T::runtimeMode>(readonly),
                                                  Alka::prop<&T::qqVersion>(readonly),
                                                  Alka::prop<&T::buildId>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::RuntimeStatusInfo> : Record<CloverNT::Nt::RuntimeStatusInfo, "RuntimeStatusInfo"> {
    using T                       = CloverNT::Nt::RuntimeStatusInfo;
    static constexpr auto doc     = "Live runtime health and counters.";
    static constexpr auto members = Alka::members(Alka::prop<&T::online>(readonly),
                                                  Alka::prop<&T::good>(readonly),
                                                  Alka::prop<&T::mode>(readonly),
                                                  Alka::prop<&T::phase>(readonly),
                                                  Alka::prop<&T::selfUin>(readonly),
                                                  Alka::prop<&T::selfUid>(readonly),
                                                  Alka::prop<&T::messagesReceived>(readonly),
                                                  Alka::prop<&T::messagesSent>(readonly),
                                                  Alka::prop<&T::lastMessageTime>(readonly),
                                                  Alka::prop<&T::uptimeMs>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::DeviceInfo> : Record<CloverNT::Nt::DeviceInfo, "DeviceInfo"> {
    using T                       = CloverNT::Nt::DeviceInfo;
    static constexpr auto doc     = "Host / virtualized device descriptor.";
    static constexpr auto members = Alka::members(Alka::prop<&T::platform>(readonly),
                                                  Alka::prop<&T::arch>(readonly),
                                                  Alka::prop<&T::deviceName>(readonly),
                                                  Alka::prop<&T::osVersion>(readonly),
                                                  Alka::prop<&T::kernelVersion>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::MediaResourceInfo> : Record<CloverNT::Nt::MediaResourceInfo, "MediaResourceInfo"> {
    using T                       = CloverNT::Nt::MediaResourceInfo;
    static constexpr auto doc     = "Resolved local/remote media info.";
    static constexpr auto members = Alka::members(Alka::prop<&T::fileId>(readonly),
                                                  Alka::prop<&T::fileName>(readonly),
                                                  Alka::prop<&T::path>(readonly),
                                                  Alka::prop<&T::url>(readonly),
                                                  Alka::prop<&T::md5>(readonly),
                                                  Alka::prop<&T::size>(readonly),
                                                  Alka::prop<&T::width>(readonly),
                                                  Alka::prop<&T::height>(readonly),
                                                  Alka::prop<&T::duration>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::SearchUserResult> : Record<CloverNT::Nt::SearchUserResult, "SearchUserResult"> {
    using T                       = CloverNT::Nt::SearchUserResult;
    static constexpr auto doc     = "Stranger search hit.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::nickname>(readonly),
                                                  Alka::prop<&T::remark>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::qid>(readonly),
                                                  Alka::prop<&T::sex>(readonly),
                                                  Alka::prop<&T::age>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::SearchGroupResult> : Record<CloverNT::Nt::SearchGroupResult, "SearchGroupResult"> {
    using T                       = CloverNT::Nt::SearchGroupResult;
    static constexpr auto doc     = "Group search hit.";
    static constexpr auto members = Alka::members(Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::groupName>(readonly),
                                                  Alka::prop<&T::memberCount>(readonly),
                                                  Alka::prop<&T::maxMemberCount>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::intro>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::CollectionItemSummary>
    : Record<CloverNT::Nt::CollectionItemSummary, "CollectionItemSummary"> {
    using T                       = CloverNT::Nt::CollectionItemSummary;
    static constexpr auto doc     = "QQ Collection (Weiyun favorite) item summary.";
    static constexpr auto members = Alka::members(Alka::prop<&T::cid>(readonly),
                                                  Alka::prop<&T::category>(readonly),
                                                  Alka::prop<&T::status>(readonly),
                                                  Alka::prop<&T::createTime>(readonly),
                                                  Alka::prop<&T::modifyTime>(readonly),
                                                  Alka::prop<&T::authorUin>(readonly),
                                                  Alka::prop<&T::authorName>(readonly),
                                                  Alka::prop<&T::summary>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAlbumInfo> : Record<CloverNT::Nt::GroupAlbumInfo, "GroupAlbumInfo"> {
    using T                       = CloverNT::Nt::GroupAlbumInfo;
    static constexpr auto doc     = "QQ Group photo album metadata.";
    static constexpr auto members = Alka::members(Alka::prop<&T::albumId>(readonly),
                                                  Alka::prop<&T::groupId>(readonly),
                                                  Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::desc>(readonly),
                                                  Alka::prop<&T::createTime>(readonly),
                                                  Alka::prop<&T::updateTime>(readonly),
                                                  Alka::prop<&T::totalMediaCount>(readonly),
                                                  Alka::prop<&T::coverUrl>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAlbumMediaInfo>
    : Record<CloverNT::Nt::GroupAlbumMediaInfo, "GroupAlbumMediaInfo"> {
    using T                       = CloverNT::Nt::GroupAlbumMediaInfo;
    static constexpr auto doc     = "Media item inside a QQ Group album.";
    static constexpr auto members = Alka::members(Alka::prop<&T::lloc>(readonly),
                                                  Alka::prop<&T::albumId>(readonly),
                                                  Alka::prop<&T::batchId>(readonly),
                                                  Alka::prop<&T::mediaType>(readonly),
                                                  Alka::prop<&T::url>(readonly),
                                                  Alka::prop<&T::width>(readonly),
                                                  Alka::prop<&T::height>(readonly),
                                                  Alka::prop<&T::uploadTime>(readonly),
                                                  Alka::prop<&T::uploaderUin>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::FileAssistantItem> : Record<CloverNT::Nt::FileAssistantItem, "FileAssistantItem"> {
    using T                       = CloverNT::Nt::FileAssistantItem;
    static constexpr auto doc     = "QQ File Assistant item.";
    static constexpr auto members = Alka::members(Alka::prop<&T::id>(readonly),
                                                  Alka::prop<&T::fileName>(readonly),
                                                  Alka::prop<&T::filePath>(readonly),
                                                  Alka::prop<&T::fileSize>(readonly),
                                                  Alka::prop<&T::fileStatus>(readonly),
                                                  Alka::prop<&T::progress>(readonly),
                                                  Alka::prop<&T::sessionTime>(readonly),
                                                  Alka::prop<&T::thumbPath>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::FlashTransferFileSet>
    : Record<CloverNT::Nt::FlashTransferFileSet, "FlashTransferFileSet"> {
    using T                       = CloverNT::Nt::FlashTransferFileSet;
    static constexpr auto doc     = "QQ FlashTransfer file set.";
    static constexpr auto members = Alka::members(Alka::prop<&T::fileSetId>(readonly),
                                                  Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::totalFileCount>(readonly),
                                                  Alka::prop<&T::totalFileSize>(readonly),
                                                  Alka::prop<&T::createTime>(readonly),
                                                  Alka::prop<&T::expireTime>(readonly),
                                                  Alka::prop<&T::shareLink>(readonly),
                                                  Alka::prop<&T::status>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::RobotFriendInfo> : Record<CloverNT::Nt::RobotFriendInfo, "RobotFriendInfo"> {
    using T                       = CloverNT::Nt::RobotFriendInfo;
    static constexpr auto doc     = "QQ Bot / Robot friend info.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::desc>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GuildSelfProfile> : Record<CloverNT::Nt::GuildSelfProfile, "GuildSelfProfile"> {
    using T                       = CloverNT::Nt::GuildSelfProfile;
    static constexpr auto doc     = "Current account's QQ Guild (GPro) profile.";
    static constexpr auto members = Alka::members(
            Alka::prop<&T::tinyId>(readonly), Alka::prop<&T::nickname>(readonly), Alka::prop<&T::avatarUrl>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GuildSummaryInfo> : Record<CloverNT::Nt::GuildSummaryInfo, "GuildSummaryInfo"> {
    using T                       = CloverNT::Nt::GuildSummaryInfo;
    static constexpr auto doc     = "Joined QQ Guild summary.";
    static constexpr auto members = Alka::members(Alka::prop<&T::guildId>(readonly),
                                                  Alka::prop<&T::guildName>(readonly),
                                                  Alka::prop<&T::guildNumber>(readonly),
                                                  Alka::prop<&T::avatarUrl>(readonly),
                                                  Alka::prop<&T::memberCount>(readonly),
                                                  Alka::prop<&T::joinTime>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Nt::GuildChannelInfo> : Record<CloverNT::Nt::GuildChannelInfo, "GuildChannelInfo"> {
    using T                       = CloverNT::Nt::GuildChannelInfo;
    static constexpr auto doc     = "QQ Guild channel entry.";
    static constexpr auto members = Alka::members(Alka::prop<&T::guildId>(readonly),
                                                  Alka::prop<&T::channelId>(readonly),
                                                  Alka::prop<&T::channelName>(readonly),
                                                  Alka::prop<&T::channelType>(readonly),
                                                  Alka::prop<&T::categoryId>(readonly),
                                                  Alka::prop<&T::categoryName>(readonly));
};
