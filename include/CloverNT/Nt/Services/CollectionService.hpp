#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/ContentTypes.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API CollectionService {
public:
    [[nodiscard]] auto getList(std::int32_t category = 0, std::int32_t count = 50) const
            -> Async::Future<std::vector<CollectionItemSummary>>;
    [[nodiscard]] auto createTextCollection(std::string text) const -> Async::Future<std::string>;
    [[nodiscard]] auto deleteCollections(std::vector<std::string> cidList) const -> Async::Future<>;
    [[nodiscard]] auto searchCollections(std::string keyword) const
            -> Async::Future<std::vector<CollectionItemSummary>>;
};

} // namespace CloverNT::Nt
