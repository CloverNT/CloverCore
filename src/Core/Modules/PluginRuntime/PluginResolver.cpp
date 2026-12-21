#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/MixedPlugin.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/PluginResolver.hpp>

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

namespace CloverNT::Core::Modules::Resolver {
namespace {

    auto manifestError(std::string message, const ErrorCategory category = ErrorCategory::Plugin)
            -> std::unexpected<Error> {
        return unexpected(makeError(category, CommonErrorCode::ParseFailed, std::move(message)));
    }

    Expected<std::optional<Plugin::Version>> parseVersionValue(nlohmann::json const& value) {
        if (value.is_null()) {
            return std::nullopt;
        }
        if (!value.is_string()) {
            return manifestError("version value must be a string");
        }
        const auto text = value.get<std::string>();
        if (text.empty() || text == "*") {
            return std::nullopt;
        }
        auto parsed = Plugin::Version::parse(text);
        if (!parsed) {
            return manifestError("invalid version: " + text);
        }
        return parsed;
    }

    Expected<void>
    readDependencyMap(nlohmann::json const& json, const std::string_view key, Plugin::DependencyMap& out) {
        const auto keyName = std::string(key);
        if (!json.contains(keyName)) {
            return {};
        }
        auto const& value = json.at(keyName);
        if (!value.is_object()) {
            return manifestError(keyName + " must be an object");
        }
        for (auto const& [name, versionJson]: value.items()) {
            auto version = parseVersionValue(versionJson);
            if (!version) {
                return manifestError(std::format("{}.{}: {}", keyName, name, version.error().message));
            }
            out.emplace(name, version.value());
        }
        return {};
    }

    Expected<void>
    readOptionalString(nlohmann::json const& json, const std::string_view key, std::optional<std::string>& out) {
        const auto keyName = std::string(key);
        if (!json.contains(keyName)) {
            return {};
        }
        if (!json.at(keyName).is_string()) {
            return manifestError(keyName + " must be a string");
        }
        out = json.at(keyName).get<std::string>();
        return {};
    }

    Expected<void>
    readOptionalFormat(nlohmann::json const& json, const std::string_view prefix, std::optional<std::string>& out) {
        if (!json.contains("format") || json.at("format").is_null()) {
            return {};
        }
        if (!json.at("format").is_string()) {
            return manifestError(std::string(prefix) + "format must be a string");
        }
        const auto val = json.at("format").get<std::string>();
        if (val != "esm" && val != "cjs") {
            return manifestError(std::string(prefix) + "format must be 'esm' or 'cjs'");
        }
        out = val;
        return {};
    }

    Expected<void> readOptionalStorage(nlohmann::json const& json, std::optional<std::string>& out) {
        if (!json.contains("storage") || json.at("storage").is_null()) {
            return {};
        }
        if (!json.at("storage").is_string()) {
            return manifestError("storage must be a string");
        }
        const auto val = json.at("storage").get<std::string>();
        if (val != "sqlite" && val != "json") {
            return manifestError("storage must be 'sqlite' or 'json'");
        }
        out = val;
        return {};
    }

    Expected<void> readRequiredString(nlohmann::json const& json, const std::string_view key, std::string& out) {
        const auto keyName = std::string(key);
        if (!json.contains(keyName) || !json.at(keyName).is_string() || json.at(keyName).get<std::string>().empty()) {
            return manifestError(keyName + " must be a non-empty string");
        }
        out = json.at(keyName).get<std::string>();
        return {};
    }

    Expected<void>
    readEnvironments(nlohmann::json const& json, const std::string_view key, std::vector<std::string>& out) {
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
            return manifestError(keyName + " must be an array of strings");
        }
        for (const auto& elem: val) {
            if (!elem.is_string() || elem.get<std::string>().empty()) {
                return manifestError(keyName + " entries must be non-empty strings");
            }
            out.push_back(elem.get<std::string>());
        }
        return {};
    }

    void addDependencyClosure(std::string const& name, ManifestMap const& manifests, NameSet& selected) {
        const auto manifestIt = manifests.find(name);
        if (manifestIt == manifests.end() ||
            (name != CorePluginName && isPluginDirectoryDisabled(manifestIt->second.directory))) {
            return;
        }
        if (!selected.emplace(name).second) {
            return;
        }

        for (const auto& dependency: manifestIt->second.manifest.dependencies | std::views::keys) {
            if (auto depIt = manifests.find(dependency);
                depIt != manifests.end() && !isPluginDirectoryDisabled(depIt->second.directory)) {
                addDependencyClosure(dependency, manifests, selected);
            }
        }
        for (auto const& [dependency, version]: manifestIt->second.manifest.optionalDependencies) {
            if (auto dependencyIt = manifests.find(dependency);
                dependencyIt != manifests.end() && !isPluginDirectoryDisabled(dependencyIt->second.directory) &&
                versionMatches(dependencyIt->second.manifest, version)) {
                addDependencyClosure(dependency, manifests, selected);
            }
        }
    }

    [[nodiscard]] bool isValidPluginNameSyntax(const std::string_view name) noexcept {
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

    [[nodiscard]] bool isValidUnitIdSyntax(const std::string_view id) noexcept {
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

    [[nodiscard]] bool isValidSubUnitType(const std::string_view type) noexcept {
        if (type.empty() || type == "raw" || type == "mixed" || type == "clover" || type == "cloverjs" ||
            type == "clovermixed") {
            return false;
        }
        return type.find(':') == std::string_view::npos && type.find('#') == std::string_view::npos;
    }

    [[nodiscard]] auto validateRelativeEntryPath(const std::string_view       relPath,
                                                 std::filesystem::path const& directory,
                                                 const std::string_view       label) -> Expected<void> {
        if (relPath.empty()) {
            return manifestError(std::string(label) + " must be a non-empty string");
        }
        const std::filesystem::path rel{relPath};
        if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) {
            return manifestError(std::string(label) + " must be a relative path inside plugin directory");
        }
        for (auto const& part: rel) {
            if (part == "..") {
                return manifestError(std::string(label) + " cannot escape plugin directory");
            }
        }
        const auto normDir = directory.lexically_normal();
        if (const auto normChild = (directory / rel).lexically_normal();
            normChild == normDir || !Utils::System::IsPathInside(normChild, normDir)) {
            return manifestError(std::string(label) + " resolves outside plugin directory");
        }
        return {};
    }

    [[nodiscard]] auto parseSubPlugins(nlohmann::json const& json, std::filesystem::path const& directory)
            -> Expected<std::vector<PluginRuntime::SubPluginSpec>> {
        if (!json.contains("plugins") || !json.at("plugins").is_array() || json.at("plugins").empty()) {
            return manifestError("mixed plugin must declare a non-empty 'plugins' array");
        }
        std::vector<PluginRuntime::SubPluginSpec> activeUnits;
        NameSet                                   seenIds;
        auto const&                               arr = json.at("plugins");
        for (std::size_t idx = 0; idx < arr.size(); ++idx) {
            auto const& item   = arr[idx];
            const auto  prefix = std::format("plugins[{}]", idx);
            if (!item.is_object()) {
                return manifestError(prefix + " must be an object");
            }

            PluginRuntime::SubPluginSpec spec;
            if (item.contains("id")) {
                if (!item.at("id").is_string()) {
                    return manifestError(prefix + ".id must be a string");
                }
                spec.id = item.at("id").get<std::string>();
            } else {
                spec.id = std::format("unit{}", idx);
            }
            if (!isValidUnitIdSyntax(spec.id)) {
                return manifestError(prefix + ".id contains invalid characters: '" + spec.id + "'");
            }
            if (!seenIds.emplace(spec.id).second) {
                return manifestError(prefix + ".id duplicates unit id '" + spec.id + "'");
            }

            if (auto res = readRequiredString(item, "type", spec.type); !res) {
                return manifestError(prefix + "." + res.error().message);
            }
            if (!isValidSubUnitType(spec.type)) {
                return manifestError(prefix + ".type '" + spec.type + "' is not allowed in mixed plugin");
            }

            if (auto res = readOptionalString(item, "platform", spec.platform); !res) {
                return manifestError(prefix + "." + res.error().message);
            }
            if (auto res = readEnvironments(item, "environments", spec.environments); !res) {
                return manifestError(prefix + "." + res.error().message);
            }

            if (spec.type == "native") {
                if (item.contains("format")) {
                    return manifestError(prefix + ": native sub-plugin cannot declare format");
                }
                if (auto res = readRequiredString(item, "entry", spec.entry); !res) {
                    return manifestError(prefix + "." + res.error().message);
                }
                if (item.contains("preloadEntry") || item.contains("rendererEntry")) {
                    return manifestError(prefix + ": native sub-plugin cannot declare preloadEntry or rendererEntry");
                }
                if (auto res = validateRelativeEntryPath(spec.entry, directory, prefix + ".entry"); !res) {
                    return unexpected(res.error());
                }
            } else if (spec.type == "js") {
                if (auto res = readOptionalFormat(item, prefix + ".", spec.format); !res) {
                    return unexpected(res.error());
                }
                if (item.contains("entry")) {
                    if (auto res = readRequiredString(item, "entry", spec.entry); !res) {
                        return manifestError(prefix + "." + res.error().message);
                    }
                    if (auto res = validateRelativeEntryPath(spec.entry, directory, prefix + ".entry"); !res) {
                        return unexpected(res.error());
                    }
                }
                if (auto res = readOptionalString(item, "preloadEntry", spec.preloadEntry); !res) {
                    return manifestError(prefix + "." + res.error().message);
                }
                if (spec.preloadEntry && spec.preloadEntry->empty()) {
                    return manifestError(prefix + ".preloadEntry must be a non-empty string");
                }
                if (spec.preloadEntry) {
                    if (auto res = validateRelativeEntryPath(*spec.preloadEntry, directory, prefix + ".preloadEntry");
                        !res) {
                        return unexpected(res.error());
                    }
                }
                if (auto res = readOptionalString(item, "rendererEntry", spec.rendererEntry); !res) {
                    return manifestError(prefix + "." + res.error().message);
                }
                if (spec.rendererEntry && spec.rendererEntry->empty()) {
                    return manifestError(prefix + ".rendererEntry must be a non-empty string");
                }
                if (spec.rendererEntry) {
                    if (auto res = validateRelativeEntryPath(*spec.rendererEntry, directory, prefix + ".rendererEntry");
                        !res) {
                        return unexpected(res.error());
                    }
                }
                if (spec.entry.empty() && !spec.preloadEntry && !spec.rendererEntry) {
                    return manifestError(
                            prefix + ": js sub-plugin must declare at least one of entry/preloadEntry/rendererEntry");
                }
            } else {
                if (auto res = readOptionalFormat(item, prefix + ".", spec.format); !res) {
                    return unexpected(res.error());
                }
                if (item.contains("entry")) {
                    if (auto res = readRequiredString(item, "entry", spec.entry); !res) {
                        return manifestError(prefix + "." + res.error().message);
                    }
                    if (auto res = validateRelativeEntryPath(spec.entry, directory, prefix + ".entry"); !res) {
                        return unexpected(res.error());
                    }
                }
                if (auto res = readOptionalString(item, "preloadEntry", spec.preloadEntry); !res) {
                    return manifestError(prefix + "." + res.error().message);
                }
                if (spec.preloadEntry && !spec.preloadEntry->empty()) {
                    if (auto res = validateRelativeEntryPath(*spec.preloadEntry, directory, prefix + ".preloadEntry");
                        !res) {
                        return unexpected(res.error());
                    }
                }
                if (auto res = readOptionalString(item, "rendererEntry", spec.rendererEntry); !res) {
                    return manifestError(prefix + "." + res.error().message);
                }
                if (spec.rendererEntry && !spec.rendererEntry->empty()) {
                    if (auto res = validateRelativeEntryPath(*spec.rendererEntry, directory, prefix + ".rendererEntry");
                        !res) {
                        return unexpected(res.error());
                    }
                }
            }

            if (item.contains("extraInfo")) {
                if (!item.at("extraInfo").is_object()) {
                    return manifestError(prefix + ".extraInfo must be an object");
                }
                for (auto const& [k, v]: item.at("extraInfo").items()) {
                    if (!v.is_string()) {
                        return manifestError(prefix + ".extraInfo." + k + " must be a string");
                    }
                    spec.extraInfo.emplace(k, v.get<std::string>());
                }
            }
            for (auto const& [k, v]: item.items()) {
                if (k == "id" || k == "type" || k == "entry" || k == "preloadEntry" || k == "rendererEntry" ||
                    k == "format" || k == "platform" || k == "environments" || k == "extraInfo") {
                    continue;
                }
                if (v.is_string()) {
                    spec.extraInfo.try_emplace(k, v.get<std::string>());
                }
            }
            if (spec.format) {
                spec.extraInfo.try_emplace("format", *spec.format);
            }

            if (supportsCurrentRuntime(spec)) {
                activeUnits.push_back(std::move(spec));
            }
        }
        return activeUnits;
    }

} // namespace

bool versionMatches(Plugin::Manifest const& real, std::optional<Plugin::Version> const& required) {
    if (!required) {
        return true; // no constraint → matches anything
    }
    if (!real.version) {
        return false; // a version was required but the provider is unversioned → mismatch
    }
    return real.version->major == required->major && *real.version >= *required;
}

bool supportsPlatform(std::optional<std::string> const& platform) {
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

bool supportsPlatform(Plugin::Manifest const& manifest) {
    return supportsPlatform(manifest.platform);
}

bool supportsEnvironment(std::vector<std::string> const& environments) {
    if (environments.empty()) {
        return true;
    }
    const auto current = Host::runtimeModeName();
    for (const auto& env: environments) {
        if (env == "any" || env == "*" || env == current) {
            return true;
        }
    }
    return false;
}

bool supportsEnvironment(Plugin::Manifest const& manifest) {
    return supportsEnvironment(manifest.environments);
}

bool supportsCurrentRuntime(PluginRuntime::SubPluginSpec const& spec) {
    if (!supportsPlatform(spec.platform) || !supportsEnvironment(spec.environments)) {
        return false;
    }
    if (Host::isHeadless() && spec.type == "js" && spec.entry.empty()) {
        return false;
    }
    return true;
}

bool supportsCurrentRuntime(Plugin::Manifest const& manifest) {
    if (!supportsPlatform(manifest) || !supportsEnvironment(manifest)) {
        return false;
    }
    if (Host::isHeadless() && manifest.type == "js" && manifest.entry.empty()) {
        return false;
    }
    return true;
}

bool manifestDependsOn(Plugin::Manifest const& manifest, const std::string_view dependencyName) {
    return manifest.dependencies.contains(dependencyName) || manifest.optionalDependencies.contains(dependencyName);
}

bool pluginTouchesView(Plugin::Plugin const& plugin) noexcept {
    if (const auto* js = dynamic_cast<Plugin::JsPlugin const*>(&plugin)) {
        return js->preloadEntry().has_value() || js->rendererEntry().has_value();
    }
    if (const auto* mixed = dynamic_cast<Plugin::MixedPlugin const*>(&plugin)) {
        for (const auto& unit: mixed->subPlugins()) {
            if (const auto* jsUnit = dynamic_cast<Plugin::JsPlugin const*>(unit.get())) {
                if (jsUnit->preloadEntry().has_value() || jsUnit->rendererEntry().has_value()) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool isPluginDirectoryDisabled(std::filesystem::path const& directory) noexcept {
    if (directory.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(directory / DisabledMarkerFile, ec) && !ec;
}

auto loadParsedManifest(std::filesystem::path const& directory) -> Expected<ParsedManifest> {
    ParsedManifest parsed;
    auto&          manifest     = parsed.manifest;
    auto           manifestPath = directory / "clover.json";
    std::ifstream  file(manifestPath);
    if (!file) {
        return manifestError("missing clover.json", ErrorCategory::Filesystem);
    }

    nlohmann::json json;
    try {
        file >> json;
    } catch (std::exception const& e) {
        return manifestError(std::string("invalid JSON: ") + e.what(), ErrorCategory::Json);
    }

    if (!json.is_object()) {
        return manifestError("manifest root must be an object", ErrorCategory::Json);
    }
    if (auto result = readRequiredString(json, "name", manifest.name); !result) {
        return unexpected(result.error());
    }
    if (!isValidPluginNameSyntax(manifest.name)) {
        return manifestError("invalid plugin name: " + manifest.name);
    }
    if (auto result = readRequiredString(json, "type", manifest.type); !result) {
        return unexpected(result.error());
    }
    if (manifest.type == "native") {
        if (json.contains("plugins")) {
            return manifestError("'plugins' array is only allowed for mixed plugins");
        }
        if (json.contains("format")) {
            return manifestError("native plugin cannot declare format");
        }
        if (auto result = readRequiredString(json, "entry", manifest.entry); !result) {
            return unexpected(result.error());
        }
    } else if (manifest.type == "js") {
        if (json.contains("plugins")) {
            return manifestError("'plugins' array is only allowed for mixed plugins");
        }
        if (auto result = readOptionalFormat(json, "", manifest.format); !result) {
            return unexpected(result.error());
        }
        if (json.contains("entry")) {
            if (auto result = readRequiredString(json, "entry", manifest.entry); !result) {
                return unexpected(result.error());
            }
        }
        if (auto result = readOptionalString(json, "preloadEntry", manifest.preloadEntry); !result) {
            return unexpected(result.error());
        }
        if (auto result = readOptionalString(json, "rendererEntry", manifest.rendererEntry); !result) {
            return unexpected(result.error());
        }
        if (manifest.entry.empty() && !manifest.preloadEntry && !manifest.rendererEntry) {
            return manifestError("js plugin must declare at least one of entry/preloadEntry/rendererEntry");
        }
    } else if (manifest.type == "mixed") {
        if (json.contains("entry") || json.contains("preloadEntry") || json.contains("rendererEntry")) {
            return manifestError("mixed plugin must declare entries inside 'plugins' array, not at top level");
        }
        if (auto result = readOptionalFormat(json, "", manifest.format); !result) {
            return unexpected(result.error());
        }
        auto units = parseSubPlugins(json, directory);
        if (!units) {
            return unexpected(units.error());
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
            return manifestError("'plugins' array is only allowed for mixed plugins");
        }
        if (auto result = readOptionalFormat(json, "", manifest.format); !result) {
            return unexpected(result.error());
        }
        if (json.contains("entry")) {
            if (auto result = readRequiredString(json, "entry", manifest.entry); !result) {
                return unexpected(result.error());
            }
        }
    }
    if (auto result = readOptionalStorage(json, manifest.storage); !result) {
        return unexpected(result.error());
    }
    if (auto result = readOptionalString(json, "platform", manifest.platform); !result) {
        return unexpected(result.error());
    }
    if (auto result = readEnvironments(json, "environments", manifest.environments); !result) {
        return unexpected(result.error());
    }
    if (auto result = readOptionalString(json, "author", manifest.author); !result) {
        return unexpected(result.error());
    }
    if (auto result = readOptionalString(json, "description", manifest.description); !result) {
        return unexpected(result.error());
    }
    if (auto result = readDependencyMap(json, "dependencies", manifest.dependencies); !result) {
        return unexpected(result.error());
    }
    if (auto result = readDependencyMap(json, "optionalDependencies", manifest.optionalDependencies); !result) {
        return unexpected(result.error());
    }
    if (auto result = readDependencyMap(json, "conflicts", manifest.conflicts); !result) {
        return unexpected(result.error());
    }
    if (auto result = readDependencyMap(json, "loadBefore", manifest.loadBefore); !result) {
        return unexpected(result.error());
    }

    if (json.contains("version")) {
        auto version = parseVersionValue(json.at("version"));
        if (!version) {
            return unexpected(version.error());
        }
        manifest.version = version.value();
    }
    if (json.contains("passive")) {
        if (!json.at("passive").is_boolean()) {
            return manifestError("passive must be a boolean");
        }
        manifest.passive = json.at("passive").get<bool>();
    }
    if (json.contains("extraInfo")) {
        if (!json.at("extraInfo").is_object()) {
            return manifestError("extraInfo must be an object");
        }
        for (auto const& [name, value]: json.at("extraInfo").items()) {
            if (!value.is_string()) {
                return manifestError("extraInfo." + name + " must be a string");
            }
            manifest.extraInfo.emplace(name, value.get<std::string>());
        }
    }

    if (manifest.name != directory.filename().string()) {
        return manifestError("plugin name must match directory name");
    }

    Storage::PluginStorage::setManifestDefaultBackend(
            manifest.name, manifest.storage ? Storage::parseStorageBackend(*manifest.storage) : std::nullopt);

    return parsed;
}

auto loadManifest(std::filesystem::path const& directory) -> Expected<Plugin::Manifest> {
    auto parsed = loadParsedManifest(directory);
    if (!parsed) {
        return unexpected(parsed.error());
    }
    return std::move(parsed->manifest);
}

auto makeCoreManifest() -> Plugin::Manifest {
    Plugin::Manifest manifest;
    manifest.name     = std::string(CorePluginName);
    manifest.version  = Plugin::Version{0, 0, 1};
    manifest.type     = "core";
    manifest.entry    = "CloverCore";
    manifest.platform = std::string(Utils::System::GetCurrentPlatformName());
    return manifest;
}

auto resolveLoadSet(ManifestMap const& manifests) -> LoadSet {
    NameSet     selected;
    std::string errorLog;
    selected.emplace(CorePluginName);

    for (auto const& [name, entry]: manifests) {
        if (name == CorePluginName || entry.manifest.passive || isPluginDirectoryDisabled(entry.directory)) {
            continue;
        }
        addDependencyClosure(name, manifests, selected);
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
            if (*it != CorePluginName && isPluginDirectoryDisabled(entryObj.directory)) {
                it      = selected.erase(it);
                changed = true;
                continue;
            }
            bool remove = !supportsCurrentRuntime(manifest) ||
                          (manifest.type == "mixed" && !manifest.passive && entryObj.subPlugins.empty());
            if (remove) {
                errorLog += manifest.name + " skipped because platform or environment is not compatible\n";
            }

            for (auto const& [dependency, version]: manifest.dependencies) {
                auto dependencyIt = manifests.find(dependency);
                if (dependencyIt != manifests.end() && isPluginDirectoryDisabled(dependencyIt->second.directory)) {
                    remove = true;
                    errorLog += manifest.name + " skipped because dependency " + dependency + " is disabled\n";
                } else if (dependencyIt == manifests.end() || !selected.contains(dependency) ||
                           !versionMatches(dependencyIt->second.manifest, version)) {
                    remove = true;
                    errorLog += manifest.name + " skipped because dependency " + dependency + " is missing\n";
                }
            }

            for (auto const& [conflict, version]: manifest.conflicts) {
                auto       conflictIt   = manifests.find(conflict);
                const bool conflictHits = conflictIt != manifests.end() && selected.contains(conflict) &&
                                          (!version || !conflictIt->second.manifest.version ||
                                           versionMatches(conflictIt->second.manifest, version));
                if (conflictHits) {
                    remove = true;
                    errorLog += manifest.name + " skipped because it conflicts with " + conflict + "\n";
                }
            }

            if (remove && *it != CorePluginName) {
                it      = selected.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
    }
    return LoadSet{.selected = std::move(selected), .log = std::move(errorLog)};
}

auto sortLoadOrder(ManifestMap const& manifests, NameSet const& selected) -> Expected<std::vector<std::string>> {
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
                dependencyIt != manifests.end() && versionMatches(dependencyIt->second.manifest, version)) {
                addEdge(dependency, name);
            }
        }
        for (auto const& [target, version]: manifest.loadBefore) {
            if (auto targetIt = manifests.find(target);
                targetIt != manifests.end() && versionMatches(targetIt->second.manifest, version)) {
                addEdge(name, target);
            }
        }
    }

    std::priority_queue<std::string, std::vector<std::string>, std::greater<>> queue;
    for (auto const& [name, degree]: indegree) {
        if (degree == 0) {
            queue.push(name);
        }
    }

    std::vector<std::string> order;
    while (!queue.empty()) {
        auto name = queue.top();
        queue.pop();
        order.emplace_back(name);
        for (auto const& next: edges[name]) {
            if (--indegree[next] == 0) {
                queue.push(next);
            }
        }
    }

    if (order.size() != selected.size()) {
        return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "plugin dependencies contain a cycle"));
    }
    return order;
}

auto sortJsUnitOrder(const std::span<const JsUnitOrderNode>  units,
                     const std::span<const Plugin::Manifest> loadedManifests) -> std::vector<std::size_t> {
    std::vector<std::size_t> result;
    result.reserve(units.size());
    if (units.empty()) {
        return result;
    }
    if (units.size() == 1) {
        result.push_back(0);
        return result;
    }

    std::map<std::string, Plugin::Manifest const*, std::less<>>  manifestsByName;
    std::map<std::string, std::uint64_t, std::less<>>            minLoadSeqByName;
    std::map<std::string, std::vector<std::size_t>, std::less<>> unitIndicesByName;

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
                depIt != manifestsByName.end() && versionMatches(*depIt->second, version)) {
                addEdge(dependency, name);
            }
        }
        for (auto const& [target, version]: manifest.loadBefore) {
            if (const auto targetIt = manifestsByName.find(target);
                targetIt != manifestsByName.end() && versionMatches(*targetIt->second, version)) {
                addEdge(name, target);
            }
        }
    }

    std::priority_queue<std::string, std::vector<std::string>, std::greater<>> queue;
    for (auto const& [name, degree]: indegree) {
        if (degree == 0) {
            queue.push(name);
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
            auto name = queue.top();
            queue.pop();
            if (!emitted.insert(name).second) {
                continue;
            }
            logicalOrder.push_back(name);
            for (auto const& next: edges[name]) {
                if (!emitted.contains(next) && indegree[next] > 0 && --indegree[next] == 0) {
                    queue.push(next);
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
            queue.push(*best);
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

} // namespace CloverNT::Core::Modules::Resolver
