#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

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
