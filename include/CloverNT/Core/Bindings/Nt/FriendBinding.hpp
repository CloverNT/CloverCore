#pragma once
#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtFriendApi : public Alka::Trackable {
public:
    NtFriendApi() = default;

    [[nodiscard]] auto getList(std::optional<bool> forceRefresh) const -> Alka::Promise<std::vector<Nt::FriendInfo>>;
    [[nodiscard]] auto getCategories() const -> Alka::Promise<std::vector<Nt::FriendCategoryInfo>>;
    [[nodiscard]] auto getByUin(UinParam userUin) const -> Alka::Promise<std::optional<Nt::FriendInfo>>;
    [[nodiscard]] auto isBuddy(UinParam userUin) const -> Alka::Promise<bool>;

    [[nodiscard]] auto setRemark(UinParam userUin, std::string remark) const -> Alka::Promise<>;
    [[nodiscard]] auto setCategory(UinParam userUin, std::int32_t categoryId) const -> Alka::Promise<>;
    [[nodiscard]] auto addCategory(std::string name) const -> Alka::Promise<>;
    [[nodiscard]] auto renameCategory(std::int32_t categoryId, std::string newName) const -> Alka::Promise<>;
    [[nodiscard]] auto deleteCategory(std::int32_t categoryId) const -> Alka::Promise<>;
    [[nodiscard]] auto setTop(UinParam userUin, bool isTop) const -> Alka::Promise<>;
    [[nodiscard]] auto setSpecialCare(UinParam userUin, bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto setMsgNotify(UinParam userUin, bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto deleteFriend(UinParam userUin, std::optional<bool> block) const -> Alka::Promise<>;
    [[nodiscard]] auto sendLike(UinParam userUin, std::optional<std::int32_t> times) const -> Alka::Promise<>;
    [[nodiscard]] auto sendPoke(UinParam userUin) const -> Alka::Promise<>;

    [[nodiscard]] auto isBlacklisted(UinParam userUin) const -> Alka::Promise<bool>;
    [[nodiscard]] auto setBlock(UinParam userUin, bool block) const -> Alka::Promise<>;

    [[nodiscard]] auto requestAddFriend(UinParam                    userUin,
                                        std::optional<std::string>  message,
                                        std::optional<std::string>  remark,
                                        std::optional<std::int32_t> categoryId) const -> Alka::Promise<>;
    [[nodiscard]] auto getPendingRequests() const -> Alka::Promise<std::vector<Nt::FriendRequestInfo>>;
    [[nodiscard]] auto handleRequest(std::string flag, bool approve, std::optional<std::string> remark) const
            -> Alka::Promise<>;
    [[nodiscard]] auto getDoubtPendingRequests(std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::FriendRequestInfo>>;
    [[nodiscard]] auto approveDoubtRequest(std::string flagOrUid, std::optional<std::string> remark) const
            -> Alka::Promise<>;
    [[nodiscard]] auto deleteDoubtRequest(std::string flagOrUid) const -> Alka::Promise<>;
    [[nodiscard]] auto getShareCardArkJson(UinParam userUin) const -> Alka::Promise<std::string>;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtFriendApi>
    : Class<CloverNT::Core::Modules::bridge::NtFriendApi, "NtFriendApi"> {
    using F                       = CloverNT::Core::Modules::bridge::NtFriendApi;
    static constexpr auto doc     = "QQNT friend / buddy list, remark, categories, profile like, and friend requests.";
    static constexpr auto members = Alka::members(
            Alka::method<&F::getList>(arg("forceRefresh")),
            Alka::method<&F::getCategories>(),
            Alka::method<&F::getByUin>(arg("userUin")),
            Alka::method<&F::isBuddy>(arg("userUin")),
            Alka::method<&F::setRemark>(arg("userUin"), arg("remark")),
            Alka::method<&F::setCategory>(arg("userUin"), arg("categoryId")),
            Alka::method<&F::addCategory>(arg("name")),
            Alka::method<&F::renameCategory>(arg("categoryId"), arg("newName")),
            Alka::method<&F::deleteCategory>(arg("categoryId")),
            Alka::method<&F::setTop>(arg("userUin"), arg("isTop")),
            Alka::method<&F::setSpecialCare>(arg("userUin"), arg("enable")),
            Alka::method<&F::setMsgNotify>(arg("userUin"), arg("enable")),
            Alka::method<&F::deleteFriend>(arg("userUin"), arg("block")),
            Alka::method<&F::sendLike>(arg("userUin"), arg("times")),
            Alka::method<&F::sendPoke>(arg("userUin")),
            Alka::method<&F::isBlacklisted>(arg("userUin")),
            Alka::method<&F::setBlock>(arg("userUin"), arg("block")),
            Alka::method<&F::requestAddFriend>(arg("userUin"), arg("message"), arg("remark"), arg("categoryId")),
            Alka::method<&F::getPendingRequests>(),
            Alka::method<&F::handleRequest>(arg("flag"), arg("approve"), arg("remark")),
            Alka::method<&F::getDoubtPendingRequests>(arg("count")),
            Alka::method<&F::approveDoubtRequest>(arg("flagOrUid"), arg("remark")),
            Alka::method<&F::deleteDoubtRequest>(arg("flagOrUid")),
            Alka::method<&F::getShareCardArkJson>(arg("userUin")));
};
