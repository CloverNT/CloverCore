#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/CommonTypes.hpp>
#include <CloverNT/Nt/Types/RobotTypes.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API RobotService {
public:
    [[nodiscard]] auto getAllRobots() const -> Async::Future<std::vector<RobotFriendInfo>>;
    [[nodiscard]] auto getRobotFunctions(Peer peer, std::int64_t robotUin) const -> Async::Future<std::string>;
    [[nodiscard]] auto resetConversation(std::int64_t robotUin) const -> Async::Future<void>;
};

} // namespace CloverNT::Nt
