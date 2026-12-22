#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

class CloverNT_API AvatarService {
public:
    [[nodiscard]] auto getUserAvatarPath(std::int64_t userUin, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto forceDownloadUserAvatar(std::int64_t userUin, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getGroupAvatarPath(std::int64_t groupId, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto forceDownloadGroupAvatar(std::int64_t groupId, std::int32_t size = 640) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getUserAvatarUrl(std::int64_t userUin, std::int32_t size = 640) const -> std::string;
    [[nodiscard]] auto getGroupAvatarUrl(std::int64_t groupId, std::int32_t size = 640) const -> std::string;
};

} // namespace CloverNT::Nt
