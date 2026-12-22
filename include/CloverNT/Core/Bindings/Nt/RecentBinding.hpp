#pragma once
#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtRecentApi : public Alka::Trackable {
public:
    NtRecentApi() = default;

    [[nodiscard]] auto getList(std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::RecentContactItem>>;
    [[nodiscard]] auto setPinned(Nt::Peer peer, bool pinned) const -> Alka::Promise<>;
    [[nodiscard]] auto deleteRecentContact(Nt::Peer peer) const -> Alka::Promise<>;
    [[nodiscard]] auto clearRecentContacts() const -> Alka::Promise<>;
    [[nodiscard]] auto markRead(Nt::Peer peer) const -> Alka::Promise<>;
    [[nodiscard]] auto getUnreadCount() const -> Alka::Promise<std::int64_t>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtRecentApi> : Class<CloverNT::Core::Bindings::NtRecentApi, "NtRecentApi"> {
    using R                       = CloverNT::Core::Bindings::NtRecentApi;
    static constexpr auto doc     = "QQNT recent conversations, pin management, and unread counter service.";
    static constexpr auto members = Alka::members(Alka::method<&R::getList>(arg("count")),
                                                  Alka::method<&R::setPinned>(arg("peer"), arg("pinned")),
                                                  Alka::method<&R::deleteRecentContact>(arg("peer")),
                                                  Alka::method<&R::clearRecentContacts>(),
                                                  Alka::method<&R::markRead>(arg("peer")),
                                                  Alka::method<&R::getUnreadCount>());
};
