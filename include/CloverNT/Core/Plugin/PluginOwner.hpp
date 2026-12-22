#pragma once

#include <string>
#include <string_view>
#include <utility>

#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>

namespace CloverNT::Core::Plugin {

using CloverNT::Plugin::Detail::kSubUnitSeparator;
using CloverNT::Plugin::Detail::LogicalNameOf;
using CloverNT::Plugin::Detail::MakeUnitOwnerKey;

inline void SetOwnerKey(CloverNT::Plugin::Plugin const* plugin, std::string ownerKey) {
    if (plugin != nullptr) {
        plugin->setOwnerKey(std::move(ownerKey));
    }
}

inline void ClearOwnerKey(CloverNT::Plugin::Plugin const* plugin) noexcept {
    if (plugin != nullptr) {
        plugin->clearOwnerKey();
    }
}

[[nodiscard]] inline auto OwnerKeyOf(CloverNT::Plugin::Plugin const& plugin) -> std::string {
    return plugin.ownerKey();
}

} // namespace CloverNT::Core::Plugin
