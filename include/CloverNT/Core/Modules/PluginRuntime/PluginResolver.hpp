#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Plugin/Manifest.hpp>
#include <CloverNT/Core/Modules/PluginRuntime.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Modules::Resolver {

inline constexpr std::string_view CorePluginName     = "CloverCore";
inline constexpr std::string_view DisabledMarkerFile = ".disabled";

using ManifestMap = std::map<std::string, PluginRuntime::ManifestEntry, std::less<>>;
using NameSet     = std::set<std::string, std::less<>>;

struct LoadSet {
    NameSet     selected;
    std::string log;
};

struct ParsedManifest {
    Plugin::Manifest                          manifest;
    std::vector<PluginRuntime::SubPluginSpec> subPlugins;
};

struct JsUnitOrderNode {
    std::string      key;
    std::string      name;
    std::uint64_t    loadSeq{};
    Plugin::Manifest manifest;
};

[[nodiscard]] bool versionMatches(Plugin::Manifest const& real, std::optional<Plugin::Version> const& required);
[[nodiscard]] bool supportsPlatform(Plugin::Manifest const& manifest);
[[nodiscard]] bool supportsPlatform(std::optional<std::string> const& platform);
[[nodiscard]] bool supportsEnvironment(Plugin::Manifest const& manifest);
[[nodiscard]] bool supportsEnvironment(std::vector<std::string> const& environments);
[[nodiscard]] bool supportsCurrentRuntime(Plugin::Manifest const& manifest);
[[nodiscard]] bool supportsCurrentRuntime(PluginRuntime::SubPluginSpec const& spec);
[[nodiscard]] bool manifestDependsOn(Plugin::Manifest const& manifest, std::string_view dependencyName);
[[nodiscard]] bool pluginTouchesView(Plugin::Plugin const& plugin) noexcept;
[[nodiscard]] bool isPluginDirectoryDisabled(std::filesystem::path const& directory) noexcept;

[[nodiscard]] auto loadParsedManifest(std::filesystem::path const& directory) -> Expected<ParsedManifest>;
[[nodiscard]] auto loadManifest(std::filesystem::path const& directory) -> Expected<Plugin::Manifest>;
[[nodiscard]] auto makeCoreManifest() -> Plugin::Manifest;

[[nodiscard]] auto resolveLoadSet(ManifestMap const& manifests) -> LoadSet;
[[nodiscard]] auto sortLoadOrder(ManifestMap const& manifests, NameSet const& selected)
        -> Expected<std::vector<std::string>>;
[[nodiscard]] auto sortJsUnitOrder(std::span<const JsUnitOrderNode>  units,
                                   std::span<const Plugin::Manifest> loadedManifests = {})
        -> std::vector<std::size_t>;

} // namespace CloverNT::Core::Modules::Resolver
