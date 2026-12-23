#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtGroupApi : public Alka::Trackable {
public:
    NtGroupApi() = default;

    [[nodiscard]] auto getList(std::optional<bool> forceRefresh) const -> Alka::Promise<std::vector<Nt::GroupInfo>>;
    [[nodiscard]] auto getInfo(UinParam groupId, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::optional<Nt::GroupInfo>>;
    [[nodiscard]] auto getMemberList(UinParam groupId, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::vector<Nt::GroupMemberInfo>>;
    [[nodiscard]] auto getMemberInfo(UinParam groupId, UinParam userUin, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::optional<Nt::GroupMemberInfo>>;
    [[nodiscard]] auto searchMembers(UinParam groupId, std::string keyword) const
            -> Alka::Promise<std::vector<Nt::GroupMemberInfo>>;
    [[nodiscard]] auto getShutUpMemberList(UinParam groupId) const -> Alka::Promise<std::vector<Nt::GroupMemberInfo>>;
    [[nodiscard]] auto getRemainAtAllCount(UinParam groupId) const -> Alka::Promise<Nt::GroupAtAllRemainInfo>;

    [[nodiscard]] auto kickMember(UinParam                   groupId,
                                  UinParam                   userUin,
                                  std::optional<bool>        rejectAddAgain,
                                  std::optional<std::string> reason) const -> Alka::Promise<>;
    [[nodiscard]] auto muteMember(UinParam groupId, UinParam userUin, std::int32_t durationSeconds) const
            -> Alka::Promise<>;
    [[nodiscard]] auto muteAll(UinParam groupId, bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto setAdmin(UinParam groupId, UinParam userUin, bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto transferGroup(UinParam groupId, UinParam targetUin) const -> Alka::Promise<>;
    [[nodiscard]] auto setCard(UinParam groupId, UinParam userUin, std::string card) const -> Alka::Promise<>;
    [[nodiscard]] auto setSpecialTitle(UinParam                    groupId,
                                       UinParam                    userUin,
                                       std::string                 specialTitle,
                                       std::optional<std::int64_t> durationSeconds) const -> Alka::Promise<>;
    [[nodiscard]] auto setIdentityTitleInfo(UinParam groupId, UinParam userUin, std::int32_t titleId) const
            -> Alka::Promise<>;
    [[nodiscard]] auto setName(UinParam groupId, std::string groupName) const -> Alka::Promise<>;
    [[nodiscard]] auto setRemark(UinParam groupId, std::string remark) const -> Alka::Promise<>;
    [[nodiscard]] auto setMsgMask(UinParam groupId, std::int32_t maskType) const -> Alka::Promise<>;
    [[nodiscard]] auto setTop(UinParam groupId, bool isTop) const -> Alka::Promise<>;
    [[nodiscard]] auto setAvatar(UinParam groupId, std::string imageFile) const -> Alka::Promise<>;
    [[nodiscard]] auto quit(UinParam groupId) const -> Alka::Promise<>;
    [[nodiscard]] auto dismiss(UinParam groupId) const -> Alka::Promise<>;

    [[nodiscard]] auto getAnnouncements(UinParam groupId) const
            -> Alka::Promise<std::vector<Nt::GroupAnnouncementInfo>>;
    [[nodiscard]] auto sendAnnouncement(UinParam                   groupId,
                                        std::string                content,
                                        std::optional<std::string> imageFile,
                                        std::optional<bool>        pinned) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto deleteAnnouncement(UinParam groupId, std::string noticeId) const -> Alka::Promise<>;

    [[nodiscard]] auto getEssenceMessages(UinParam groupId) const
            -> Alka::Promise<std::vector<Nt::GroupEssenceMessage>>;
    [[nodiscard]] auto addEssenceMessage(UinParam groupId, std::string msgId) const -> Alka::Promise<>;
    [[nodiscard]] auto removeEssenceMessage(UinParam groupId, std::string msgId) const -> Alka::Promise<>;
    [[nodiscard]] auto addEssenceMessageBySeq(UinParam groupId, std::int64_t msgSeq, std::int64_t msgRandom) const
            -> Alka::Promise<>;
    [[nodiscard]] auto removeEssenceMessageBySeq(UinParam groupId, std::int64_t msgSeq, std::int64_t msgRandom) const
            -> Alka::Promise<>;

    [[nodiscard]] auto getHonorInfo(UinParam groupId, std::optional<std::string> type) const
            -> Alka::Promise<Nt::GroupHonorInfo>;
    [[nodiscard]] auto signIn(UinParam groupId) const -> Alka::Promise<>;
    [[nodiscard]] auto requestJoinGroup(UinParam groupId, std::optional<std::string> comment) const -> Alka::Promise<>;
    [[nodiscard]] auto getShareCardArkJson(UinParam groupId) const -> Alka::Promise<std::string>;

    [[nodiscard]] auto getPendingRequests() const -> Alka::Promise<std::vector<Nt::GroupRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::optional<std::string> reason) const
            -> Alka::Promise<>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtGroupApi> : Class<CloverNT::Core::Bindings::NtGroupApi, "NtGroupApi"> {
    using G                       = CloverNT::Core::Bindings::NtGroupApi;
    static constexpr auto doc     = "QQNT group administration, bulletins, essence, honor, and join requests service.";
    static constexpr auto members = Alka::members(
            Alka::method<&G::getList>(arg("forceRefresh")),
            Alka::method<&G::getInfo>(arg("groupId"), arg("forceRefresh")),
            Alka::method<&G::getMemberList>(arg("groupId"), arg("forceRefresh")),
            Alka::method<&G::getMemberInfo>(arg("groupId"), arg("userUin"), arg("forceRefresh")),
            Alka::method<&G::searchMembers>(arg("groupId"), arg("keyword")),
            Alka::method<&G::getShutUpMemberList>(arg("groupId")),
            Alka::method<&G::getRemainAtAllCount>(arg("groupId")),
            Alka::method<&G::kickMember>(arg("groupId"), arg("userUin"), arg("rejectAddAgain"), arg("reason")),
            Alka::method<&G::muteMember>(arg("groupId"), arg("userUin"), arg("durationSeconds")),
            Alka::method<&G::muteAll>(arg("groupId"), arg("enable")),
            Alka::method<&G::setAdmin>(arg("groupId"), arg("userUin"), arg("enable")),
            Alka::method<&G::transferGroup>(arg("groupId"), arg("targetUin")),
            Alka::method<&G::setCard>(arg("groupId"), arg("userUin"), arg("card")),
            Alka::method<&G::setSpecialTitle>(
                    arg("groupId"), arg("userUin"), arg("specialTitle"), arg("durationSeconds")),
            Alka::method<&G::setIdentityTitleInfo>(arg("groupId"), arg("userUin"), arg("titleId")),
            Alka::method<&G::setName>(arg("groupId"), arg("groupName")),
            Alka::method<&G::setRemark>(arg("groupId"), arg("remark")),
            Alka::method<&G::setMsgMask>(arg("groupId"), arg("maskType")),
            Alka::method<&G::setTop>(arg("groupId"), arg("isTop")),
            Alka::method<&G::setAvatar>(arg("groupId"), arg("imageFile")),
            Alka::method<&G::quit>(arg("groupId")),
            Alka::method<&G::dismiss>(arg("groupId")),
            Alka::method<&G::getAnnouncements>(arg("groupId")),
            Alka::method<&G::sendAnnouncement>(arg("groupId"), arg("content"), arg("imageFile"), arg("pinned")),
            Alka::method<&G::deleteAnnouncement>(arg("groupId"), arg("noticeId")),
            Alka::method<&G::getEssenceMessages>(arg("groupId")),
            Alka::method<&G::addEssenceMessage>(arg("groupId"), arg("msgId")),
            Alka::method<&G::removeEssenceMessage>(arg("groupId"), arg("msgId")),
            Alka::method<&G::addEssenceMessageBySeq>(arg("groupId"), arg("msgSeq"), arg("msgRandom")),
            Alka::method<&G::removeEssenceMessageBySeq>(arg("groupId"), arg("msgSeq"), arg("msgRandom")),
            Alka::method<&G::getHonorInfo>(arg("groupId"), arg("type")),
            Alka::method<&G::signIn>(arg("groupId")),
            Alka::method<&G::requestJoinGroup>(arg("groupId"), arg("comment")),
            Alka::method<&G::getShareCardArkJson>(arg("groupId")),
            Alka::method<&G::getPendingRequests>(),
            Alka::method<&G::handleRequest>(arg("flag"), arg("approve"), arg("reason")));
};
