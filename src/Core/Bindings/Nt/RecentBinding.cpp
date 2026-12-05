#include <CloverNT/Core/Bindings/Nt/RecentBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtRecentApi::getList(std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::RecentContactItem>> {
    return futureToJsPromise(Nt::client().recent().getList(count.value_or(100)));
}

auto NtRecentApi::setPinned(Nt::Peer peer, const bool pinned) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().recent().setPinned(std::move(peer), pinned));
}

auto NtRecentApi::deleteRecentContact(Nt::Peer peer) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().recent().deleteRecentContact(std::move(peer)));
}

auto NtRecentApi::clearRecentContacts() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().recent().clearRecentContacts());
}

auto NtRecentApi::markRead(Nt::Peer peer) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().recent().markRead(std::move(peer)));
}

auto NtRecentApi::getUnreadCount() const -> Alka::Promise<std::int64_t> {
    return futureToJsPromise(Nt::client().recent().getUnreadCount());
}

} // namespace CloverNT::Core::Modules::bridge
