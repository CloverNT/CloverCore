#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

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

} // namespace CloverNT::Nt
