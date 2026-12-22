#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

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
