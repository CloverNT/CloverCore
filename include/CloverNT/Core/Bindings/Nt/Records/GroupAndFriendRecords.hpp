#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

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
