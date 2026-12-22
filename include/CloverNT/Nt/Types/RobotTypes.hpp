#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

struct RobotFriendInfo {
    std::string  uid;
    std::int64_t uin{};
    std::string  name;
    std::string  desc;
    std::string  avatarUrl;
};

} // namespace CloverNT::Nt
