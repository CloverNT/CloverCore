#include <CloverNT/Core/Bindings/Nt/UserBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtUserApi::getProfile(const UinParam userUin, std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<Nt::UserProfile>> {
    return futureToJsPromise(Nt::client().user().getProfile(userUin.value, forceRefresh.value_or(false)));
}

auto NtUserApi::getProfileByUid(std::string uid, std::optional<bool> forceRefresh) const
        -> Alka::Promise<std::optional<Nt::UserProfile>> {
    return futureToJsPromise(Nt::client().user().getProfileByUid(std::move(uid), forceRefresh.value_or(false)));
}

auto NtUserApi::resolveUid(const UinParam userUin) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().user().resolveUid(userUin.value));
}

auto NtUserApi::resolveUin(std::string uid) const -> Alka::Promise<std::int64_t> {
    return futureToJsPromise(Nt::client().user().resolveUin(std::move(uid)));
}

auto NtUserApi::resolveUids(std::vector<UinParam> uins) const -> Alka::Promise<std::map<std::string, std::string>> {
    std::vector<std::int64_t> list;
    list.reserve(uins.size());
    for (const auto& u: uins) {
        list.push_back(u.value);
    }
    return futureToJsPromise(Nt::client().user().resolveUids(std::move(list)));
}

auto NtUserApi::resolveUins(std::vector<std::string> uids) const -> Alka::Promise<std::map<std::string, std::int64_t>> {
    return futureToJsPromise(Nt::client().user().resolveUins(std::move(uids)));
}

auto NtUserApi::getCachedUin(std::string uid) const -> std::int64_t {
    return Nt::client().user().getCachedUin(uid);
}

auto NtUserApi::getCachedUid(const UinParam userUin) const -> std::string {
    return Nt::client().user().getCachedUid(userUin.value);
}

auto NtUserApi::setSelfProfile(Nt::ProfilePatch patch) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().user().setSelfProfile(std::move(patch)));
}

auto NtUserApi::setSelfAvatar(std::string imageFile) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().user().setSelfAvatar(std::move(imageFile)));
}

auto NtUserApi::setOnlineStatus(Nt::OnlineStatusInfo status) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().user().setOnlineStatus(std::move(status)));
}

auto NtUserApi::getAvatarUrl(const UinParam userUin, std::optional<std::int32_t> size) const -> std::string {
    return Nt::client().user().getAvatarUrl(userUin.value, size.value_or(640));
}

auto NtUserApi::getGroupAvatarUrl(const UinParam groupId, std::optional<std::int32_t> size) const -> std::string {
    return Nt::client().user().getGroupAvatarUrl(groupId.value, size.value_or(640));
}

auto NtOnlineStatusApi::setStatus(Nt::OnlineStatusInfo status) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().onlineStatus().setStatus(std::move(status)));
}

auto NtOnlineStatusApi::getSelfStatus() const -> Alka::Promise<Nt::UserStatusDetail> {
    return futureToJsPromise(Nt::client().onlineStatus().getSelfStatus());
}

auto NtOnlineStatusApi::getUserStatus(const UinParam userUin, std::optional<bool> forceRefresh) const
        -> Alka::Promise<Nt::UserStatusDetail> {
    return futureToJsPromise(Nt::client().onlineStatus().getUserStatus(userUin.value, forceRefresh.value_or(false)));
}

auto NtOnlineStatusApi::getOnlineFriendStatuses() const -> Alka::Promise<std::vector<Nt::UserStatusDetail>> {
    return futureToJsPromise(Nt::client().onlineStatus().getOnlineFriendStatuses());
}

auto NtOnlineStatusApi::setLikeStatus(const UinParam              userUin,
                                      std::optional<std::int32_t> businessType,
                                      std::optional<bool>         like) const -> Alka::Promise<void> {
    return futureToJsPromise(
            Nt::client().onlineStatus().setLikeStatus(userUin.value, businessType.value_or(1), like.value_or(true)));
}

auto NtAvatarApi::getUserAvatarPath(const UinParam userUin, std::optional<std::int32_t> size) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().avatar().getUserAvatarPath(userUin.value, size.value_or(640)));
}

auto NtAvatarApi::forceDownloadUserAvatar(const UinParam userUin, std::optional<std::int32_t> size) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().avatar().forceDownloadUserAvatar(userUin.value, size.value_or(640)));
}

auto NtAvatarApi::getGroupAvatarPath(const UinParam groupId, std::optional<std::int32_t> size) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().avatar().getGroupAvatarPath(groupId.value, size.value_or(640)));
}

auto NtAvatarApi::forceDownloadGroupAvatar(const UinParam groupId, std::optional<std::int32_t> size) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().avatar().forceDownloadGroupAvatar(groupId.value, size.value_or(640)));
}

auto NtAvatarApi::getUserAvatarUrl(const UinParam userUin, std::optional<std::int32_t> size) const -> std::string {
    return Nt::client().avatar().getUserAvatarUrl(userUin.value, size.value_or(640));
}

auto NtAvatarApi::getGroupAvatarUrl(const UinParam groupId, std::optional<std::int32_t> size) const -> std::string {
    return Nt::client().avatar().getGroupAvatarUrl(groupId.value, size.value_or(640));
}

} // namespace CloverNT::Core::Modules::bridge
