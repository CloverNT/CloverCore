#include <CloverNT/Core/Bindings/Nt/FriendBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtFriendApi::getList(std::optional<bool> forceRefresh) const -> Alka::Promise<std::vector<Nt::FriendInfo>> {
    return futureToJsPromise(Nt::client().friends().getList(forceRefresh.value_or(false)));
}

auto NtFriendApi::getCategories() const -> Alka::Promise<std::vector<Nt::FriendCategoryInfo>> {
    return futureToJsPromise(Nt::client().friends().getCategories());
}

auto NtFriendApi::getByUin(const UinParam userUin) const -> Alka::Promise<std::optional<Nt::FriendInfo>> {
    return futureToJsPromise(Nt::client().friends().getByUin(userUin.value));
}

auto NtFriendApi::isBuddy(const UinParam userUin) const -> Alka::Promise<bool> {
    return futureToJsPromise(Nt::client().friends().isBuddy(userUin.value));
}

auto NtFriendApi::setRemark(const UinParam userUin, std::string remark) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().setRemark(userUin.value, std::move(remark)));
}

auto NtFriendApi::setCategory(const UinParam userUin, const std::int32_t categoryId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().setCategory(userUin.value, categoryId));
}

auto NtFriendApi::addCategory(std::string name) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().addCategory(std::move(name)));
}

auto NtFriendApi::renameCategory(const std::int32_t categoryId, std::string newName) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().renameCategory(categoryId, std::move(newName)));
}

auto NtFriendApi::deleteCategory(const std::int32_t categoryId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().deleteCategory(categoryId));
}

auto NtFriendApi::setTop(const UinParam userUin, const bool isTop) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().setTop(userUin.value, isTop));
}

auto NtFriendApi::setSpecialCare(const UinParam userUin, const bool enable) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().setSpecialCare(userUin.value, enable));
}

auto NtFriendApi::setMsgNotify(const UinParam userUin, const bool enable) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().setMsgNotify(userUin.value, enable));
}

auto NtFriendApi::deleteFriend(const UinParam userUin, std::optional<bool> block) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().deleteFriend(userUin.value, block.value_or(false)));
}

auto NtFriendApi::sendLike(const UinParam userUin, std::optional<std::int32_t> times) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().sendLike(userUin.value, times.value_or(1)));
}

auto NtFriendApi::sendPoke(const UinParam userUin) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().sendPoke(userUin.value));
}

auto NtFriendApi::isBlacklisted(const UinParam userUin) const -> Alka::Promise<bool> {
    return futureToJsPromise(Nt::client().friends().isBlacklisted(userUin.value));
}

auto NtFriendApi::setBlock(const UinParam userUin, const bool block) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().setBlock(userUin.value, block));
}

auto NtFriendApi::requestAddFriend(const UinParam              userUin,
                                   std::optional<std::string>  message,
                                   std::optional<std::string>  remark,
                                   std::optional<std::int32_t> categoryId) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().requestAddFriend(
            userUin.value, message.value_or(""), remark.value_or(""), categoryId.value_or(0)));
}

auto NtFriendApi::getPendingRequests() const -> Alka::Promise<std::vector<Nt::FriendRequestInfo>> {
    return futureToJsPromise(Nt::client().friends().getPendingRequests());
}

auto NtFriendApi::handleRequest(std::string flag, const bool approve, std::optional<std::string> remark) const
        -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().handleRequest(std::move(flag), approve, remark.value_or("")));
}

auto NtFriendApi::getDoubtPendingRequests(std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::FriendRequestInfo>> {
    return futureToJsPromise(Nt::client().friends().getDoubtPendingRequests(count.value_or(50)));
}

auto NtFriendApi::approveDoubtRequest(std::string flagOrUid, std::optional<std::string> remark) const
        -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().approveDoubtRequest(std::move(flagOrUid), remark.value_or("")));
}

auto NtFriendApi::deleteDoubtRequest(std::string flagOrUid) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().friends().deleteDoubtRequest(std::move(flagOrUid)));
}

auto NtFriendApi::getShareCardArkJson(const UinParam userUin) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().friends().getShareCardArkJson(userUin.value));
}

} // namespace CloverNT::Core::Modules::bridge
