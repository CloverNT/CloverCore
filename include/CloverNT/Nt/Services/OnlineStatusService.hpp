#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/UserTypes.hpp>

#include <cstdint>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API OnlineStatusService {
public:
    [[nodiscard]] auto setStatus(OnlineStatusInfo status) const -> Async::Future<>;
    [[nodiscard]] auto getSelfStatus() const -> Async::Future<UserStatusDetail>;
    [[nodiscard]] auto getUserStatus(std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<UserStatusDetail>;
    [[nodiscard]] auto getOnlineFriendStatuses() const -> Async::Future<std::vector<UserStatusDetail>>;
    [[nodiscard]] auto setLikeStatus(std::int64_t userUin, std::int32_t businessType = 1, bool like = true) const
            -> Async::Future<>;
};

} // namespace CloverNT::Nt
