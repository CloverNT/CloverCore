#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Nt {

enum class ChatType : std::int32_t {
    Private = 1,
    Group   = 2,
    Temp    = 100,
};

struct Peer {
    std::int32_t chatType{static_cast<std::int32_t>(ChatType::Private)};
    std::string  peerUid;
    std::string  guildId;

    [[nodiscard]] static auto privatePeer(std::string uid) -> Peer {
        return Peer{.chatType = static_cast<std::int32_t>(ChatType::Private), .peerUid = std::move(uid), .guildId = {}};
    }

    [[nodiscard]] static auto groupPeer(std::string groupCode) -> Peer {
        return Peer{
                .chatType = static_cast<std::int32_t>(ChatType::Group), .peerUid = std::move(groupCode), .guildId = {}};
    }

    [[nodiscard]] static auto tempPeer(std::string uid, std::string guild = {}) -> Peer {
        return Peer{.chatType = static_cast<std::int32_t>(ChatType::Temp),
                    .peerUid  = std::move(uid),
                    .guildId  = std::move(guild)};
    }
};

struct AccountInfo {
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  avatarUrl;
    bool         online{};
};

struct QrCodeInfo {
    std::string  pngBase64;
    std::string  qrcodeUrl;
    std::int32_t expireSeconds{120};
    std::string  pngPath;
    std::string  terminalText;
};

struct LoginStateInfo {
    bool         loggedIn{};
    bool         online{};
    std::int32_t status{};
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  phase;
};

struct QuickLoginAccount {
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  avatarPath;
    bool         autoLogin{};
};

struct ClientKeyInfo {
    std::string  clientKey;
    std::int64_t expireTime{};
};

struct WebCredentials {
    std::string  uin;
    std::string  domain;
    std::string  skey;
    std::string  pskey;
    std::int64_t bkn{};
    std::string  cookies;
};

struct SendMessageResult {
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t timestamp{};
    std::int32_t chatType{};
    std::string  peerUid;
    std::string  forwardResId;
};

struct QuotedMessage {
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t senderUin{};
    std::string  senderUid;
    std::string  senderName;
    std::int64_t timestamp{};
    std::string  rawText;
};

struct EmojiLikeUserInfo {
    std::string  uid;
    std::int64_t uin{};
    std::string  nickName;
    std::string  emojiId;
    std::int32_t emojiType{1};
};

struct UrlPreviewInfo {
    std::string url;
    std::string title;
    std::string summary;
    std::string imageUrl;
    std::string siteName;
};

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

struct FriendInfo {
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  remark;
    std::int32_t categoryId{};
    std::string  categoryName;
    std::string  signature;
    std::string  qid;
    std::int32_t sex{}; // 0=unknown, 1=male, 2=female
    std::int32_t age{};
    std::int32_t level{};
    std::string  avatarUrl;
};

struct FriendCategoryInfo {
    std::int32_t categoryId{};
    std::string  categoryName;
    std::int32_t friendCount{};
    std::int32_t sortId{};
};

struct FriendRequestInfo {
    std::string  flag;
    std::string  initiatorUid;
    std::int64_t initiatorUin{};
    std::string  initiatorName;
    std::string  comment;
    std::string  source;
    std::int64_t timestamp{};
    std::int32_t state{};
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

struct UserProfile {
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  remark;
    std::string  qid;
    std::string  signature;
    std::int32_t sex{};
    std::int32_t age{};
    std::int32_t birthdayYear{};
    std::int32_t birthdayMonth{};
    std::int32_t birthdayDay{};
    std::string  country;
    std::string  province;
    std::string  city;
    std::int32_t level{};
    std::int32_t loginDays{};
    std::int64_t registerTime{};
    std::string  avatarUrl;
    bool         isBuddy{};
    bool         isVip{};
};

struct ProfilePatch {
    std::optional<std::string>  nickname;
    std::optional<std::string>  signature;
    std::optional<std::int32_t> sex;
    std::optional<std::int32_t> birthdayYear;
    std::optional<std::int32_t> birthdayMonth;
    std::optional<std::int32_t> birthdayDay;
};

struct OnlineStatusInfo {
    std::int32_t status{10};
    std::int32_t extStatus{};
    std::int32_t batteryStatus{};
    std::string  customText;
    std::int32_t customFaceId{};
};

struct UserStatusDetail {
    std::string  uid;
    std::int64_t uin{};
    std::int32_t status{};
    std::int32_t extStatus{};
    std::int32_t batteryStatus{};
    std::string  customText;
    std::int32_t customFaceId{};
    std::string  termDesc;
};

struct CustomFaceInfo {
    std::int32_t emojiId{};
    std::string  resId;
    std::string  filePath;
    std::string  url;
    std::string  md5;
    std::int32_t width{};
    std::int32_t height{};
    bool         isAnimated{};
    std::int32_t packageId{};
};

struct BaseEmojiInfo {
    std::string emojiId;
    std::string emojiName;
    std::string qzoneCode;
    std::string pngPath;
    std::string apngPath;
    std::string lottiePath;
};

struct MarketFaceDetail {
    std::string  emojiId;
    std::int32_t emojiPackageId{};
    std::string  key;
    std::string  faceName;
    std::int32_t width{200};
    std::int32_t height{200};
    std::string  path;
    std::string  url;
};

struct OcrTextDetection {
    std::string  text;
    std::int32_t confidence{};
};

struct OcrResult {
    std::string                   fullText;
    std::vector<OcrTextDetection> detections;
};

struct RecentContactItem {
    std::string  contactId;
    std::int32_t chatType{};
    std::string  peerUid;
    std::int64_t peerUin{};
    std::string  peerName;
    std::string  remark;
    std::string  msgId;
    std::int64_t msgTime{};
    std::int64_t unreadCount{};
    bool         pinned{};
    std::string  summary;
};

struct VersionInfo {
    std::string appName;
    std::string appVersion;
    std::string protocolVersion;
    std::string runtimeMode;
    std::string qqVersion;
    std::string buildId;
};

struct RuntimeStatusInfo {
    bool         online{};
    bool         good{};
    std::string  mode;
    std::string  phase;
    std::int64_t selfUin{};
    std::string  selfUid;
    std::int64_t messagesReceived{};
    std::int64_t messagesSent{};
    std::int64_t lastMessageTime{};
    std::int64_t uptimeMs{};
};

struct DeviceInfo {
    std::string platform;
    std::string arch;
    std::string deviceName;
    std::string osVersion;
    std::string kernelVersion;
};

struct MediaResourceInfo {
    std::string  fileId;
    std::string  fileName;
    std::string  path;
    std::string  url;
    std::string  md5;
    std::int64_t size{};
    std::int32_t width{};
    std::int32_t height{};
    std::int32_t duration{};
};

struct SearchUserResult {
    std::string  uid;
    std::int64_t uin{};
    std::string  nickname;
    std::string  remark;
    std::string  avatarUrl;
    std::string  qid;
    std::int32_t sex{};
    std::int32_t age{};
};

struct SearchGroupResult {
    std::int64_t groupId{};
    std::string  groupName;
    std::int32_t memberCount{};
    std::int32_t maxMemberCount{};
    std::string  avatarUrl;
    std::string  intro;
};

struct CollectionItemSummary {
    std::string  cid;
    std::int32_t category{};
    std::int32_t status{};
    std::int64_t createTime{};
    std::int64_t modifyTime{};
    std::int64_t authorUin{};
    std::string  authorName;
    std::string  summary;
};

struct GroupAlbumInfo {
    std::string  albumId;
    std::int64_t groupId{};
    std::string  name;
    std::string  desc;
    std::int64_t createTime{};
    std::int64_t updateTime{};
    std::int32_t totalMediaCount{};
    std::string  coverUrl;
};

struct GroupAlbumMediaInfo {
    std::string  lloc;
    std::string  albumId;
    std::string  batchId;
    std::int32_t mediaType{};
    std::string  url;
    std::int32_t width{};
    std::int32_t height{};
    std::int64_t uploadTime{};
    std::int64_t uploaderUin{};
};

struct FileAssistantItem {
    std::string  id;
    std::string  fileName;
    std::string  filePath;
    std::int64_t fileSize{};
    std::int32_t fileStatus{};
    std::int32_t progress{};
    std::int64_t sessionTime{};
    std::string  thumbPath;
};

struct FlashTransferFileSet {
    std::string  fileSetId;
    std::string  name;
    std::int64_t totalFileCount{};
    std::int64_t totalFileSize{};
    std::int64_t createTime{};
    std::int64_t expireTime{};
    std::string  shareLink;
    std::int32_t status{};
};

struct RobotFriendInfo {
    std::string  uid;
    std::int64_t uin{};
    std::string  name;
    std::string  desc;
    std::string  avatarUrl;
};

struct GuildSelfProfile {
    std::string tinyId;
    std::string nickname;
    std::string avatarUrl;
};

struct GuildSummaryInfo {
    std::string  guildId;
    std::string  guildName;
    std::string  guildNumber;
    std::string  avatarUrl;
    std::int64_t memberCount{};
    std::int64_t joinTime{};
};

struct GuildChannelInfo {
    std::string  guildId;
    std::string  channelId;
    std::string  channelName;
    std::int32_t channelType{};
    std::string  categoryId;
    std::string  categoryName;
};

} // namespace CloverNT::Nt
