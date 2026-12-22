#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::GroupInfo> : ReadonlyRecord<CloverNT::Nt::GroupInfo, "GroupInfo"> {
    static constexpr auto doc = "QQ group summary and metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupMemberInfo> : ReadonlyRecord<CloverNT::Nt::GroupMemberInfo, "GroupMemberInfo"> {
    static constexpr auto doc = "QQ group member profile.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAtAllRemainInfo>
    : ReadonlyRecord<CloverNT::Nt::GroupAtAllRemainInfo, "GroupAtAllRemainInfo"> {
    static constexpr auto doc = "Remaining @all quota in a group.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupHonorMember> : ReadonlyRecord<CloverNT::Nt::GroupHonorMember, "GroupHonorMember"> {
    static constexpr auto doc = "Group honor entry.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupHonorInfo> : ReadonlyRecord<CloverNT::Nt::GroupHonorInfo, "GroupHonorInfo"> {
    static constexpr auto doc = "Group honor leaderboard.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAnnouncementInfo>
    : ReadonlyRecord<CloverNT::Nt::GroupAnnouncementInfo, "GroupAnnouncementInfo"> {
    static constexpr auto doc = "Group bulletin announcement.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupEssenceMessage>
    : ReadonlyRecord<CloverNT::Nt::GroupEssenceMessage, "GroupEssenceMessage"> {
    static constexpr auto doc = "Group essence (pinned digest) message.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFileInfo> : ReadonlyRecord<CloverNT::Nt::GroupFileInfo, "GroupFileInfo"> {
    static constexpr auto doc = "Group file metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFolderInfo> : ReadonlyRecord<CloverNT::Nt::GroupFolderInfo, "GroupFolderInfo"> {
    static constexpr auto doc = "Group file folder metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFileListResult>
    : ReadonlyRecord<CloverNT::Nt::GroupFileListResult, "GroupFileListResult"> {
    static constexpr auto doc = "Group files and subfolders listing.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupFileSpaceInfo>
    : ReadonlyRecord<CloverNT::Nt::GroupFileSpaceInfo, "GroupFileSpaceInfo"> {
    static constexpr auto doc = "Group file storage quota.";
};

template <>
struct Alka::Bind<CloverNT::Nt::FileUploadResult> : ReadonlyRecord<CloverNT::Nt::FileUploadResult, "FileUploadResult"> {
    static constexpr auto doc = "Uploaded file receipt.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupRequestInfo> : ReadonlyRecord<CloverNT::Nt::GroupRequestInfo, "GroupRequestInfo"> {
    static constexpr auto doc = "Incoming group join or invitation request.";
};
