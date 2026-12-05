#pragma once
#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtUserApi : public Alka::Trackable {
public:
    NtUserApi() = default;

    [[nodiscard]] auto getProfile(UinParam userUin, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::optional<Nt::UserProfile>>;
    [[nodiscard]] auto getProfileByUid(std::string uid, std::optional<bool> forceRefresh) const
            -> Alka::Promise<std::optional<Nt::UserProfile>>;
    [[nodiscard]] auto resolveUid(UinParam userUin) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto resolveUin(std::string uid) const -> Alka::Promise<std::int64_t>;
    [[nodiscard]] auto resolveUids(std::vector<UinParam> uins) const
            -> Alka::Promise<std::map<std::string, std::string>>;
    [[nodiscard]] auto resolveUins(std::vector<std::string> uids) const
            -> Alka::Promise<std::map<std::string, std::int64_t>>;
    [[nodiscard]] auto getCachedUin(std::string uid) const -> std::int64_t;
    [[nodiscard]] auto getCachedUid(UinParam userUin) const -> std::string;

    [[nodiscard]] auto setSelfProfile(Nt::ProfilePatch patch) const -> Alka::Promise<>;
    [[nodiscard]] auto setSelfAvatar(std::string imageFile) const -> Alka::Promise<>;
    [[nodiscard]] auto setOnlineStatus(Nt::OnlineStatusInfo status) const -> Alka::Promise<>;

    [[nodiscard]] auto getAvatarUrl(UinParam userUin, std::optional<std::int32_t> size) const -> std::string;
    [[nodiscard]] auto getGroupAvatarUrl(UinParam groupId, std::optional<std::int32_t> size) const -> std::string;
};

class NtOnlineStatusApi : public Alka::Trackable {
public:
    NtOnlineStatusApi() = default;

    [[nodiscard]] auto setStatus(Nt::OnlineStatusInfo status) const -> Alka::Promise<>;
    [[nodiscard]] auto getSelfStatus() const -> Alka::Promise<Nt::UserStatusDetail>;
    [[nodiscard]] auto getUserStatus(UinParam userUin, std::optional<bool> forceRefresh) const
            -> Alka::Promise<Nt::UserStatusDetail>;
    [[nodiscard]] auto getOnlineFriendStatuses() const -> Alka::Promise<std::vector<Nt::UserStatusDetail>>;
    [[nodiscard]] auto setLikeStatus(UinParam                    userUin,
                                     std::optional<std::int32_t> businessType,
                                     std::optional<bool>         like) const -> Alka::Promise<>;
};

class NtAvatarApi : public Alka::Trackable {
public:
    NtAvatarApi() = default;

    [[nodiscard]] auto getUserAvatarPath(UinParam userUin, std::optional<std::int32_t> size) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto forceDownloadUserAvatar(UinParam userUin, std::optional<std::int32_t> size) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto getGroupAvatarPath(UinParam groupId, std::optional<std::int32_t> size) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto forceDownloadGroupAvatar(UinParam groupId, std::optional<std::int32_t> size) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto getUserAvatarUrl(UinParam userUin, std::optional<std::int32_t> size) const -> std::string;
    [[nodiscard]] auto getGroupAvatarUrl(UinParam groupId, std::optional<std::int32_t> size) const -> std::string;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtUserApi>
    : Class<CloverNT::Core::Modules::bridge::NtUserApi, "NtUserApi"> {
    using U                       = CloverNT::Core::Modules::bridge::NtUserApi;
    static constexpr auto doc     = "QQNT user profile, uid/uin resolution, avatar, and online presence service.";
    static constexpr auto members = Alka::members(Alka::method<&U::getProfile>(arg("userUin"), arg("forceRefresh")),
                                                  Alka::method<&U::getProfileByUid>(arg("uid"), arg("forceRefresh")),
                                                  Alka::method<&U::resolveUid>(arg("userUin")),
                                                  Alka::method<&U::resolveUin>(arg("uid")),
                                                  Alka::method<&U::resolveUids>(arg("uins")),
                                                  Alka::method<&U::resolveUins>(arg("uids")),
                                                  Alka::method<&U::getCachedUin>(arg("uid")),
                                                  Alka::method<&U::getCachedUid>(arg("userUin")),
                                                  Alka::method<&U::setSelfProfile>(arg("patch")),
                                                  Alka::method<&U::setSelfAvatar>(arg("imageFile")),
                                                  Alka::method<&U::setOnlineStatus>(arg("status")),
                                                  Alka::method<&U::getAvatarUrl>(arg("userUin"), arg("size")),
                                                  Alka::method<&U::getGroupAvatarUrl>(arg("groupId"), arg("size")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtOnlineStatusApi>
    : Class<CloverNT::Core::Modules::bridge::NtOnlineStatusApi, "NtOnlineStatusApi"> {
    using O                   = CloverNT::Core::Modules::bridge::NtOnlineStatusApi;
    static constexpr auto doc = "QQNT self and friend online status & presence like service.";
    static constexpr auto members =
            Alka::members(Alka::method<&O::setStatus>(arg("status")),
                          Alka::method<&O::getSelfStatus>(),
                          Alka::method<&O::getUserStatus>(arg("userUin"), arg("forceRefresh")),
                          Alka::method<&O::getOnlineFriendStatuses>(),
                          Alka::method<&O::setLikeStatus>(arg("userUin"), arg("businessType"), arg("like")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtAvatarApi>
    : Class<CloverNT::Core::Modules::bridge::NtAvatarApi, "NtAvatarApi"> {
    using A                   = CloverNT::Core::Modules::bridge::NtAvatarApi;
    static constexpr auto doc = "QQNT native avatar local cache and download service.";
    static constexpr auto members =
            Alka::members(Alka::method<&A::getUserAvatarPath>(arg("userUin"), arg("size")),
                          Alka::method<&A::forceDownloadUserAvatar>(arg("userUin"), arg("size")),
                          Alka::method<&A::getGroupAvatarPath>(arg("groupId"), arg("size")),
                          Alka::method<&A::forceDownloadGroupAvatar>(arg("groupId"), arg("size")),
                          Alka::method<&A::getUserAvatarUrl>(arg("userUin"), arg("size")),
                          Alka::method<&A::getGroupAvatarUrl>(arg("groupId"), arg("size")));
};
