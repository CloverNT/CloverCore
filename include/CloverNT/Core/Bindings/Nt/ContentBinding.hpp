#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtCollectionApi : public Alka::Trackable {
public:
    NtCollectionApi() = default;

    [[nodiscard]] auto getList(std::optional<std::int32_t> category, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::CollectionItemSummary>>;
    [[nodiscard]] auto createTextCollection(std::string text) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto deleteCollections(std::vector<std::string> cidList) const -> Alka::Promise<>;
    [[nodiscard]] auto searchCollections(std::string keyword) const
            -> Alka::Promise<std::vector<Nt::CollectionItemSummary>>;
};

class NtAlbumApi : public Alka::Trackable {
public:
    NtAlbumApi() = default;

    [[nodiscard]] auto getGroupAlbums(UinParam groupId) const
            -> Alka::Promise<std::vector<Nt::GroupAlbumInfo>>;
    [[nodiscard]] auto createGroupAlbum(UinParam groupId, std::string name, std::optional<std::string> desc) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto deleteGroupAlbum(UinParam groupId, std::string albumId) const -> Alka::Promise<>;
    [[nodiscard]] auto getGroupAlbumMedias(UinParam groupId, std::string albumId) const
            -> Alka::Promise<std::vector<Nt::GroupAlbumMediaInfo>>;
    [[nodiscard]] auto quoteMessageToGroupAlbum(UinParam groupId, std::string albumId, std::string msgId) const
            -> Alka::Promise<>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtCollectionApi>
    : Class<CloverNT::Core::Bindings::NtCollectionApi, "NtCollectionApi"> {
    using C                       = CloverNT::Core::Bindings::NtCollectionApi;
    static constexpr auto doc     = "QQNT Collection (Weiyun favorites) service.";
    static constexpr auto members = Alka::members(Alka::method<&C::getList>(arg("category"), arg("count")),
                                                  Alka::method<&C::createTextCollection>(arg("text")),
                                                  Alka::method<&C::deleteCollections>(arg("cidList")),
                                                  Alka::method<&C::searchCollections>(arg("keyword")));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtAlbumApi>
    : Class<CloverNT::Core::Bindings::NtAlbumApi, "NtAlbumApi"> {
    using A                   = CloverNT::Core::Bindings::NtAlbumApi;
    static constexpr auto doc = "QQNT Group photo album service.";
    static constexpr auto members =
            Alka::members(Alka::method<&A::getGroupAlbums>(arg("groupId")),
                          Alka::method<&A::createGroupAlbum>(arg("groupId"), arg("name"), arg("desc")),
                          Alka::method<&A::deleteGroupAlbum>(arg("groupId"), arg("albumId")),
                          Alka::method<&A::getGroupAlbumMedias>(arg("groupId"), arg("albumId")),
                          Alka::method<&A::quoteMessageToGroupAlbum>(arg("groupId"), arg("albumId"), arg("msgId")));
};
