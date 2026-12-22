#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/UserTypes.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API UserService {
public:
    [[nodiscard]] auto getProfile(std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<std::optional<UserProfile>>;
    [[nodiscard]] auto getProfileByUid(std::string uid, bool forceRefresh = false) const
            -> Async::Future<std::optional<UserProfile>>;
    [[nodiscard]] auto resolveUid(std::int64_t userUin) const -> Async::Future<std::string>;
    [[nodiscard]] auto resolveUin(std::string uid) const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto resolveUids(std::vector<std::int64_t> uins) const
            -> Async::Future<std::map<std::string, std::string>>;
    [[nodiscard]] auto resolveUins(std::vector<std::string> uids) const
            -> Async::Future<std::map<std::string, std::int64_t>>;
    [[nodiscard]] auto getCachedUin(std::string_view uid) const noexcept -> std::int64_t;
    [[nodiscard]] auto getCachedUid(std::int64_t userUin) const -> std::string;

    [[nodiscard]] auto setSelfProfile(ProfilePatch patch) const -> Async::Future<>;
    [[nodiscard]] auto setSelfAvatar(std::string imageFile) const -> Async::Future<>;
    [[nodiscard]] auto setOnlineStatus(OnlineStatusInfo status) const -> Async::Future<>;

    [[nodiscard]] auto getAvatarUrl(std::int64_t userUin, std::int32_t size = 640) const -> std::string;
    [[nodiscard]] auto getGroupAvatarUrl(std::int64_t groupId, std::int32_t size = 640) const -> std::string;
};

} // namespace CloverNT::Nt
