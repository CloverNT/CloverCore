#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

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
    [[nodiscard]] auto joinDragonEmoji(Nt::Peer peer, std::string msgId, std::int32_t emojiId) const
            -> Alka::Promise<>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtEmojiApi>
    : Class<CloverNT::Core::Bindings::NtEmojiApi, "NtEmojiApi"> {
    using E                   = CloverNT::Core::Bindings::NtEmojiApi;
    static constexpr auto doc = "QQNT favorite stickers, market faces, and dragon emoji chain service.";
    static constexpr auto members =
            Alka::members(Alka::method<&E::getFavEmojis>(arg("count")),
                          Alka::method<&E::addFavEmoji>(arg("imageFile")),
                          Alka::method<&E::deleteFavEmojis>(arg("resIds")),
                          Alka::method<&E::fetchSysEmojis>(),
                          Alka::method<&E::downloadBaseEmoji>(arg("emojiId")),
                          Alka::method<&E::fetchMarketFaceInfo>(arg("emojiId"), arg("key"), arg("emojiPackageId")),
                          Alka::method<&E::joinDragonEmoji>(arg("peer"), arg("msgId"), arg("emojiId")));
};
