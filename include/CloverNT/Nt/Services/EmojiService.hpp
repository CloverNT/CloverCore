#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/CommonTypes.hpp>
#include <CloverNT/Nt/Types/EmojiTypes.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API EmojiService {
public:
    [[nodiscard]] auto getFavEmojis(std::int32_t count = 100) const -> Async::Future<std::vector<CustomFaceInfo>>;
    [[nodiscard]] auto addFavEmoji(std::string imageFile) const -> Async::Future<>;
    [[nodiscard]] auto deleteFavEmojis(std::vector<std::string> resIds) const -> Async::Future<>;
    [[nodiscard]] auto fetchSysEmojis() const -> Async::Future<std::vector<BaseEmojiInfo>>;
    [[nodiscard]] auto downloadBaseEmoji(std::string emojiId) const -> Async::Future<std::string>;
    [[nodiscard]] auto fetchMarketFaceInfo(std::string  emojiId,
                                           std::string  key            = {},
                                           std::int32_t emojiPackageId = 0) const -> Async::Future<MarketFaceDetail>;
    [[nodiscard]] auto joinDragonEmoji(Peer peer, std::string msgId, std::int32_t emojiId) const -> Async::Future<>;
};

} // namespace CloverNT::Nt
