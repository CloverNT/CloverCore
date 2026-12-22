#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtSettingApi : public Alka::Trackable {
public:
    NtSettingApi() = default;

    [[nodiscard]] auto getAutoLoginSwitch() const -> Alka::Promise<bool>;
    [[nodiscard]] auto setAutoLoginSwitch(bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto loadUnitedConfig(std::string group) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto isUnitedConfigSwitchOn(std::string group) const -> Alka::Promise<bool>;
};

class NtCacheCleanApi : public Alka::Trackable {
public:
    NtCacheCleanApi() = default;

    [[nodiscard]] auto scanCache() const -> Alka::Promise<std::int64_t>;
    [[nodiscard]] auto clearChatCache(std::vector<Nt::Peer> peers) const -> Alka::Promise<>;
    [[nodiscard]] auto clearAllCache() const -> Alka::Promise<>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtSettingApi>
    : Class<CloverNT::Core::Bindings::NtSettingApi, "NtSettingApi"> {
    using S                       = CloverNT::Core::Bindings::NtSettingApi;
    static constexpr auto doc     = "QQNT Setting and UnitedConfig service.";
    static constexpr auto members = Alka::members(Alka::method<&S::getAutoLoginSwitch>(),
                                                  Alka::method<&S::setAutoLoginSwitch>(arg("enable")),
                                                  Alka::method<&S::loadUnitedConfig>(arg("group")),
                                                  Alka::method<&S::isUnitedConfigSwitchOn>(arg("group")));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtCacheCleanApi>
    : Class<CloverNT::Core::Bindings::NtCacheCleanApi, "NtCacheCleanApi"> {
    using S                       = CloverNT::Core::Bindings::NtCacheCleanApi;
    static constexpr auto doc     = "QQNT cache inspection and cleanup service.";
    static constexpr auto members = Alka::members(Alka::method<&S::scanCache>(),
                                                  Alka::method<&S::clearChatCache>(arg("peers")),
                                                  Alka::method<&S::clearAllCache>());
};
