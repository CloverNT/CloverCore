#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/CommonTypes.hpp>
#include <CloverNT/Nt/Types/RecentTypes.hpp>

#include <cstdint>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API RecentService {
public:
    [[nodiscard]] auto getList(std::int32_t count = 100) const -> Async::Future<std::vector<RecentContactItem>>;
    [[nodiscard]] auto setPinned(Peer peer, bool pinned) const -> Async::Future<>;
    [[nodiscard]] auto deleteRecentContact(Peer peer) const -> Async::Future<>;
    [[nodiscard]] auto clearRecentContacts() const -> Async::Future<>;
    [[nodiscard]] auto markRead(Peer peer) const -> Async::Future<>;
    [[nodiscard]] auto getUnreadCount() const -> Async::Future<std::int64_t>;
};

} // namespace CloverNT::Nt
