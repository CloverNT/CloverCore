#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace CloverNT::Nt {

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
