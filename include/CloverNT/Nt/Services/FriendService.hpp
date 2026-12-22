#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/FriendTypes.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API FriendService {
public:
    [[nodiscard]] auto getList(bool forceRefresh = false) const -> Async::Future<std::vector<FriendInfo>>;
    [[nodiscard]] auto getCategories() const -> Async::Future<std::vector<FriendCategoryInfo>>;
    [[nodiscard]] auto getByUin(std::int64_t userUin) const -> Async::Future<std::optional<FriendInfo>>;
    [[nodiscard]] auto isBuddy(std::int64_t userUin) const -> Async::Future<bool>;

    [[nodiscard]] auto setRemark(std::int64_t userUin, std::string remark) const -> Async::Future<>;
    [[nodiscard]] auto setCategory(std::int64_t userUin, std::int32_t categoryId) const -> Async::Future<>;
    [[nodiscard]] auto addCategory(std::string name) const -> Async::Future<>;
    [[nodiscard]] auto renameCategory(std::int32_t categoryId, std::string newName) const -> Async::Future<>;
    [[nodiscard]] auto deleteCategory(std::int32_t categoryId) const -> Async::Future<>;
    [[nodiscard]] auto setTop(std::int64_t userUin, bool isTop) const -> Async::Future<>;
    [[nodiscard]] auto setSpecialCare(std::int64_t userUin, bool enable) const -> Async::Future<>;
    [[nodiscard]] auto setMsgNotify(std::int64_t userUin, bool enable) const -> Async::Future<>;
    [[nodiscard]] auto deleteFriend(std::int64_t userUin, bool block = false) const -> Async::Future<>;
    [[nodiscard]] auto sendLike(std::int64_t userUin, std::int32_t times = 1) const -> Async::Future<>;
    [[nodiscard]] auto sendPoke(std::int64_t userUin) const -> Async::Future<>;

    [[nodiscard]] auto isBlacklisted(std::int64_t userUin) const -> Async::Future<bool>;
    [[nodiscard]] auto setBlock(std::int64_t userUin, bool block) const -> Async::Future<>;

    [[nodiscard]] auto requestAddFriend(std::int64_t userUin,
                                        std::string  message    = {},
                                        std::string  remark     = {},
                                        std::int32_t categoryId = 0) const -> Async::Future<>;
    [[nodiscard]] auto getPendingRequests() const -> Async::Future<std::vector<FriendRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::string remark = {}) const -> Async::Future<>;
    [[nodiscard]] auto getDoubtPendingRequests(std::int32_t count = 50) const
            -> Async::Future<std::vector<FriendRequestInfo>>;
    [[nodiscard]] auto approveDoubtRequest(std::string flagOrUid, std::string remark = {}) const -> Async::Future<>;
    [[nodiscard]] auto deleteDoubtRequest(std::string flagOrUid) const -> Async::Future<>;
    [[nodiscard]] auto getShareCardArkJson(std::int64_t userUin) const -> Async::Future<std::string>;
};

} // namespace CloverNT::Nt
