#include <CloverNT/Core/Bindings/Nt/GroupBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtGroupApi::getList(std::optional<bool> forceRefresh) const -> Alka::Promise<std::vector<Nt::GroupInfo>> {
    return futureToJsPromise(Nt::client().group().getList(forceRefresh.value_or(false)));
}

auto NtGroupApi::getInfo(const UinParam groupId, std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<Nt::GroupInfo>> {
    return futureToJsPromise(Nt::client().group().getInfo(groupId.value, forceRefresh.value_or(false)));
}

auto NtGroupApi::getMemberList(const UinParam groupId, std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::vector<Nt::GroupMemberInfo>> {
    return futureToJsPromise(Nt::client().group().getMemberList(groupId.value, forceRefresh.value_or(false)));
}

auto NtGroupApi::getMemberInfo(const UinParam groupId, const UinParam userUin, std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<Nt::GroupMemberInfo>> {
    return futureToJsPromise(
            Nt::client().group().getMemberInfo(groupId.value, userUin.value, forceRefresh.value_or(false)));
}

auto NtGroupApi::searchMembers(const UinParam groupId, std::string keyword) const
        -> Alka::Promise<std::vector<Nt::GroupMemberInfo>> {
    return futureToJsPromise(Nt::client().group().searchMembers(groupId.value, std::move(keyword)));
}

auto NtGroupApi::getShutUpMemberList(const UinParam groupId) const -> Alka::Promise<std::vector<Nt::GroupMemberInfo>> {
    return futureToJsPromise(Nt::client().group().getShutUpMemberList(groupId.value));
}

auto NtGroupApi::getRemainAtAllCount(const UinParam groupId) const -> Alka::Promise<Nt::GroupAtAllRemainInfo> {
    return futureToJsPromise(Nt::client().group().getRemainAtAllCount(groupId.value));
}

auto NtGroupApi::kickMember(const UinParam             groupId,
                            const UinParam             userUin,
                            std::optional<bool>        rejectAddAgain,
                            std::optional<std::string> reason) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().kickMember(
            groupId.value, userUin.value, rejectAddAgain.value_or(false), reason.value_or("")));
}

auto NtGroupApi::muteMember(const UinParam groupId, const UinParam userUin, const std::int32_t durationSeconds) const
        -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().muteMember(groupId.value, userUin.value, durationSeconds));
}

auto NtGroupApi::muteAll(const UinParam groupId, const bool enable) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().muteAll(groupId.value, enable));
}

auto NtGroupApi::setAdmin(const UinParam groupId, const UinParam userUin, const bool enable) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setAdmin(groupId.value, userUin.value, enable));
}

auto NtGroupApi::transferGroup(const UinParam groupId, const UinParam targetUin) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().transferGroup(groupId.value, targetUin.value));
}

auto NtGroupApi::setCard(const UinParam groupId, const UinParam userUin, std::string card) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setCard(groupId.value, userUin.value, std::move(card)));
}

auto NtGroupApi::setSpecialTitle(const UinParam              groupId,
                                 const UinParam              userUin,
                                 std::string                 specialTitle,
                                 std::optional<std::int64_t> durationSeconds) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setSpecialTitle(
            groupId.value, userUin.value, std::move(specialTitle), durationSeconds.value_or(-1)));
}

auto NtGroupApi::setIdentityTitleInfo(const UinParam             groupId,
                                      const UinParam             userUin,
                                      const std::int32_t         titleId,
                                      std::optional<std::string> titleText) const -> Alka::Promise<> {
    return futureToJsPromise(
            Nt::client().group().setIdentityTitleInfo(groupId.value, userUin.value, titleId, titleText.value_or("")));
}

auto NtGroupApi::setName(const UinParam groupId, std::string groupName) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setName(groupId.value, std::move(groupName)));
}

auto NtGroupApi::setRemark(const UinParam groupId, std::string remark) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setRemark(groupId.value, std::move(remark)));
}

auto NtGroupApi::setMsgMask(const UinParam groupId, const std::int32_t maskType) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setMsgMask(groupId.value, maskType));
}

auto NtGroupApi::setTop(const UinParam groupId, const bool isTop) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setTop(groupId.value, isTop));
}

auto NtGroupApi::setAvatar(const UinParam groupId, std::string imageFile) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().setAvatar(groupId.value, std::move(imageFile)));
}

auto NtGroupApi::quit(const UinParam groupId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().quit(groupId.value));
}

auto NtGroupApi::dismiss(const UinParam groupId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().dismiss(groupId.value));
}

auto NtGroupApi::getAnnouncements(const UinParam groupId) const
        -> Alka::Promise<std::vector<Nt::GroupAnnouncementInfo>> {
    return futureToJsPromise(Nt::client().group().getAnnouncements(groupId.value));
}

auto NtGroupApi::sendAnnouncement(const UinParam             groupId,
                                  std::string                content,
                                  std::optional<std::string> imageFile,
                                  std::optional<bool>        pinned) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().group().sendAnnouncement(
            groupId.value, std::move(content), imageFile.value_or(""), pinned.value_or(false)));
}

auto NtGroupApi::deleteAnnouncement(const UinParam groupId, std::string noticeId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().deleteAnnouncement(groupId.value, std::move(noticeId)));
}

auto NtGroupApi::getEssenceMessages(const UinParam groupId) const
        -> Alka::Promise<std::vector<Nt::GroupEssenceMessage>> {
    return futureToJsPromise(Nt::client().group().getEssenceMessages(groupId.value));
}

auto NtGroupApi::addEssenceMessage(const UinParam groupId, const std::int32_t messageId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().addEssenceMessage(groupId.value, messageId));
}

auto NtGroupApi::removeEssenceMessage(const UinParam groupId, const std::int32_t messageId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().removeEssenceMessage(groupId.value, messageId));
}

auto NtGroupApi::getHonorInfo(const UinParam groupId, std::optional<std::string> type) const
        -> Alka::Promise<Nt::GroupHonorInfo> {
    return futureToJsPromise(Nt::client().group().getHonorInfo(groupId.value, type.value_or("all")));
}

auto NtGroupApi::signIn(const UinParam groupId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().signIn(groupId.value));
}

auto NtGroupApi::requestJoinGroup(const UinParam groupId, std::optional<std::string> comment) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().requestJoinGroup(groupId.value, comment.value_or("")));
}

auto NtGroupApi::getShareCardArkJson(const UinParam groupId) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().group().getShareCardArkJson(groupId.value));
}

auto NtGroupApi::getPendingRequests() const -> Alka::Promise<std::vector<Nt::GroupRequestInfo>> {
    return futureToJsPromise(Nt::client().group().getPendingRequests());
}

auto NtGroupApi::handleRequest(std::string flag, const bool approve, std::optional<std::string> reason) const
        -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().group().handleRequest(std::move(flag), approve, reason.value_or("")));
}

} // namespace CloverNT::Core::Modules::bridge
