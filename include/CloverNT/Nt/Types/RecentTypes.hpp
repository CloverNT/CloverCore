#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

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

} // namespace CloverNT::Nt
