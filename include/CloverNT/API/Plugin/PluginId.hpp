#pragma once

#include <string>
#include <string_view>

namespace CloverNT::Plugin::Detail {

inline constexpr char kSubUnitSeparator = '#';

[[nodiscard]] constexpr auto LogicalNameOf(const std::string_view ownerOrName) noexcept -> std::string_view {
    const auto sep = ownerOrName.find(kSubUnitSeparator);
    return sep == std::string_view::npos ? ownerOrName : ownerOrName.substr(0, sep);
}

[[nodiscard]] constexpr auto MakeUnitOwnerKey(const std::string_view pluginName, const std::string_view unitId)
        -> std::string {
    std::string out;
    out.reserve(pluginName.size() + 1 + unitId.size());
    out.append(pluginName);
    out.push_back(kSubUnitSeparator);
    out.append(unitId);
    return out;
}

} // namespace CloverNT::Plugin::Detail
