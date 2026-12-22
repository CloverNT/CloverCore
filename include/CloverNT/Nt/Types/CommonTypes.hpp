#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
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

} // namespace CloverNT::Nt
