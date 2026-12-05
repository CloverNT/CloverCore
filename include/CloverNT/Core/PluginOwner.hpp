#pragma once

#include <string>
#include <string_view>

#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>

namespace CloverNT::Plugin::Detail {

inline constexpr char kSubUnitSeparator = '#';

[[nodiscard]] constexpr auto logicalNameOf(const std::string_view ownerOrName) noexcept -> std::string_view {
    const auto sep = ownerOrName.find(kSubUnitSeparator);
    return sep == std::string_view::npos ? ownerOrName : ownerOrName.substr(0, sep);
}

[[nodiscard]] constexpr auto makeUnitOwnerKey(const std::string_view pluginName, const std::string_view unitId)
        -> std::string {
    std::string out;
    out.reserve(pluginName.size() + 1 + unitId.size());
    out.append(pluginName);
    out.push_back(kSubUnitSeparator);
    out.append(unitId);
    return out;
}

CloverNT_API void               setOwnerKey(Plugin const* plugin, std::string ownerKey);
CloverNT_API void               clearOwnerKey(Plugin const* plugin) noexcept;
[[nodiscard]] CloverNT_API auto ownerKeyOf(Plugin const& plugin) -> std::string;

} // namespace CloverNT::Plugin::Detail
