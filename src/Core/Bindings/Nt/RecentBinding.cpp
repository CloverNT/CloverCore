#include <CloverNT/Core/Bindings/Nt/RecentBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtRecentApi::getList(std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::RecentContactItem>> {
    return FutureToJsPromise(Nt::Client().recent().getList(count.value_or(100)));
}

auto NtRecentApi::setPinned(Nt::Peer peer, const bool pinned) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().recent().setPinned(std::move(peer), pinned));
}

auto NtRecentApi::deleteRecentContact(Nt::Peer peer) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().recent().deleteRecentContact(std::move(peer)));
}

auto NtRecentApi::clearRecentContacts() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().recent().clearRecentContacts());
}

auto NtRecentApi::markRead(Nt::Peer peer) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().recent().markRead(std::move(peer)));
}

auto NtRecentApi::getUnreadCount() const -> Alka::Promise<std::int64_t> {
    return FutureToJsPromise(Nt::Client().recent().getUnreadCount());
}

} // namespace CloverNT::Core::Bindings
