#include <CloverNT/Core/Bindings/Nt/SettingBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtSettingApi::getAutoLoginSwitch() const -> Alka::Promise<bool> {
    return FutureToJsPromise(Nt::Client().setting().getAutoLoginSwitch());
}

auto NtSettingApi::setAutoLoginSwitch(const bool enable) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().setting().setAutoLoginSwitch(enable));
}

auto NtSettingApi::loadUnitedConfig(std::string group) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().setting().loadUnitedConfig(std::move(group)));
}

auto NtSettingApi::isUnitedConfigSwitchOn(std::string group) const -> Alka::Promise<bool> {
    return FutureToJsPromise(Nt::Client().setting().isUnitedConfigSwitchOn(std::move(group)));
}

auto NtCacheCleanApi::scanCache() const -> Alka::Promise<std::int64_t> {
    return FutureToJsPromise(Nt::Client().cache().scanCache());
}

auto NtCacheCleanApi::clearChatCache(std::vector<Nt::Peer> peers) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().cache().clearChatCache(std::move(peers)));
}

auto NtCacheCleanApi::clearAllCache() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().cache().clearAllCache());
}

} // namespace CloverNT::Core::Bindings
