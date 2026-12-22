#pragma once

#include <cstdint>
#include <string>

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

} // namespace CloverNT::Nt
