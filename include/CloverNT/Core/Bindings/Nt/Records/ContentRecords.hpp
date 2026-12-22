#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::SearchUserResult>
    : ReadonlyRecord<CloverNT::Nt::SearchUserResult, "SearchUserResult"> {
    static constexpr auto doc = "Stranger search hit.";
};

template <>
struct Alka::Bind<CloverNT::Nt::SearchGroupResult>
    : ReadonlyRecord<CloverNT::Nt::SearchGroupResult, "SearchGroupResult"> {
    static constexpr auto doc = "Group search hit.";
};

template <>
struct Alka::Bind<CloverNT::Nt::CollectionItemSummary>
    : ReadonlyRecord<CloverNT::Nt::CollectionItemSummary, "CollectionItemSummary"> {
    static constexpr auto doc = "QQ Collection (Weiyun favorite) item summary.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAlbumInfo> : ReadonlyRecord<CloverNT::Nt::GroupAlbumInfo, "GroupAlbumInfo"> {
    static constexpr auto doc = "QQ Group photo album metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::GroupAlbumMediaInfo>
    : ReadonlyRecord<CloverNT::Nt::GroupAlbumMediaInfo, "GroupAlbumMediaInfo"> {
    static constexpr auto doc = "Media item inside a QQ Group album.";
};
