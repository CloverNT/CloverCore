#include <CloverNT/Core/Bindings/Nt/EmojiBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtEmojiApi::getFavEmojis(const std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::CustomFaceInfo>> {
    return futureToJsPromise(Nt::client().emoji().getFavEmojis(count.value_or(100)));
}

auto NtEmojiApi::addFavEmoji(std::string imageFile) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().emoji().addFavEmoji(std::move(imageFile)));
}

auto NtEmojiApi::deleteFavEmojis(std::vector<std::string> resIds) const -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().emoji().deleteFavEmojis(std::move(resIds)));
}

auto NtEmojiApi::fetchSysEmojis() const -> Alka::Promise<std::vector<Nt::BaseEmojiInfo>> {
    return futureToJsPromise(Nt::client().emoji().fetchSysEmojis());
}

auto NtEmojiApi::downloadBaseEmoji(std::string emojiId) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().emoji().downloadBaseEmoji(std::move(emojiId)));
}

auto NtEmojiApi::fetchMarketFaceInfo(std::string                       emojiId,
                                     std::optional<std::string>        key,
                                     const std::optional<std::int32_t> emojiPackageId) const
        -> Alka::Promise<Nt::MarketFaceDetail> {
    return futureToJsPromise(
            Nt::client().emoji().fetchMarketFaceInfo(std::move(emojiId), key.value_or(""), emojiPackageId.value_or(0)));
}

auto NtEmojiApi::ocrImage(std::string imageFile) const -> Alka::Promise<Nt::OcrResult> {
    return futureToJsPromise(Nt::client().emoji().ocrImage(std::move(imageFile)));
}

auto NtEmojiApi::joinDragonEmoji(Nt::Peer peer, std::string msgId, const std::int32_t emojiId) const
        -> Alka::Promise<> {
    return futureToJsPromise(Nt::client().emoji().joinDragonEmoji(std::move(peer), std::move(msgId), emojiId));
}

} // namespace CloverNT::Core::Modules::bridge
