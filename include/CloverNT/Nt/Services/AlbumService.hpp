#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/ContentTypes.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API AlbumService {
public:
    [[nodiscard]] auto getGroupAlbums(std::int64_t groupId) const -> Async::Future<std::vector<GroupAlbumInfo>>;
    [[nodiscard]] auto createGroupAlbum(std::int64_t groupId, std::string name, std::string desc = {}) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto deleteGroupAlbum(std::int64_t groupId, std::string albumId) const -> Async::Future<>;
    [[nodiscard]] auto getGroupAlbumMedias(std::int64_t groupId, std::string albumId) const
            -> Async::Future<std::vector<GroupAlbumMediaInfo>>;
    [[nodiscard]] auto quoteMessageToGroupAlbum(std::int64_t groupId, std::string albumId, std::string msgId) const
            -> Async::Future<>;
};

} // namespace CloverNT::Nt
