#include <CloverNT/Core/Bindings/Nt/SearchBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtSearchApi::searchStranger(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchUserResult>> {
    return FutureToJsPromise(Nt::Client().search().searchStranger(std::move(keyword)));
}

auto NtSearchApi::searchGroup(std::string keyword) const -> Alka::Promise<std::vector<Nt::SearchGroupResult>> {
    return FutureToJsPromise(Nt::Client().search().searchGroup(std::move(keyword)));
}

auto NtSearchApi::searchLocalInfo(std::string keyword, std::optional<std::int32_t> searchType) const
        -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().search().searchLocalInfo(std::move(keyword), searchType.value_or(0)));
}

auto NtSearchApi::clearSearchHistory() const -> Alka::Promise<void> {
    return FutureToJsPromise(Nt::Client().search().clearSearchHistory());
}

} // namespace CloverNT::Core::Bindings
