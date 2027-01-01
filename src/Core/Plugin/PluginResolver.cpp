#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/MixedPlugin.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Plugin/PluginResolver.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace CloverNT::Core::Plugin::Resolver {
namespace {

    namespace ApiPlugin = CloverNT::Plugin;

    auto ManifestError(std::string message, const ErrorCategory category = ErrorCategory::Plugin)
            -> std::unexpected<Error> {
        return Unexpected(MakeError(category, CommonErrorCode::ParseFailed, std::move(message)));
    }

    Expected<std::optional<ApiPlugin::Version>> ParseVersionValue(nlohmann::json const& value) {
        if (value.is_null()) {
            return std::nullopt;
        }
        if (!value.is_string()) {
            return ManifestError("version value must be a string");
        }
        const auto text = value.get<std::string>();
        if (text.empty() || text == "*") {
            return std::nullopt;
        }
        auto parsed = ApiPlugin::Version::parse(text);
        if (!parsed) {
            return ManifestError("invalid version: " + text);
        }
        return parsed;
    }

    Expected<void>
    ReadDependencyMap(nlohmann::json const& json, const std::string_view key, ApiPlugin::DependencyMap& out) {
        const auto keyName = std::string(key);
        if (!json.contains(keyName)) {
            return {};
        }
        auto const& value = json.at(keyName);
        if (!value.is_object()) {
            return ManifestError(keyName + " must be an object");
        }
        for (auto const& [name, versionJson]: value.items()) {
            auto version = ParseVersionValue(versionJson);
            if (!version) {
                return ManifestError(std::format("{}.{}: {}", keyName, name, version.error().message));
            }
            out.emplace(name, version.value());
        }
        return {};
    }

    Expected<void>
    ReadOptionalString(nlohmann::json const& json, const std::string_view key, std::optional<std::string>& out) {
        const auto keyName = std::string(key);
        if (!json.contains(keyName)) {
            return {};
        }
        if (!json.at(keyName).is_string()) {
            return ManifestError(keyName + " must be a string");
        }
        out = json.at(keyName).get<std::string>();
        return {};
    }

    Expected<void>
    ReadOptionalFormat(nlohmann::json const& json, const std::string_view prefix, std::optional<std::string>& out) {
        if (!json.contains("format") || json.at("format").is_null()) {
            return {};
        }
        if (!json.at("format").is_string()) {
            return ManifestError(std::string(prefix) + "format must be a string");
        }
        const auto val = json.at("format").get<std::string>();
        if (val != "esm" && val != "cjs") {
            return ManifestError(std::string(prefix) + "format must be 'esm' or 'cjs'");
        }
        out = val;
        return {};
    }

    Expected<void> ReadOptionalStorage(nlohmann::json const& json, std::optional<std::string>& out) {
        if (!json.contains("storage") || json.at("storage").is_null()) {
            return {};
        }
        if (!json.at("storage").is_string()) {
            return ManifestError("storage must be a string");
        }
        const auto val = json.at("storage").get<std::string>();
        if (val != "sqlite" && val != "json") {
            return ManifestError("storage must be 'sqlite' or 'json'");
        }
        out = val;
        return {};
    }

    Expected<void> ReadOptionalLoadOrder(nlohmann::json const& json, std::optional<std::string>& out) {
        if (!json.contains("loadOrder") || json.at("loadOrder").is_null()) {
            return {};
        }
        if (!json.at("loadOrder").is_string()) {
            return ManifestError("loadOrder must be a string");
        }
        const auto val = json.at("loadOrder").get<std::string>();
        if (val != "first" && val != "normal" && val != "last") {
            return ManifestError("loadOrder must be 'first', 'normal', or 'last'");
        }
        out = val;
        return {};
    }

    Expected<void> ReadOptionalRendererOptions(nlohmann::json const&                      json,
                                               const std::string_view                     prefix,
                                               std::optional<ApiPlugin::RendererOptions>& out) {
        if (!json.contains("rendererOptions") || json.at("rendererOptions").is_null()) {
            return {};
        }
        const auto& obj = json.at("rendererOptions");
        if (!obj.is_object()) {
            return ManifestError(std::string(prefix) + "rendererOptions must be an object");
        }
        ApiPlugin::RendererOptions opts{};
        if (obj.contains("loadStage") && !obj.at("loadStage").is_null()) {
            if (!obj.at("loadStage").is_string()) {
                return ManifestError(std::string(prefix) + "rendererOptions.loadStage must be a string");
            }
            const auto stage = obj.at("loadStage").get<std::string>();
            if (stage != "early" && stage != "ready") {
                return ManifestError(std::string(prefix) + "rendererOptions.loadStage must be 'early' or 'ready'");
            }
            opts.loadStage = stage;
        }
        if (obj.contains("bindShim") && !obj.at("bindShim").is_null()) {
            if (!obj.at("bindShim").is_boolean()) {
                return ManifestError(std::string(prefix) + "rendererOptions.bindShim must be a boolean");
            }
            opts.bindShim = obj.at("bindShim").get<bool>();
        }
        out = std::move(opts);
        return {};
    }

    constexpr std::uint8_t kLoadOrderFirst  = 0;
    constexpr std::uint8_t kLoadOrderNormal = 1;
    constexpr std::uint8_t kLoadOrderLast   = 2;

    [[nodiscard]] auto LoadOrderRank(ApiPlugin::Manifest const& manifest) noexcept -> std::uint8_t {
        if (!manifest.loadOrder) {
            return kLoadOrderNormal;
        }
        if (*manifest.loadOrder == "first") {
            return kLoadOrderFirst;
        }
        if (*manifest.loadOrder == "last") {
            return kLoadOrderLast;
        }
        return kLoadOrderNormal;
    }

    struct LoadQueueKey {
        std::uint8_t effectiveRank{kLoadOrderNormal};
        std::uint8_t ownRank{kLoadOrderNormal};
        std::string  name;

        [[nodiscard]] bool operator>(LoadQueueKey const& other) const noexcept {
            if (effectiveRank != other.effectiveRank) {
                return effectiveRank > other.effectiveRank;
            }
            if (ownRank != other.ownRank) {
                return ownRank > other.ownRank;
            }
            return name > other.name;
        }
    };

    auto ComputeEffectiveLoadRanks(std::map<std::string, std::uint8_t, std::less<>> const& ownRanks,
                                   std::map<std::string, NameSet, std::less<>> const&      edges)
            -> std::map<std::string, std::uint8_t, std::less<>> {
        auto effective = ownRanks;

        // Pull normal prerequisites of `"first"` plugins ahead of unrelated normal plugins without
        // overriding explicit `"last"` hints or introducing synthetic edges that could create cycles.
        std::map<std::string, std::vector<std::string>, std::less<>> reverseEdges;
        std::vector<std::string>                                     stack;
        for (auto const& [from, targets]: edges) {
            for (auto const& to: targets) {
                reverseEdges[to].push_back(from);
            }
        }
        for (auto const& [name, rank]: effective) {
            if (rank == kLoadOrderFirst) {
                stack.push_back(name);
            }
        }
        while (!stack.empty()) {
            auto cur = std::move(stack.back());
            stack.pop_back();
            const auto it = reverseEdges.find(cur);
            if (it == reverseEdges.end()) {
                continue;
            }
            for (auto const& prereq: it->second) {
                const auto ownIt = ownRanks.find(prereq);
                const auto effIt = effective.find(prereq);
                if (ownIt != ownRanks.end() && effIt != effective.end() && ownIt->second == kLoadOrderNormal &&
                    effIt->second > kLoadOrderFirst) {
                    effIt->second = kLoadOrderFirst;
                    stack.push_back(prereq);
                }
            }
        }
        return effective;
    }

    Expected<void> ReadRequiredString(nlohmann::json const& json, const std::string_view key, std::string& out) {
        const auto keyName = std::string(key);
        if (!json.contains(keyName) || !json.at(keyName).is_string() || json.at(keyName).get<std::string>().empty()) {
            return ManifestError(keyName + " must be a non-empty string");
        }
        out = json.at(keyName).get<std::string>();
        return {};
    }

    Expected<void>
    ReadEnvironments(nlohmann::json const& json, const std::string_view key, std::vector<std::string>& out) {
        const auto keyName = std::string(key);
        if (!json.contains(keyName) || json.at(keyName).is_null()) {
            return {};
        }
        const auto& val = json.at(keyName);
        if (val.is_string()) {
            if (const auto text = val.get<std::string>(); !text.empty()) {
                out.push_back(text);
            }
            return {};
        }
        if (!val.is_array()) {
            return ManifestError(keyName + " must be an array of strings");
        }
        for (const auto& elem: val) {
            if (!elem.is_string() || elem.get<std::string>().empty()) {
                return ManifestError(keyName + " entries must be non-empty strings");
            }
            out.push_back(elem.get<std::string>());
        }
        return {};
    }

    void AddDependencyClosure(std::string const& name, ManifestMap const& manifests, NameSet& selected) {
        const auto manifestIt = manifests.find(name);
        if (manifestIt == manifests.end() ||
            (name != kCorePluginName && IsPluginDirectoryDisabled(manifestIt->second.directory))) {
            return;
        }
        if (!selected.emplace(name).second) {
            return;
        }

        for (const auto& dependency: manifestIt->second.manifest.dependencies | std::views::keys) {
            if (auto depIt = manifests.find(dependency);
                depIt != manifests.end() && !IsPluginDirectoryDisabled(depIt->second.directory)) {
                AddDependencyClosure(dependency, manifests, selected);
            }
        }
        for (auto const& [dependency, version]: manifestIt->second.manifest.optionalDependencies) {
            if (auto dependencyIt = manifests.find(dependency);
                dependencyIt != manifests.end() && !IsPluginDirectoryDisabled(dependencyIt->second.directory) &&
                VersionMatches(dependencyIt->second.manifest, version)) {
                AddDependencyClosure(dependency, manifests, selected);
            }
        }
    }

    [[nodiscard]] bool IsValidPluginNameSyntax(const std::string_view name) noexcept {
        if (name.empty() || name == "." || name == "..") {
            return false;
        }
        for (const unsigned char ch: name) {
            if (ch < 0x20 || ch == 0x7f || ch == '/' || ch == '\\' || ch == ':' || ch == '#') {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool IsValidUnitIdSyntax(const std::string_view id) noexcept {
        if (id.empty()) {
            return false;
        }
        for (const unsigned char ch: id) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                            ch == '_' || ch == '-';
            if (!ok) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool IsValidSubUnitType(const std::string_view type) noexcept {
        if (type.empty() || type == "raw" || type == "mixed" || type == "clover" || type == "cloverjs" ||
            type == "clovermixed") {
            return false;
        }
        return !type.contains(':') && !type.contains('#');
    }

    [[nodiscard]] auto ValidateRelativeEntryPath(const std::string_view       relPath,
                                                 std::filesystem::path const& directory,
                                                 const std::string_view       label) -> Expected<void> {
        if (relPath.empty()) {
            return ManifestError(std::string(label) + " must be a non-empty string");
        }
        const std::filesystem::path rel{relPath};
        if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) {
            return ManifestError(std::string(label) + " must be a relative path inside plugin directory");
        }
        for (auto const& part: rel) {
            if (part == "..") {
                return ManifestError(std::string(label) + " cannot escape plugin directory");
            }
        }
        const auto normDir = directory.lexically_normal();
        if (const auto normChild = (directory / rel).lexically_normal();
            normChild == normDir || !Utils::System::IsPathInside(normChild, normDir)) {
            return ManifestError(std::string(label) + " resolves outside plugin directory");
        }
        return {};
    }

    [[nodiscard]] auto ParseSubPlugins(nlohmann::json const& json, std::filesystem::path const& directory)
            -> Expected<std::vector<PluginRuntime::SubPluginSpec>> {
        if (!json.contains("plugins") || !json.at("plugins").is_array() || json.at("plugins").empty()) {
            return ManifestError("mixed plugin must declare a non-empty 'plugins' array");
        }
        std::vector<PluginRuntime::SubPluginSpec> activeUnits;
        NameSet                                   seenIds;
        auto const&                               arr = json.at("plugins");
        for (std::size_t idx = 0; idx < arr.size(); ++idx) {
            auto const& item   = arr[idx];
            const auto  prefix = std::format("plugins[{}]", idx);
            if (!item.is_object()) {
                return ManifestError(prefix + " must be an object");
            }

            PluginRuntime::SubPluginSpec spec;
            if (item.contains("id")) {
                if (!item.at("id").is_string()) {
                    return ManifestError(prefix + ".id must be a string");
                }
                spec.id = item.at("id").get<std::string>();
            } else {
                spec.id = std::format("unit{}", idx);
            }
            if (!IsValidUnitIdSyntax(spec.id)) {
                return ManifestError(prefix + ".id contains invalid characters: '" + spec.id + "'");
            }
            if (!seenIds.emplace(spec.id).second) {
                return ManifestError(prefix + ".id duplicates unit id '" + spec.id + "'");
            }

            if (auto res = ReadRequiredString(item, "type", spec.type); !res) {
                return ManifestError(prefix + "." + res.error().message);
            }
            if (!IsValidSubUnitType(spec.type)) {
                return ManifestError(prefix + ".type '" + spec.type + "' is not allowed in mixed plugin");
            }

            if (auto res = ReadOptionalString(item, "platform", spec.platform); !res) {
                return ManifestError(prefix + "." + res.error().message);
            }
            if (auto res = ReadEnvironments(item, "environments", spec.environments); !res) {
                return ManifestError(prefix + "." + res.error().message);
            }

            if (spec.type == "native") {
                if (item.contains("format")) {
                    return ManifestError(prefix + ": native sub-plugin cannot declare format");
                }
                if (item.contains("preloadEntry")) {
                    return ManifestError(prefix + ": native sub-plugin cannot declare preloadEntry");
                }
                if (item.contains("entry")) {
                    if (auto res = ReadRequiredString(item, "entry", spec.entry); !res) {
                        return ManifestError(prefix + "." + res.error().message);
                    }
                    if (auto res = ValidateRelativeEntryPath(spec.entry, directory, prefix + ".entry"); !res) {
                        return Unexpected(res.error());
                    }
                }
                if (auto res = ReadOptionalString(item, "rendererEntry", spec.rendererEntry); !res) {
                    return ManifestError(prefix + "." + res.error().message);
                }
                if (spec.rendererEntry && spec.rendererEntry->empty()) {
                    return ManifestError(prefix + ".rendererEntry must be a non-empty string");
                }
                if (spec.rendererEntry) {
                    if (auto res = ValidateRelativeEntryPath(*spec.rendererEntry, directory, prefix + ".rendererEntry");
                        !res) {
                        return Unexpected(res.error());
                    }
                }
                if (auto res = ReadOptionalRendererOptions(item, prefix + ".", spec.rendererOptions); !res) {
                    return Unexpected(res.error());
                }
                if (spec.entry.empty() && !spec.rendererEntry) {
                    return ManifestError(prefix +
                                         ": native sub-plugin must declare at least one of entry/rendererEntry");
                }
            } else if (spec.type == "js") {
                if (auto res = ReadOptionalFormat(item, prefix + ".", spec.format); !res) {
                    return Unexpected(res.error());
                }
                if (item.contains("entry")) {
                    if (auto res = ReadRequiredString(item, "entry", spec.entry); !res) {
                        return ManifestError(prefix + "." + res.error().message);
                    }
                    if (auto res = ValidateRelativeEntryPath(spec.entry, directory, prefix + ".entry"); !res) {
                        return Unexpected(res.error());
                    }
                }
                if (auto res = ReadOptionalString(item, "preloadEntry", spec.preloadEntry); !res) {
                    return ManifestError(prefix + "." + res.error().message);
                }
                if (spec.preloadEntry && spec.preloadEntry->empty()) {
                    return ManifestError(prefix + ".preloadEntry must be a non-empty string");
                }
                if (spec.preloadEntry) {
                    if (auto res = ValidateRelativeEntryPath(*spec.preloadEntry, directory, prefix + ".preloadEntry");
                        !res) {
                        return Unexpected(res.error());
                    }
                }
                if (auto res = ReadOptionalString(item, "rendererEntry", spec.rendererEntry); !res) {
                    return ManifestError(prefix + "." + res.error().message);
                }
                if (spec.rendererEntry && spec.rendererEntry->empty()) {
                    return ManifestError(prefix + ".rendererEntry must be a non-empty string");
                }
                if (spec.rendererEntry) {
                    if (auto res = ValidateRelativeEntryPath(*spec.rendererEntry, directory, prefix + ".rendererEntry");
                        !res) {
                        return Unexpected(res.error());
                    }
                }
                if (spec.entry.empty() && !spec.preloadEntry && !spec.rendererEntry) {
                    return ManifestError(
                            prefix + ": js sub-plugin must declare at least one of entry/preloadEntry/rendererEntry");
                }
            } else {
                if (auto res = ReadOptionalFormat(item, prefix + ".", spec.format); !res) {
                    return Unexpected(res.error());
                }
                if (item.contains("entry")) {
                    if (auto res = ReadRequiredString(item, "entry", spec.entry); !res) {
                        return ManifestError(prefix + "." + res.error().message);
                    }
                    if (auto res = ValidateRelativeEntryPath(spec.entry, directory, prefix + ".entry"); !res) {
                        return Unexpected(res.error());
                    }
                }
                if (auto res = ReadOptionalString(item, "preloadEntry", spec.preloadEntry); !res) {
                    return ManifestError(prefix + "." + res.error().message);
                }
                if (spec.preloadEntry && !spec.preloadEntry->empty()) {
                    if (auto res = ValidateRelativeEntryPath(*spec.preloadEntry, directory, prefix + ".preloadEntry");
                        !res) {
                        return Unexpected(res.error());
                    }
                }
                if (auto res = ReadOptionalString(item, "rendererEntry", spec.rendererEntry); !res) {
                    return ManifestError(prefix + "." + res.error().message);
                }
                if (spec.rendererEntry && !spec.rendererEntry->empty()) {
                    if (auto res = ValidateRelativeEntryPath(*spec.rendererEntry, directory, prefix + ".rendererEntry");
                        !res) {
                        return Unexpected(res.error());
                    }
                }
            }

            if (item.contains("extraInfo")) {
                if (!item.at("extraInfo").is_object()) {
                    return ManifestError(prefix + ".extraInfo must be an object");
                }
                for (auto const& [k, v]: item.at("extraInfo").items()) {
                    if (!v.is_string()) {
                        std::string msg = prefix;
                        msg += ".extraInfo.";
                        msg += k;
                        msg += " must be a string";
                        return ManifestError(std::move(msg));
                    }
                    spec.extraInfo.emplace(k, v.get<std::string>());
                }
            }
            for (auto const& [k, v]: item.items()) {
                if (k == "id" || k == "type" || k == "entry" || k == "preloadEntry" || k == "rendererEntry" ||
                    k == "rendererOptions" || k == "format" || k == "platform" || k == "environments" ||
                    k == "extraInfo") {
                    continue;
                }
                if (v.is_string()) {
                    spec.extraInfo.try_emplace(k, v.get<std::string>());
                }
            }
            if (spec.format) {
                spec.extraInfo.try_emplace("format", *spec.format);
            }

            if (SupportsCurrentRuntime(spec)) {
                activeUnits.push_back(std::move(spec));
            }
        }
        return activeUnits;
    }

} // namespace

bool VersionMatches(CloverNT::Plugin::Manifest const& real, std::optional<CloverNT::Plugin::Version> const& required) {
    if (!required) {
        return true; // no constraint → matches anything
    }
    if (!real.version) {
        return false; // a version was required but the provider is unversioned → mismatch
    }
    return real.version->major == required->major && *real.version >= *required;
}

bool SupportsPlatform(std::optional<std::string> const& platform) {
    if (!platform || platform->empty() || *platform == "any") {
        return true;
    }
#if defined(CloverNT_SYSTEM_MACOS)
    if (*platform == "macos" || *platform == "darwin") {
        return true;
    }
#endif
    return *platform == Utils::System::GetCurrentPlatformName();
}

bool SupportsPlatform(CloverNT::Plugin::Manifest const& manifest) {
    return SupportsPlatform(manifest.platform);
}

bool SupportsEnvironment(std::vector<std::string> const& environments) {
    if (environments.empty()) {
        return true;
    }
    const auto current = Host::GetRuntimeModeName();
    for (const auto& env: environments) {
        if (env == "any" || env == "*" || env == current) {
            return true;
        }
    }
    return false;
}

bool SupportsEnvironment(CloverNT::Plugin::Manifest const& manifest) {
    return SupportsEnvironment(manifest.environments);
}

bool SupportsCurrentRuntime(PluginRuntime::SubPluginSpec const& spec) {
    if (!SupportsPlatform(spec.platform) || !SupportsEnvironment(spec.environments)) {
        return false;
    }
    if (Host::IsHeadless() && (spec.type == "js" || spec.type == "native") && spec.entry.empty()) {
        return false;
    }
    return true;
}

bool SupportsCurrentRuntime(CloverNT::Plugin::Manifest const& manifest) {
    if (!SupportsPlatform(manifest) || !SupportsEnvironment(manifest)) {
        return false;
    }
    if (Host::IsHeadless() && (manifest.type == "js" || manifest.type == "native") && manifest.entry.empty()) {
        return false;
    }
    return true;
}

bool ManifestDependsOn(CloverNT::Plugin::Manifest const& manifest, const std::string_view dependencyName) {
    return manifest.dependencies.contains(dependencyName) || manifest.optionalDependencies.contains(dependencyName);
}

bool PluginTouchesView(CloverNT::Plugin::Plugin const& plugin) noexcept {
    if (const auto* js = dynamic_cast<CloverNT::Plugin::JsPlugin const*>(&plugin)) {
        return js->preloadEntry().has_value() || js->rendererEntry().has_value();
    }
    if (const auto* mixed = dynamic_cast<CloverNT::Plugin::MixedPlugin const*>(&plugin)) {
        for (const auto& unit: mixed->subPlugins()) {
            if (const auto* jsUnit = dynamic_cast<CloverNT::Plugin::JsPlugin const*>(unit.get());
                jsUnit && (jsUnit->preloadEntry().has_value() || jsUnit->rendererEntry().has_value())) {
                return true;
            }
        }
    }
    return false;
}

bool IsPluginDirectoryDisabled(std::filesystem::path const& directory) noexcept {
    if (directory.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(directory / kDisabledMarkerFile, ec) && !ec;
}

auto LoadParsedManifest(std::filesystem::path const& directory) -> Expected<ParsedManifest> {
    ParsedManifest parsed;
    auto&          manifest     = parsed.manifest;
    auto           manifestPath = directory / "clover.json";
    std::ifstream  file(manifestPath);
    if (!file) {
        return ManifestError("missing clover.json", ErrorCategory::Filesystem);
    }

    nlohmann::json json;
    try {
        file >> json;
    } catch (std::exception const& e) {
        return ManifestError(std::string("invalid JSON: ") + e.what(), ErrorCategory::Json);
    }

    if (!json.is_object()) {
        return ManifestError("manifest root must be an object", ErrorCategory::Json);
    }
    if (auto result = ReadRequiredString(json, "name", manifest.name); !result) {
        return Unexpected(result.error());
    }
    if (!IsValidPluginNameSyntax(manifest.name)) {
        return ManifestError("invalid plugin name: " + manifest.name);
    }
    if (auto result = ReadRequiredString(json, "type", manifest.type); !result) {
        return Unexpected(result.error());
    }
    if (manifest.type == "native") {
        if (json.contains("plugins")) {
            return ManifestError("'plugins' array is only allowed for mixed plugins");
        }
        if (json.contains("format")) {
            return ManifestError("native plugin cannot declare format");
        }
        if (json.contains("preloadEntry")) {
            return ManifestError("native plugin cannot declare preloadEntry");
        }
        if (json.contains("entry")) {
            if (auto result = ReadRequiredString(json, "entry", manifest.entry); !result) {
                return Unexpected(result.error());
            }
        }
        if (auto result = ReadOptionalString(json, "rendererEntry", manifest.rendererEntry); !result) {
            return Unexpected(result.error());
        }
        if (manifest.rendererEntry && manifest.rendererEntry->empty()) {
            return ManifestError("rendererEntry must be a non-empty string");
        }
        if (manifest.rendererEntry) {
            if (auto res = ValidateRelativeEntryPath(*manifest.rendererEntry, directory, "rendererEntry"); !res) {
                return Unexpected(res.error());
            }
        }
        if (auto result = ReadOptionalRendererOptions(json, "", manifest.rendererOptions); !result) {
            return Unexpected(result.error());
        }
        if (manifest.entry.empty() && !manifest.rendererEntry) {
            return ManifestError("native plugin must declare at least one of entry/rendererEntry");
        }
    } else if (manifest.type == "js") {
        if (json.contains("plugins")) {
            return ManifestError("'plugins' array is only allowed for mixed plugins");
        }
        if (auto result = ReadOptionalFormat(json, "", manifest.format); !result) {
            return Unexpected(result.error());
        }
        if (json.contains("entry")) {
            if (auto result = ReadRequiredString(json, "entry", manifest.entry); !result) {
                return Unexpected(result.error());
            }
        }
        if (auto result = ReadOptionalString(json, "preloadEntry", manifest.preloadEntry); !result) {
            return Unexpected(result.error());
        }
        if (auto result = ReadOptionalString(json, "rendererEntry", manifest.rendererEntry); !result) {
            return Unexpected(result.error());
        }
        if (manifest.entry.empty() && !manifest.preloadEntry && !manifest.rendererEntry) {
            return ManifestError("js plugin must declare at least one of entry/preloadEntry/rendererEntry");
        }
    } else if (manifest.type == "mixed") {
        if (json.contains("entry") || json.contains("preloadEntry") || json.contains("rendererEntry")) {
            return ManifestError("mixed plugin must declare entries inside 'plugins' array, not at top level");
        }
        if (auto result = ReadOptionalFormat(json, "", manifest.format); !result) {
            return Unexpected(result.error());
        }
        auto units = ParseSubPlugins(json, directory);
        if (!units) {
            return Unexpected(units.error());
        }
        for (auto& u: *units) {
            if (!u.format && manifest.format && u.type != "native") {
                u.format = manifest.format;
                u.extraInfo.try_emplace("format", *manifest.format);
            }
        }
        parsed.subPlugins = std::move(units.value());
    } else {
        if (json.contains("plugins")) {
            return ManifestError("'plugins' array is only allowed for mixed plugins");
        }
        if (auto result = ReadOptionalFormat(json, "", manifest.format); !result) {
            return Unexpected(result.error());
        }
        if (json.contains("entry")) {
            if (auto result = ReadRequiredString(json, "entry", manifest.entry); !result) {
                return Unexpected(result.error());
            }
        }
    }
    if (auto result = ReadOptionalStorage(json, manifest.storage); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadOptionalString(json, "platform", manifest.platform); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadEnvironments(json, "environments", manifest.environments); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadOptionalString(json, "author", manifest.author); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadOptionalString(json, "description", manifest.description); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadDependencyMap(json, "dependencies", manifest.dependencies); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadDependencyMap(json, "optionalDependencies", manifest.optionalDependencies); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadDependencyMap(json, "conflicts", manifest.conflicts); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadDependencyMap(json, "loadBefore", manifest.loadBefore); !result) {
        return Unexpected(result.error());
    }
    if (auto result = ReadOptionalLoadOrder(json, manifest.loadOrder); !result) {
        return Unexpected(result.error());
    }

    if (json.contains("version")) {
        auto version = ParseVersionValue(json.at("version"));
        if (!version) {
            return Unexpected(version.error());
        }
        manifest.version = version.value();
    }
    if (json.contains("passive")) {
        if (!json.at("passive").is_boolean()) {
            return ManifestError("passive must be a boolean");
        }
        manifest.passive = json.at("passive").get<bool>();
    }
    if (json.contains("extraInfo")) {
        if (!json.at("extraInfo").is_object()) {
            return ManifestError("extraInfo must be an object");
        }
        for (auto const& [name, value]: json.at("extraInfo").items()) {
            if (!value.is_string()) {
                return ManifestError("extraInfo." + name + " must be a string");
            }
            manifest.extraInfo.emplace(name, value.get<std::string>());
        }
    }

    if (manifest.name != directory.filename().string()) {
        return ManifestError("plugin name must match directory name");
    }

    CloverNT::Storage::PluginStorage::setManifestDefaultBackend(
            manifest.name, manifest.storage ? CloverNT::Storage::ParseStorageBackend(*manifest.storage) : std::nullopt);

    return parsed;
}

auto LoadManifest(std::filesystem::path const& directory) -> Expected<CloverNT::Plugin::Manifest> {
    auto parsed = LoadParsedManifest(directory);
    if (!parsed) {
        return Unexpected(parsed.error());
    }
    return std::move(parsed->manifest);
}

auto MakeCoreManifest() -> CloverNT::Plugin::Manifest {
    CloverNT::Plugin::Manifest manifest;
    manifest.name     = std::string(kCorePluginName);
    manifest.version  = CloverNT::Plugin::Version{0, 0, 1};
    manifest.type     = "core";
    manifest.entry    = "CloverCore";
    manifest.platform = std::string(Utils::System::GetCurrentPlatformName());
    return manifest;
}

auto ResolveLoadSet(ManifestMap const& manifests) -> LoadSet {
    NameSet     selected;
    std::string errorLog;
    selected.emplace(kCorePluginName);

    for (auto const& [name, entry]: manifests) {
        if (name == kCorePluginName || entry.manifest.passive || IsPluginDirectoryDisabled(entry.directory)) {
            continue;
        }
        AddDependencyClosure(name, manifests, selected);
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (auto it = selected.begin(); it != selected.end();) {
            auto manifestIt = manifests.find(*it);
            if (manifestIt == manifests.end()) {
                it      = selected.erase(it);
                changed = true;
                continue;
            }

            auto const& entryObj = manifestIt->second;
            auto const& manifest = entryObj.manifest;
            if (*it != kCorePluginName && IsPluginDirectoryDisabled(entryObj.directory)) {
                it      = selected.erase(it);
                changed = true;
                continue;
            }
            bool remove = !SupportsCurrentRuntime(manifest) ||
                          (manifest.type == "mixed" && !manifest.passive && entryObj.subPlugins.empty());
            if (remove) {
                errorLog += manifest.name + " skipped because platform or environment is not compatible\n";
            }

            for (auto const& [dependency, version]: manifest.dependencies) {
                auto dependencyIt = manifests.find(dependency);
                if (dependencyIt != manifests.end() && IsPluginDirectoryDisabled(dependencyIt->second.directory)) {
                    remove = true;
                    errorLog += manifest.name + " skipped because dependency " + dependency + " is disabled\n";
                } else if (dependencyIt == manifests.end() || !selected.contains(dependency) ||
                           !VersionMatches(dependencyIt->second.manifest, version)) {
                    remove = true;
                    errorLog += manifest.name + " skipped because dependency " + dependency + " is missing\n";
                }
            }

            for (auto const& [conflict, version]: manifest.conflicts) {
                auto       conflictIt   = manifests.find(conflict);
                const bool conflictHits = conflictIt != manifests.end() && selected.contains(conflict) &&
                                          (!version || !conflictIt->second.manifest.version ||
                                           VersionMatches(conflictIt->second.manifest, version));
                if (conflictHits) {
                    remove = true;
                    errorLog += manifest.name + " skipped because it conflicts with " + conflict + "\n";
                }
            }

            if (remove && *it != kCorePluginName) {
                it      = selected.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
    }
    return LoadSet{.selected = std::move(selected), .log = std::move(errorLog)};
}

auto SortLoadOrder(ManifestMap const& manifests, NameSet const& selected) -> Expected<std::vector<std::string>> {
    std::map<std::string, NameSet, std::less<>>     edges;
    std::map<std::string, std::size_t, std::less<>> indegree;
    for (auto const& name: selected) {
        edges.emplace(name, NameSet{});
        indegree.emplace(name, 0);
    }

    auto addEdge = [&](std::string const& before, std::string const& after) {
        if (!selected.contains(before) || !selected.contains(after) || before == after) {
            return;
        }
        if (edges[before].emplace(after).second) {
            ++indegree[after];
        }
    };

    for (auto const& name: selected) {
        auto const& manifest = manifests.at(name).manifest;
        for (const auto& dependency: manifest.dependencies | std::views::keys) {
            addEdge(dependency, name);
        }
        for (auto const& [dependency, version]: manifest.optionalDependencies) {
            if (auto dependencyIt = manifests.find(dependency);
                dependencyIt != manifests.end() && VersionMatches(dependencyIt->second.manifest, version)) {
                addEdge(dependency, name);
            }
        }
        for (auto const& [target, version]: manifest.loadBefore) {
            if (auto targetIt = manifests.find(target);
                targetIt != manifests.end() && VersionMatches(targetIt->second.manifest, version)) {
                addEdge(name, target);
            }
        }
    }

    std::map<std::string, std::uint8_t, std::less<>> ownRanks;
    for (auto const& name: selected) {
        ownRanks.emplace(name, LoadOrderRank(manifests.at(name).manifest));
    }
    const auto effectiveRanks = ComputeEffectiveLoadRanks(ownRanks, edges);
    const auto makeQueueKey   = [&](std::string const& name) -> LoadQueueKey {
        return LoadQueueKey{
                .effectiveRank = effectiveRanks.at(name),
                .ownRank       = ownRanks.at(name),
                .name          = name,
        };
    };

    std::priority_queue<LoadQueueKey, std::vector<LoadQueueKey>, std::greater<>> queue;
    for (auto const& [name, degree]: indegree) {
        if (degree == 0) {
            queue.push(makeQueueKey(name));
        }
    }

    std::vector<std::string> order;
    while (!queue.empty()) {
        auto key = queue.top();
        queue.pop();
        order.emplace_back(key.name);
        for (auto const& next: edges[key.name]) {
            if (--indegree[next] == 0) {
                queue.push(makeQueueKey(next));
            }
        }
    }

    if (order.size() != selected.size()) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "plugin dependencies contain a cycle"));
    }
    return order;
}

auto SortJsUnitOrder(const std::span<const JsUnitOrderNode>            units,
                     const std::span<const CloverNT::Plugin::Manifest> loadedManifests) -> std::vector<std::size_t> {
    std::vector<std::size_t> result;
    result.reserve(units.size());
    if (units.empty()) {
        return result;
    }
    if (units.size() == 1) {
        result.push_back(0);
        return result;
    }

    std::map<std::string, CloverNT::Plugin::Manifest const*, std::less<>> manifestsByName;
    std::map<std::string, std::uint64_t, std::less<>>                     minLoadSeqByName;
    std::map<std::string, std::vector<std::size_t>, std::less<>>          unitIndicesByName;

    for (auto const& manifest: loadedManifests) {
        if (!manifest.name.empty()) {
            manifestsByName.insert_or_assign(manifest.name, &manifest);
        }
    }
    for (std::size_t i = 0; i < units.size(); ++i) {
        auto const& unit    = units[i];
        const auto& logical = !unit.name.empty() ? unit.name : unit.key;
        manifestsByName.try_emplace(logical, &unit.manifest);
        if (auto [it, inserted] = minLoadSeqByName.try_emplace(logical, unit.loadSeq);
            !inserted && unit.loadSeq < it->second) {
            it->second = unit.loadSeq;
        }
        unitIndicesByName[logical].push_back(i);
    }

    for (auto& indices: unitIndicesByName | std::views::values) {
        std::ranges::sort(indices, [&](const std::size_t a, const std::size_t b) {
            if (units[a].loadSeq != units[b].loadSeq) {
                return units[a].loadSeq < units[b].loadSeq;
            }
            return units[a].key < units[b].key;
        });
    }

    std::map<std::string, NameSet, std::less<>>     edges;
    std::map<std::string, std::size_t, std::less<>> indegree;
    for (const auto& name: manifestsByName | std::views::keys) {
        edges.emplace(name, NameSet{});
        indegree.emplace(name, 0);
    }

    const auto addEdge = [&](std::string const& before, std::string const& after) {
        if (before == after || !manifestsByName.contains(before) || !manifestsByName.contains(after)) {
            return;
        }
        if (edges[before].emplace(after).second) {
            ++indegree[after];
        }
    };

    for (auto const& [name, manifestPtr]: manifestsByName) {
        auto const& manifest = *manifestPtr;
        for (const auto& dependency: manifest.dependencies | std::views::keys) {
            addEdge(dependency, name);
        }
        for (auto const& [dependency, version]: manifest.optionalDependencies) {
            if (const auto depIt = manifestsByName.find(dependency);
                depIt != manifestsByName.end() && VersionMatches(*depIt->second, version)) {
                addEdge(dependency, name);
            }
        }
        for (auto const& [target, version]: manifest.loadBefore) {
            if (const auto targetIt = manifestsByName.find(target);
                targetIt != manifestsByName.end() && VersionMatches(*targetIt->second, version)) {
                addEdge(name, target);
            }
        }
    }

    std::map<std::string, std::uint8_t, std::less<>> ownRanks;
    for (auto const& [name, manifestPtr]: manifestsByName) {
        ownRanks.emplace(name, LoadOrderRank(*manifestPtr));
    }
    const auto effectiveRanks = ComputeEffectiveLoadRanks(ownRanks, edges);
    const auto makeQueueKey   = [&](std::string const& name) -> LoadQueueKey {
        return LoadQueueKey{
                .effectiveRank = effectiveRanks.at(name),
                .ownRank       = ownRanks.at(name),
                .name          = name,
        };
    };

    std::priority_queue<LoadQueueKey, std::vector<LoadQueueKey>, std::greater<>> queue;
    for (auto const& [name, degree]: indegree) {
        if (degree == 0) {
            queue.push(makeQueueKey(name));
        }
    }

    std::vector<std::string> logicalOrder;
    logicalOrder.reserve(manifestsByName.size());
    NameSet emitted;

    const auto reachesSelf = [&](std::string const& start) -> bool {
        NameSet                  visited;
        std::vector<std::string> stack;
        for (auto const& next: edges[start]) {
            if (!emitted.contains(next)) {
                stack.push_back(next);
            }
        }
        while (!stack.empty()) {
            auto cur = std::move(stack.back());
            stack.pop_back();
            if (cur == start) {
                return true;
            }
            if (!visited.insert(cur).second) {
                continue;
            }
            for (auto const& next: edges[cur]) {
                if (!emitted.contains(next)) {
                    stack.push_back(next);
                }
            }
        }
        return false;
    };

    while (emitted.size() < manifestsByName.size()) {
        while (!queue.empty()) {
            auto key = queue.top();
            queue.pop();
            if (!emitted.insert(key.name).second) {
                continue;
            }
            logicalOrder.push_back(key.name);
            for (auto const& next: edges[key.name]) {
                if (emitted.contains(next) || indegree[next] <= 0) {
                    continue;
                }
                if (--indegree[next] == 0) {
                    queue.push(makeQueueKey(next));
                }
            }
        }
        if (emitted.size() >= manifestsByName.size()) {
            break;
        }

        const std::string* best    = nullptr;
        auto               bestSeq = std::numeric_limits<std::uint64_t>::max();
        for (const auto& name: manifestsByName | std::views::keys) {
            if (emitted.contains(name) || !reachesSelf(name)) {
                continue;
            }
            const auto seq = minLoadSeqByName.contains(name) ? minLoadSeqByName.at(name)
                                                             : std::numeric_limits<std::uint64_t>::max();
            if (best == nullptr || seq < bestSeq || (seq == bestSeq && name < *best)) {
                best    = &name;
                bestSeq = seq;
            }
        }
        if (best == nullptr) {
            for (const auto& name: manifestsByName | std::views::keys) {
                if (!emitted.contains(name)) {
                    best = &name;
                    break;
                }
            }
        }
        if (best != nullptr) {
            indegree[*best] = 0;
            queue.push(makeQueueKey(*best));
        }
    }

    for (auto const& name: logicalOrder) {
        if (const auto unitIt = unitIndicesByName.find(name); unitIt != unitIndicesByName.end()) {
            for (const auto idx: unitIt->second) {
                result.push_back(idx);
            }
        }
    }
    return result;
}

} // namespace CloverNT::Core::Plugin::Resolver
