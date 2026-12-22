#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>

#include <string>

namespace CloverNT::Nt {

class CloverNT_API SettingService {
public:
    [[nodiscard]] auto getAutoLoginSwitch() const -> Async::Future<bool>;
    [[nodiscard]] auto setAutoLoginSwitch(bool enable) const -> Async::Future<>;
    [[nodiscard]] auto loadUnitedConfig(std::string group) const -> Async::Future<std::string>;
    [[nodiscard]] auto isUnitedConfigSwitchOn(std::string group) const -> Async::Future<bool>;
};

} // namespace CloverNT::Nt
