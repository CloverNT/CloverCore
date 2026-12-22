#include <CloverNT/Core/Bindings/Nt/ContentBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtCollectionApi::getList(std::optional<std::int32_t> category, std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::CollectionItemSummary>> {
    return FutureToJsPromise(Nt::Client().collection().getList(category.value_or(0), count.value_or(50)));
}

auto NtCollectionApi::createTextCollection(std::string text) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().collection().createTextCollection(std::move(text)));
}

auto NtCollectionApi::deleteCollections(std::vector<std::string> cidList) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().collection().deleteCollections(std::move(cidList)));
}

auto NtCollectionApi::searchCollections(std::string keyword) const
        -> Alka::Promise<std::vector<Nt::CollectionItemSummary>> {
    return FutureToJsPromise(Nt::Client().collection().searchCollections(std::move(keyword)));
}

auto NtAlbumApi::getGroupAlbums(const UinParam groupId) const
        -> Alka::Promise<std::vector<Nt::GroupAlbumInfo>> {
    return FutureToJsPromise(Nt::Client().album().getGroupAlbums(groupId.value));
}

auto NtAlbumApi::createGroupAlbum(const UinParam groupId, std::string name, std::optional<std::string> desc) const
        -> Alka::Promise<std::string> {
    return FutureToJsPromise(
            Nt::Client().album().createGroupAlbum(groupId.value, std::move(name), desc.value_or("")));
}

auto NtAlbumApi::deleteGroupAlbum(const UinParam groupId, std::string albumId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().album().deleteGroupAlbum(groupId.value, std::move(albumId)));
}

auto NtAlbumApi::getGroupAlbumMedias(const UinParam groupId, std::string albumId) const
        -> Alka::Promise<std::vector<Nt::GroupAlbumMediaInfo>> {
    return FutureToJsPromise(Nt::Client().album().getGroupAlbumMedias(groupId.value, std::move(albumId)));
}

auto NtAlbumApi::quoteMessageToGroupAlbum(const UinParam groupId, std::string albumId, std::string msgId) const
        -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().album().quoteMessageToGroupAlbum(
            groupId.value, std::move(albumId), std::move(msgId)));
}

} // namespace CloverNT::Core::Bindings
