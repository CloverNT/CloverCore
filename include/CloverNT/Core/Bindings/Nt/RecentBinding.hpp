#pragma once
#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtRecentApi : public Alka::Trackable {
public:
    NtRecentApi() = default;

    [[nodiscard]] auto getList(std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::RecentContactItem>>;
    [[nodiscard]] auto setPinned(Nt::Peer peer, bool pinned) const -> Alka::Promise<void>;
    [[nodiscard]] auto deleteRecentContact(Nt::Peer peer) const -> Alka::Promise<void>;
    [[nodiscard]] auto clearRecentContacts() const -> Alka::Promise<void>;
    [[nodiscard]] auto markRead(Nt::Peer peer) const -> Alka::Promise<void>;
    [[nodiscard]] auto getUnreadCount() const -> Alka::Promise<std::int64_t>;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtRecentApi>
    : Class<CloverNT::Core::Modules::bridge::NtRecentApi, "NtRecentApi"> {
    using R                       = CloverNT::Core::Modules::bridge::NtRecentApi;
    static constexpr auto doc     = "QQNT recent conversations, pin management, and unread counter service.";
    static constexpr auto members = Alka::members(Alka::method<&R::getList>(arg("count")),
                                                  Alka::method<&R::setPinned>(arg("peer"), arg("pinned")),
                                                  Alka::method<&R::deleteRecentContact>(arg("peer")),
                                                  Alka::method<&R::clearRecentContacts>(),
                                                  Alka::method<&R::markRead>(arg("peer")),
                                                  Alka::method<&R::getUnreadCount>());
};
