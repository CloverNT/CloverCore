#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Plugin/Manifest.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>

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

namespace CloverNT::Core::Plugin::Resolver {

inline constexpr std::string_view kCorePluginName     = "CloverCore";
inline constexpr std::string_view kDisabledMarkerFile = ".disabled";

using ManifestMap = std::map<std::string, PluginRuntime::ManifestEntry, std::less<>>;
using NameSet     = std::set<std::string, std::less<>>;

struct LoadSet {
    NameSet     selected;
    std::string log;
};

struct ParsedManifest {
    CloverNT::Plugin::Manifest                manifest;
    std::vector<PluginRuntime::SubPluginSpec> subPlugins;
};

struct JsUnitOrderNode {
    std::string                key;
    std::string                name;
    std::uint64_t              loadSeq{};
    CloverNT::Plugin::Manifest manifest;
};

[[nodiscard]] bool VersionMatches(CloverNT::Plugin::Manifest const&               real,
                                  std::optional<CloverNT::Plugin::Version> const& required);
[[nodiscard]] bool SupportsPlatform(CloverNT::Plugin::Manifest const& manifest);
[[nodiscard]] bool SupportsPlatform(std::optional<std::string> const& platform);
[[nodiscard]] bool SupportsEnvironment(CloverNT::Plugin::Manifest const& manifest);
[[nodiscard]] bool SupportsEnvironment(std::vector<std::string> const& environments);
[[nodiscard]] bool SupportsCurrentRuntime(CloverNT::Plugin::Manifest const& manifest);
[[nodiscard]] bool SupportsCurrentRuntime(PluginRuntime::SubPluginSpec const& spec);
[[nodiscard]] bool ManifestDependsOn(CloverNT::Plugin::Manifest const& manifest, std::string_view dependencyName);
[[nodiscard]] bool PluginTouchesView(CloverNT::Plugin::Plugin const& plugin) noexcept;
[[nodiscard]] bool IsPluginDirectoryDisabled(std::filesystem::path const& directory) noexcept;

[[nodiscard]] auto LoadParsedManifest(std::filesystem::path const& directory) -> Expected<ParsedManifest>;
[[nodiscard]] auto LoadManifest(std::filesystem::path const& directory) -> Expected<CloverNT::Plugin::Manifest>;
[[nodiscard]] auto MakeCoreManifest() -> CloverNT::Plugin::Manifest;

[[nodiscard]] auto ResolveLoadSet(ManifestMap const& manifests) -> LoadSet;
[[nodiscard]] auto SortLoadOrder(ManifestMap const& manifests, NameSet const& selected)
        -> Expected<std::vector<std::string>>;
[[nodiscard]] auto SortJsUnitOrder(std::span<const JsUnitOrderNode>            units,
                                   std::span<const CloverNT::Plugin::Manifest> loadedManifests = {})
        -> std::vector<std::size_t>;

} // namespace CloverNT::Core::Plugin::Resolver
