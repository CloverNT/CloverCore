#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/SearchTypes.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API SearchService {
public:
    [[nodiscard]] auto searchStranger(std::string keyword) const -> Async::Future<std::vector<SearchUserResult>>;
    [[nodiscard]] auto searchGroup(std::string keyword) const -> Async::Future<std::vector<SearchGroupResult>>;
    [[nodiscard]] auto searchLocalInfo(std::string keyword, std::int32_t searchType = 0) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto clearSearchHistory() const -> Async::Future<>;
};

} // namespace CloverNT::Nt
