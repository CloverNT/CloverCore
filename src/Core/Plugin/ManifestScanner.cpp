#include <CloverNT/Core/Plugin/PluginRuntimeInternal.hpp>

namespace CloverNT::Core::Plugin::Internal {

auto CurrentPluginTls() noexcept -> std::weak_ptr<CloverNT::Plugin::Plugin>& {
    thread_local std::weak_ptr<CloverNT::Plugin::Plugin> tCurrentPlugin;
    return tCurrentPlugin;
}

auto SplitNamespace(std::string_view full) -> std::pair<std::string_view, std::string_view> {
    const auto pos = full.find(':');
    if (pos == std::string_view::npos) {
        return {std::string_view{}, full};
    }
    return {full.substr(0, pos), full.substr(pos + 1)};
}

auto CategoryOf(const std::string_view type) -> std::string_view {
    if (type == "native") {
        return "clover";
    }
    if (type == "js") {
        return "cloverjs";
    }
    if (type == "mixed") {
        return "clovermixed";
    }
    return type; // e.g. "core"
}


auto JoinErrors(std::vector<std::string> const& errors) -> std::string {
    std::string message;
    for (auto const& error: errors) {
        if (!message.empty()) {
            message += "; ";
        }
        message += error;
    }
    return message;
}

auto RequireHookRuntime() -> Expected<Subsystems::SubsystemRef<Subsystems::HookRuntime>> {
    return Subsystems::SubsystemManager::getInstance().requireSubsystem<Subsystems::HookRuntime>();
}

std::string PluginLabel(std::string_view name, std::optional<CloverNT::Plugin::Version> const& version) {
    return version ? std::format("{} v{}", name, version->toString()) : std::string(name);
}

bool RunsInModuleOf(const void* addressInModule) {
    const auto module = Utils::System::GetModuleHandleOf(addressInModule);
    if (module == nullptr) {
        return false;
    }
    const auto trace = StackTrace::capture(0, 128);
    return std::ranges::any_of(trace.addresses(),
                               [&](const void* frame) { return Utils::System::GetModuleHandleOf(frame) == module; });
}

auto ValidateNativeEntry(std::string const& relative, std::filesystem::path const& directory)
        -> Expected<std::filesystem::path> {
    const auto entryPath = (directory / relative).lexically_normal();
    if (std::error_code ec; relative.empty() || std::filesystem::path(relative).is_absolute() ||
                            !CloverNT::Utils::System::IsPathInside(entryPath, directory) ||
                            !std::filesystem::is_regular_file(entryPath, ec) || ec) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::NotFound, "invalid entry path: " + relative));
    }
    return entryPath;
}

auto MakeJsPlugin(CloverNT::Plugin::Manifest manifest, std::filesystem::path const& pluginDirectory)
        -> Expected<std::shared_ptr<CloverNT::Plugin::JsPlugin>> {
    const auto resolveEntry = [&](std::string const& relative) -> std::optional<std::filesystem::path> {
        auto resolved = (pluginDirectory / relative).lexically_normal();
        if (std::error_code entryEc; std::filesystem::path(relative).is_absolute() ||
                                     !CloverNT::Utils::System::IsPathInside(resolved, pluginDirectory) ||
                                     !std::filesystem::is_regular_file(resolved, entryEc) || entryEc) {
            return std::nullopt;
        }
        return resolved;
    };

    std::optional<std::filesystem::path> mainEntry;
    std::optional<std::filesystem::path> preloadEntry;
    std::optional<std::filesystem::path> rendererEntry;
    bool                                 entryError = false;
    const bool                           headless   = Host::IsHeadless();
    if (!manifest.entry.empty()) {
        mainEntry  = resolveEntry(manifest.entry);
        entryError = entryError || !mainEntry;
    }
    if (!headless && manifest.preloadEntry) {
        preloadEntry = resolveEntry(*manifest.preloadEntry);
        entryError   = entryError || !preloadEntry;
    }
    if (!headless && manifest.rendererEntry) {
        rendererEntry = resolveEntry(*manifest.rendererEntry);
        entryError    = entryError || !rendererEntry;
    }
    if (entryError || (!mainEntry && !preloadEntry && !rendererEntry)) {
        return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::NotFound, "invalid JS entry path(s)"));
    }
    return std::make_shared<CloverNT::Plugin::JsPlugin>(
            std::move(manifest), pluginDirectory, mainEntry, preloadEntry, rendererEntry);
}

auto MakeUnitManifest(CloverNT::Plugin::Manifest const& rootManifest, PluginRuntime::SubPluginSpec const& spec)
        -> CloverNT::Plugin::Manifest {
    CloverNT::Plugin::Manifest unit = rootManifest;
    unit.type                       = spec.type;
    unit.entry                      = spec.entry;
    unit.preloadEntry               = spec.preloadEntry;
    unit.rendererEntry              = spec.rendererEntry;
    unit.format                     = spec.format ? spec.format : rootManifest.format;
    unit.platform                   = spec.platform;
    unit.environments               = spec.environments;
    for (auto const& [k, v]: spec.extraInfo) {
        unit.extraInfo[k] = v;
    }
    return unit;
}

auto MakeUnitDescriptor(const std::string_view              pluginName,
                        const std::string_view              ownerKey,
                        std::filesystem::path const&        directory,
                        CloverNT::Plugin::Manifest const&   unitManifest,
                        PluginRuntime::SubPluginSpec const& spec) -> CloverNT::Plugin::PluginUnitDescriptor {
    return CloverNT::Plugin::PluginUnitDescriptor{
            .pluginName    = std::string(pluginName),
            .unitId        = spec.id,
            .ownerKey      = std::string(ownerKey),
            .type          = spec.type,
            .directory     = directory,
            .entry         = spec.entry,
            .preloadEntry  = spec.preloadEntry,
            .rendererEntry = spec.rendererEntry,
            .format        = unitManifest.format,
            .platform      = spec.platform,
            .extraInfo     = unitManifest.extraInfo,
    };
}

auto ActivePlatformUnits(std::vector<PluginRuntime::SubPluginSpec> const& specs)
        -> std::vector<PluginRuntime::SubPluginSpec> {
    std::vector<PluginRuntime::SubPluginSpec> active;
    for (auto const& spec: specs) {
        if (Resolver::SupportsCurrentRuntime(spec)) {
            active.push_back(spec);
        }
    }
    return active;
}

auto ValidateHotManifest(
        CloverNT::Plugin::Manifest const&                                                    manifest,
        std::map<std::string, std::shared_ptr<CloverNT::Plugin::Plugin>, std::less<>> const& loadedPlugins,
        const std::string_view ignoreSelf) -> Expected<void> {
    if (!Resolver::SupportsCurrentRuntime(manifest)) {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::Unsupported,
                                    manifest.name + " does not support this platform or environment"));
    }
    for (const auto& [dependency, requiredVersion]: manifest.dependencies) {
        if (dependency == ignoreSelf) {
            continue;
        }
        const auto depIt = loadedPlugins.find(dependency);
        if (depIt == loadedPlugins.end() || !depIt->second ||
            depIt->second->state() != CloverNT::Plugin::PluginState::Loaded) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::InvalidState,
                                        std::format("{} is missing dependency {}", manifest.name, dependency)));
        }
        if (!Resolver::VersionMatches(depIt->second->manifest(), requiredVersion)) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::InvalidState,
                                        std::format("{} dependency {} version mismatch", manifest.name, dependency)));
        }
    }
    for (const auto& [conflict, conflictVersion]: manifest.conflicts) {
        if (conflict == ignoreSelf) {
            continue;
        }
        if (const auto conflictIt = loadedPlugins.find(conflict);
            conflictIt != loadedPlugins.end() && conflictIt->second &&
            conflictIt->second->state() == CloverNT::Plugin::PluginState::Loaded &&
            (!conflictVersion || !conflictIt->second->manifest().version ||
             Resolver::VersionMatches(conflictIt->second->manifest(), conflictVersion))) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::InvalidState,
                                        std::format("{} conflicts with loaded plugin {}", manifest.name, conflict)));
        }
    }
    for (const auto& [otherName, otherPlugin]: loadedPlugins) {
        if (otherName == ignoreSelf || !otherPlugin || otherPlugin->state() != CloverNT::Plugin::PluginState::Loaded) {
            continue;
        }
        if (const auto conflictIt = otherPlugin->manifest().conflicts.find(manifest.name);
            conflictIt != otherPlugin->manifest().conflicts.end() &&
            (!conflictIt->second || !manifest.version || Resolver::VersionMatches(manifest, conflictIt->second))) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::InvalidState,
                                        std::format("{} conflicts with loaded plugin {}", manifest.name, otherName)));
        }
    }
    return {};
}


} // namespace CloverNT::Core::Plugin::Internal

namespace CloverNT::Core::Plugin {

namespace ApiPlugin = CloverNT::Plugin;
using namespace CloverNT::Core::Plugin::Internal;

void PluginRuntime::LoadReporter::reset() {
    std::lock_guard lock(mMutex);
    mLoaded         = 0;
    mHeaderPrinted  = false;
    mSummaryPrinted = false;
}

void PluginRuntime::LoadReporter::ensureHeader() {
    std::lock_guard lock(mMutex);
    if (!mHeaderPrinted) {
        GetLogger().info("Loading plugins...");
        mHeaderPrinted = true;
    }
}

void PluginRuntime::LoadReporter::recordLoaded(const std::string_view label) {
    ensureHeader();
    std::lock_guard lock(mMutex);
    GetLogger().info("Loaded {}", label);
    ++mLoaded;
}

void PluginRuntime::LoadReporter::recordFailed(const std::string_view name, const std::string_view reason) {
    ensureHeader();
    std::lock_guard lock(mMutex);
    GetLogger().error("Failed to load {}: {}", name, reason);
}

void PluginRuntime::LoadReporter::finish() {
    std::lock_guard lock(mMutex);
    if (!mSummaryPrinted) {
        GetLogger().info("Loaded {} plugin(s).", mLoaded);
        mSummaryPrinted = true;
    }
}


auto PluginRuntime::resolveManagedPluginDirectory(const std::string_view pluginName) const
        -> Expected<std::filesystem::path> {
    if (pluginName == kCorePluginName) {
        return Unexpected(
                makePluginError("builtin core plugin cannot be enabled or disabled", CommonErrorCode::Unsupported));
    }
    if (pluginName.empty() || pluginName == "." || pluginName == ".." || pluginName.find('/') != std::string::npos ||
        pluginName.find('\\') != std::string::npos || pluginName.find(':') != std::string::npos ||
        pluginName.find(kSubUnitSeparator) != std::string::npos) {
        return Unexpected(
                makePluginError("invalid plugin name: " + std::string(pluginName), CommonErrorCode::InvalidArgument));
    }

    std::filesystem::path                pluginsDirectory;
    std::optional<std::filesystem::path> knownDirectory;
    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return Unexpected(makePluginError("plugin runtime is not initialized", CommonErrorCode::InvalidState));
        }
        if (const auto lit = mLoadedPlugins.find(pluginName);
            lit != mLoadedPlugins.end() && lit->second && lit->second->isBuiltin()) {
            return Unexpected(
                    makePluginError(std::string(pluginName) + " is a builtin plugin", CommonErrorCode::Unsupported));
        }
        pluginsDirectory = mPluginsDirectory;
        if (const auto it = mManifests.find(pluginName); it != mManifests.end()) {
            knownDirectory = it->second.directory;
        }
    }

    std::error_code ec;
    const auto      normalizedPluginsDir = std::filesystem::absolute(pluginsDirectory, ec).lexically_normal();
    if (ec) {
        return Unexpected(makePluginError(std::string(pluginName) + " invalid plugins directory: " + ec.message(),
                                          CommonErrorCode::InvalidArgument));
    }
    const auto candidateDir    = knownDirectory ? *knownDirectory : (normalizedPluginsDir / pluginName);
    const auto pluginDirectory = std::filesystem::absolute(candidateDir, ec).lexically_normal();
    if (ec || !CloverNT::Utils::System::IsPathInside(pluginDirectory, normalizedPluginsDir) ||
        pluginDirectory == normalizedPluginsDir) {
        return Unexpected(makePluginError(std::string(pluginName) + " resolves outside plugins directory",
                                          CommonErrorCode::InvalidArgument));
    }
    if (!std::filesystem::is_directory(pluginDirectory, ec) || ec ||
        !std::filesystem::is_regular_file(pluginDirectory / "clover.json", ec) || ec) {
        return Unexpected(makePluginError("unknown plugin: " + std::string(pluginName), CommonErrorCode::NotFound));
    }
    return pluginDirectory;
}

auto PluginRuntime::scan() const -> std::vector<ApiPlugin::PluginListing> {
    std::filesystem::path              pluginsDirectory;
    std::set<std::string, std::less<>> loadedNames;
    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return {};
        }
        pluginsDirectory = mPluginsDirectory;
        for (auto const& name: mLoadedPlugins | std::views::keys) {
            loadedNames.emplace(name);
        }
    }

    std::vector<ApiPlugin::PluginListing> result;
    std::error_code                       ec;
    if (!std::filesystem::exists(pluginsDirectory, ec) || ec) {
        return result;
    }
    std::filesystem::directory_iterator iterator(pluginsDirectory, ec);
    if (ec) {
        return result;
    }
    for (auto const& entry: iterator) {
        if (std::error_code entryEc; !entry.is_directory(entryEc) || entryEc) {
            continue;
        }
        auto manifest = Resolver::LoadManifest(entry.path());
        if (!manifest) {
            continue;
        }
        auto const& value    = manifest.value();
        const auto  category = CategoryOf(value.type);
        result.emplace_back(ApiPlugin::PluginListing{
                .name        = std::string(category) + ":" + value.name,
                .type        = std::string(category),
                .version     = value.version,
                .author      = value.author.value_or(std::string{}),
                .description = value.description.value_or(std::string{}),
                .passive     = value.passive,
                .loaded      = loadedNames.contains(value.name),
                .disabled    = Resolver::IsPluginDirectoryDisabled(entry.path()),
        });
    }
    return result;
}


bool PluginRuntime::isPluginDisabled(const std::string_view name) const {
    auto [externalLoader, pluginName] = resolveRoute(name);
    (void) externalLoader;
    const auto dir = resolveManagedPluginDirectory(pluginName);
    return dir.has_value() && Resolver::IsPluginDirectoryDisabled(*dir);
}


} // namespace CloverNT::Core::Plugin
