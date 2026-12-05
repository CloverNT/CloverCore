#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtEmojiApi : public Alka::Trackable {
public:
    NtEmojiApi() = default;

    [[nodiscard]] auto getFavEmojis(std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::CustomFaceInfo>>;
    [[nodiscard]] auto addFavEmoji(std::string imageFile) const -> Alka::Promise<>;
    [[nodiscard]] auto deleteFavEmojis(std::vector<std::string> resIds) const -> Alka::Promise<>;
    [[nodiscard]] auto fetchSysEmojis() const -> Alka::Promise<std::vector<Nt::BaseEmojiInfo>>;
    [[nodiscard]] auto downloadBaseEmoji(std::string emojiId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto fetchMarketFaceInfo(std::string                 emojiId,
                                           std::optional<std::string>  key,
                                           std::optional<std::int32_t> emojiPackageId) const
            -> Alka::Promise<Nt::MarketFaceDetail>;
    [[nodiscard]] auto ocrImage(std::string imageFile) const -> Alka::Promise<Nt::OcrResult>;
    [[nodiscard]] auto joinDragonEmoji(Nt::Peer peer, std::string msgId, std::int32_t emojiId) const -> Alka::Promise<>;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtEmojiApi>
    : Class<CloverNT::Core::Modules::bridge::NtEmojiApi, "NtEmojiApi"> {
    using E                   = CloverNT::Core::Modules::bridge::NtEmojiApi;
    static constexpr auto doc = "QQNT favorite stickers, market faces, dragon emoji chain, and image OCR service.";
    static constexpr auto members =
            Alka::members(Alka::method<&E::getFavEmojis>(arg("count")),
                          Alka::method<&E::addFavEmoji>(arg("imageFile")),
                          Alka::method<&E::deleteFavEmojis>(arg("resIds")),
                          Alka::method<&E::fetchSysEmojis>(),
                          Alka::method<&E::downloadBaseEmoji>(arg("emojiId")),
                          Alka::method<&E::fetchMarketFaceInfo>(arg("emojiId"), arg("key"), arg("emojiPackageId")),
                          Alka::method<&E::ocrImage>(arg("imageFile")),
                          Alka::method<&E::joinDragonEmoji>(arg("peer"), arg("msgId"), arg("emojiId")));
};
