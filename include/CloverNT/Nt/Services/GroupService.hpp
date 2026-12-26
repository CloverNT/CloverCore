#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/GroupTypes.hpp>

#include <cstdint>
#include <optional>
#include <string>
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
            -> Async::Future<>;
    [[nodiscard]] auto muteMember(std::int64_t groupId, std::int64_t userUin, std::int32_t durationSeconds) const
            -> Async::Future<>;
    [[nodiscard]] auto muteAll(std::int64_t groupId, bool enable) const -> Async::Future<>;
    [[nodiscard]] auto setAdmin(std::int64_t groupId, std::int64_t userUin, bool enable) const -> Async::Future<>;
    [[nodiscard]] auto transferGroup(std::int64_t groupId, std::int64_t targetUin) const -> Async::Future<>;
    [[nodiscard]] auto setCard(std::int64_t groupId, std::int64_t userUin, std::string card) const -> Async::Future<>;
    [[nodiscard]] auto setSpecialTitle(std::int64_t groupId,
                                       std::int64_t userUin,
                                       std::string  specialTitle,
                                       std::int64_t durationSeconds = -1) const -> Async::Future<>;
    [[nodiscard]] auto setIdentityTitleInfo(std::int64_t groupId, std::int64_t userUin, std::int32_t titleId) const
            -> Async::Future<>;
    [[nodiscard]] auto setName(std::int64_t groupId, std::string groupName) const -> Async::Future<>;
    [[nodiscard]] auto setRemark(std::int64_t groupId, std::string remark) const -> Async::Future<>;
    [[nodiscard]] auto setMsgMask(std::int64_t groupId, std::int32_t maskType) const -> Async::Future<>;
    [[nodiscard]] auto setTop(std::int64_t groupId, bool isTop) const -> Async::Future<>;
    [[nodiscard]] auto setAvatar(std::int64_t groupId, std::string imageFile) const -> Async::Future<>;
    [[nodiscard]] auto quit(std::int64_t groupId) const -> Async::Future<>;
    [[nodiscard]] auto dismiss(std::int64_t groupId) const -> Async::Future<>;

    [[nodiscard]] auto getAnnouncements(std::int64_t groupId) const
            -> Async::Future<std::vector<GroupAnnouncementInfo>>;
    [[nodiscard]] auto
    sendAnnouncement(std::int64_t groupId, std::string content, std::string imageFile = {}, bool pinned = false) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto deleteAnnouncement(std::int64_t groupId, std::string noticeId) const -> Async::Future<>;

    [[nodiscard]] auto getEssenceMessages(std::int64_t groupId) const
            -> Async::Future<std::vector<GroupEssenceMessage>>;
    [[nodiscard]] auto addEssenceMessage(std::int64_t groupId, std::string msgId) const -> Async::Future<>;
    [[nodiscard]] auto removeEssenceMessage(std::int64_t groupId, std::string msgId) const -> Async::Future<>;
    [[nodiscard]] auto addEssenceMessageBySeq(std::int64_t groupId, std::int64_t msgSeq, std::int64_t msgRandom) const
            -> Async::Future<>;
    [[nodiscard]] auto removeEssenceMessageBySeq(std::int64_t groupId,
                                                 std::int64_t msgSeq,
                                                 std::int64_t msgRandom) const -> Async::Future<>;

    [[nodiscard]] auto getHonorInfo(std::int64_t groupId, std::string type = "all") const
            -> Async::Future<GroupHonorInfo>;
    [[nodiscard]] auto signIn(std::int64_t groupId) const -> Async::Future<>;
    [[nodiscard]] auto requestJoinGroup(std::int64_t groupId, std::string comment = {}) const -> Async::Future<>;
    [[nodiscard]] auto getShareCardArkJson(std::int64_t groupId) const -> Async::Future<std::string>;

    [[nodiscard]] auto getPendingRequests() const -> Async::Future<std::vector<GroupRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::string reason = {}) const -> Async::Future<>;
};

} // namespace CloverNT::Nt
