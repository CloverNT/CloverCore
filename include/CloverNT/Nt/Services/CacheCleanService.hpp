#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/CommonTypes.hpp>

#include <cstdint>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API CacheCleanService {
public:
    [[nodiscard]] auto scanCache() const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto clearChatCache(std::vector<Peer> peers) const -> Async::Future<void>;
    [[nodiscard]] auto clearAllCache() const -> Async::Future<void>;
};

} // namespace CloverNT::Nt
