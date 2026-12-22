#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

struct GroupInfo {
    std::int64_t groupId{};
    std::string  groupCode;
    std::string  groupName;
    std::int32_t memberCount{};
    std::int32_t maxMemberCount{};
    std::int32_t groupLevel{};
    std::int64_t ownerUin{};
    std::string  ownerUid;
    bool         isAdmin{};
    bool         isOwner{};
    bool         wholeMuted{};
    std::string  remark;
    std::string  avatarUrl;
    std::int64_t createTime{};
    std::string  description;
};

struct GroupMemberInfo {
    std::int64_t groupId{};
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  card;
    std::string  role; // "owner" | "admin" | "member"
    std::string  specialTitle;
    std::int64_t specialTitleExpireTime{};
    std::int64_t joinTime{};
    std::int64_t lastSpeakTime{};
    std::int64_t shutUpTimestamp{};
    std::int32_t level{};
    std::int32_t sex{};
    std::int32_t age{};
    std::string  area;
    bool         unfriendly{};
    bool         cardChangeable{};
    std::string  avatarUrl;
};

struct GroupAtAllRemainInfo {
    bool         canAtAll{};
    std::int32_t remainAtAllCountForGroup{};
    std::int32_t remainAtAllCountForUin{};
};

struct GroupHonorMember {
    std::int64_t uin{};
    std::string  nickname;
    std::string  avatarUrl;
    std::string  description;
    std::int32_t dayCount{};
};

struct GroupHonorInfo {
    std::int64_t                    groupId{};
    std::optional<GroupHonorMember> currentTalkative;
    std::vector<GroupHonorMember>   talkativeList;
    std::vector<GroupHonorMember>   performerList;
    std::vector<GroupHonorMember>   legendList;
    std::vector<GroupHonorMember>   strongNewbieList;
    std::vector<GroupHonorMember>   emotionList;
};

struct GroupAnnouncementInfo {
    std::string  noticeId;
    std::int64_t senderUin{};
    std::int64_t publishTime{};
    std::string  content;
    std::string  imageId;
    std::int32_t imageWidth{};
    std::int32_t imageHeight{};
    bool         pinned{};
    std::int32_t confirmedCount{};
};

struct GroupEssenceMessage {
    std::int64_t groupId{};
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t msgRandom{};
    std::int64_t senderUin{};
    std::string  senderName;
    std::int64_t operatorUin{};
    std::string  operatorName;
    std::int64_t addTime{};
    std::string  contentSummary;
};

struct GroupFileInfo {
    std::string  fileId;
    std::string  fileName;
    std::int64_t fileSize{};
    std::int32_t busId{102};
    std::string  parentFolderId;
    std::int64_t uploadTime{};
    std::int64_t deadTime{};
    std::int64_t modifyTime{};
    std::int32_t downloadTimes{};
    std::int64_t uploaderUin{};
    std::string  uploaderName;
    std::string  sha1;
    std::string  md5;
    std::string  localPath;
};

struct GroupFolderInfo {
    std::string  folderId;
    std::string  parentFolderId;
    std::string  folderName;
    std::int64_t createTime{};
    std::int64_t modifyTime{};
    std::int64_t creatorUin{};
    std::string  creatorName;
    std::int32_t totalFileCount{};
};

struct GroupFileListResult {
    std::vector<GroupFileInfo>   files;
    std::vector<GroupFolderInfo> folders;
};

struct GroupFileSpaceInfo {
    std::int64_t totalSpace{};
    std::int64_t usedSpace{};
};

struct FileUploadResult {
    std::string  fileId;
    std::string  fileName;
    std::int64_t fileSize{};
    std::string  md5;
};

struct GroupRequestInfo {
    std::string  flag;
    std::string  seq;
    std::int64_t groupId{};
    std::string  groupName;
    std::string  subType; // "add" | "invite"
    std::string  initiatorUid;
    std::int64_t initiatorUin{};
    std::string  initiatorName;
    std::string  invitorUid;
    std::int64_t invitorUin{};
    std::string  invitorName;
    std::int64_t actorUin{};
    std::string  comment;
    std::int64_t timestamp{};
    std::int32_t state{};
};

} // namespace CloverNT::Nt
