#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtSearchApi : public Alka::Trackable {
public:
    NtSearchApi() = default;

    [[nodiscard]] auto searchStranger(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchUserResult>>;
    [[nodiscard]] auto searchGroup(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchGroupResult>>;
    [[nodiscard]] auto searchLocalInfo(std::string keyword, std::optional<std::int32_t> searchType) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto clearSearchHistory() const -> Alka::Promise<>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtSearchApi> : Class<CloverNT::Core::Bindings::NtSearchApi, "NtSearchApi"> {
    using S                       = CloverNT::Core::Bindings::NtSearchApi;
    static constexpr auto doc     = "QQNT stranger, group, and local chat search service.";
    static constexpr auto members = Alka::members(Alka::method<&S::searchStranger>(arg("keyword")),
                                                  Alka::method<&S::searchGroup>(arg("keyword")),
                                                  Alka::method<&S::searchLocalInfo>(arg("keyword"), arg("searchType")),
                                                  Alka::method<&S::clearSearchHistory>());
};
