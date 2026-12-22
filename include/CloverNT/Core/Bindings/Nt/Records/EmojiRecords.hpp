#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::CustomFaceInfo> : ReadonlyRecord<CloverNT::Nt::CustomFaceInfo, "CustomFaceInfo"> {
    static constexpr auto doc = "Saved favorite sticker / custom face.";
};

template <>
struct Alka::Bind<CloverNT::Nt::BaseEmojiInfo> : ReadonlyRecord<CloverNT::Nt::BaseEmojiInfo, "BaseEmojiInfo"> {
    static constexpr auto doc = "System QQ face resource metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::MarketFaceDetail>
    : ReadonlyRecord<CloverNT::Nt::MarketFaceDetail, "MarketFaceDetail"> {
    static constexpr auto doc = "Marketplace sticker metadata.";
};
