#pragma once
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API GroupService {
public:
    [[nodiscard]] auto getList(bool forceRefresh = false) const -> Async::Future<std::vector<GroupInfo>>;
    [[nodiscard]] auto getInfo(std::int64_t groupId, bool forceRefresh = false) const
            -> Async::Future<std::optional<GroupInfo>>;
    [[nodiscard]] auto getMemberList(std::int64_t groupId, bool forceRefresh = false) const
            -> Async::Future<std::vector<GroupMemberInfo>>;
    [[nodiscard]] auto getMemberInfo(std::int64_t groupId, std::int64_t userUin, bool forceRefresh = false) const
            -> Async::Future<std::optional<GroupMemberInfo>>;
    [[nodiscard]] auto searchMembers(std::int64_t groupId, std::string keyword) const
            -> Async::Future<std::vector<GroupMemberInfo>>;
    [[nodiscard]] auto getShutUpMemberList(std::int64_t groupId) const -> Async::Future<std::vector<GroupMemberInfo>>;
    [[nodiscard]] auto getRemainAtAllCount(std::int64_t groupId) const -> Async::Future<GroupAtAllRemainInfo>;

    [[nodiscard]] auto
    kickMember(std::int64_t groupId, std::int64_t userUin, bool rejectAddAgain = false, std::string reason = {}) const
            -> Async::Future<void>;
    [[nodiscard]] auto muteMember(std::int64_t groupId, std::int64_t userUin, std::int32_t durationSeconds) const
            -> Async::Future<void>;
    [[nodiscard]] auto muteAll(std::int64_t groupId, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto setAdmin(std::int64_t groupId, std::int64_t userUin, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto transferGroup(std::int64_t groupId, std::int64_t targetUin) const -> Async::Future<void>;
    [[nodiscard]] auto setCard(std::int64_t groupId, std::int64_t userUin, std::string card) const
            -> Async::Future<void>;
    [[nodiscard]] auto setSpecialTitle(std::int64_t groupId,
                                       std::int64_t userUin,
                                       std::string  specialTitle,
                                       std::int64_t durationSeconds = -1) const -> Async::Future<void>;
    [[nodiscard]] auto setIdentityTitleInfo(std::int64_t groupId,
                                            std::int64_t userUin,
                                            std::int32_t titleId,
                                            std::string  titleText = {}) const -> Async::Future<void>;
    [[nodiscard]] auto setName(std::int64_t groupId, std::string groupName) const -> Async::Future<void>;
    [[nodiscard]] auto setRemark(std::int64_t groupId, std::string remark) const -> Async::Future<void>;
    [[nodiscard]] auto setMsgMask(std::int64_t groupId, std::int32_t maskType) const -> Async::Future<void>;
    [[nodiscard]] auto setTop(std::int64_t groupId, bool isTop) const -> Async::Future<void>;
    [[nodiscard]] auto setAvatar(std::int64_t groupId, std::string imageFile) const -> Async::Future<void>;
    [[nodiscard]] auto quit(std::int64_t groupId) const -> Async::Future<void>;
    [[nodiscard]] auto dismiss(std::int64_t groupId) const -> Async::Future<void>;

    [[nodiscard]] auto getAnnouncements(std::int64_t groupId) const
            -> Async::Future<std::vector<GroupAnnouncementInfo>>;
    [[nodiscard]] auto
    sendAnnouncement(std::int64_t groupId, std::string content, std::string imageFile = {}, bool pinned = false) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto deleteAnnouncement(std::int64_t groupId, std::string noticeId) const -> Async::Future<void>;

    [[nodiscard]] auto getEssenceMessages(std::int64_t groupId) const
            -> Async::Future<std::vector<GroupEssenceMessage>>;
    [[nodiscard]] auto addEssenceMessage(std::int64_t groupId, std::int32_t messageId) const -> Async::Future<void>;
    [[nodiscard]] auto removeEssenceMessage(std::int64_t groupId, std::int32_t messageId) const -> Async::Future<void>;

    [[nodiscard]] auto getHonorInfo(std::int64_t groupId, std::string type = "all") const
            -> Async::Future<GroupHonorInfo>;
    [[nodiscard]] auto signIn(std::int64_t groupId) const -> Async::Future<void>;
    [[nodiscard]] auto requestJoinGroup(std::int64_t groupId, std::string comment = {}) const -> Async::Future<void>;
    [[nodiscard]] auto getShareCardArkJson(std::int64_t groupId) const -> Async::Future<std::string>;

    [[nodiscard]] auto getPendingRequests() const -> Async::Future<std::vector<GroupRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::string reason = {}) const
            -> Async::Future<void>;
};

class CloverNT_API FriendService {
public:
    [[nodiscard]] auto getList(bool forceRefresh = false) const -> Async::Future<std::vector<FriendInfo>>;
    [[nodiscard]] auto getCategories() const -> Async::Future<std::vector<FriendCategoryInfo>>;
    [[nodiscard]] auto getByUin(std::int64_t userUin) const -> Async::Future<std::optional<FriendInfo>>;
    [[nodiscard]] auto isBuddy(std::int64_t userUin) const -> Async::Future<bool>;

    [[nodiscard]] auto setRemark(std::int64_t userUin, std::string remark) const -> Async::Future<void>;
    [[nodiscard]] auto setCategory(std::int64_t userUin, std::int32_t categoryId) const -> Async::Future<void>;
    [[nodiscard]] auto addCategory(std::string name) const -> Async::Future<void>;
    [[nodiscard]] auto renameCategory(std::int32_t categoryId, std::string newName) const -> Async::Future<void>;
    [[nodiscard]] auto deleteCategory(std::int32_t categoryId) const -> Async::Future<void>;
    [[nodiscard]] auto setTop(std::int64_t userUin, bool isTop) const -> Async::Future<void>;
    [[nodiscard]] auto setSpecialCare(std::int64_t userUin, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto setMsgNotify(std::int64_t userUin, bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto deleteFriend(std::int64_t userUin, bool block = false) const -> Async::Future<void>;
    [[nodiscard]] auto sendLike(std::int64_t userUin, std::int32_t times = 1) const -> Async::Future<void>;
    [[nodiscard]] auto sendPoke(std::int64_t userUin) const -> Async::Future<void>;

    [[nodiscard]] auto isBlacklisted(std::int64_t userUin) const -> Async::Future<bool>;
    [[nodiscard]] auto setBlock(std::int64_t userUin, bool block) const -> Async::Future<void>;

    [[nodiscard]] auto requestAddFriend(std::int64_t userUin,
                                        std::string  message    = {},
                                        std::string  remark     = {},
                                        std::int32_t categoryId = 0) const -> Async::Future<void>;
    [[nodiscard]] auto getPendingRequests() const -> Async::Future<std::vector<FriendRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::string remark = {}) const
            -> Async::Future<void>;
    [[nodiscard]] auto getDoubtPendingRequests(std::int32_t count = 50) const
            -> Async::Future<std::vector<FriendRequestInfo>>;
    [[nodiscard]] auto approveDoubtRequest(std::string flagOrUid, std::string remark = {}) const -> Async::Future<void>;
    [[nodiscard]] auto deleteDoubtRequest(std::string flagOrUid) const -> Async::Future<void>;
    [[nodiscard]] auto getShareCardArkJson(std::int64_t userUin) const -> Async::Future<std::string>;
};

} // namespace CloverNT::Nt
