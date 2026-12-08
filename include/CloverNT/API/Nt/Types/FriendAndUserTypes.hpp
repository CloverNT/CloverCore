#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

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

} // namespace CloverNT::Nt
