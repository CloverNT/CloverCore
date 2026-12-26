#include <CloverNT/Core/Plugin/PluginRuntimeInternal.hpp>

namespace CloverNT::Core::Plugin {

namespace ApiPlugin = CloverNT::Plugin;
using namespace CloverNT::Core::Plugin::Internal;


auto PluginRuntime::rescan() -> Expected<std::size_t> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::Loading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }

    std::filesystem::path pluginsDirectory;
    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return Unexpected(makePluginError("plugin runtime is not initialized", CommonErrorCode::InvalidState));
        }
        pluginsDirectory = mPluginsDirectory;
    }

    std::error_code ec;
    if (!std::filesystem::exists(pluginsDirectory, ec) || ec) {
        return std::size_t{0};
    }
    std::filesystem::directory_iterator iterator(pluginsDirectory, ec);
    if (ec) {
        return Unexpected(makePluginError("failed to enumerate plugins directory: " + ec.message(),
                                          CommonErrorCode::OperationFailed));
    }

    bool discoveredAny = false;
    for (auto const& entry: iterator) {
        if (std::error_code entryEc; !entry.is_directory(entryEc) || entryEc) {
            continue;
        }
        auto parsed = Resolver::LoadParsedManifest(entry.path());
        if (!parsed) {
            continue;
        }
        auto value = std::move(parsed->manifest);
        if (value.type == "raw") {
            continue;
        }
        std::lock_guard lock(mMutex);
        if (mManifests.contains(value.name)) {
            continue; // already known from the initial scan or an earlier rescan
        }
        auto name = value.name;
        mManifests.emplace(std::move(name),
                           ManifestEntry{std::move(value), entry.path(), std::move(parsed->subPlugins)});
        discoveredAny = true;
    }
    if (!discoveredAny) {
        return std::size_t{0};
    }

    Resolver::ManifestMap manifests;
    {
        std::lock_guard lock(mMutex);
        manifests = mManifests;
    }
    auto [selected, selectionLog] = Resolver::ResolveLoadSet(manifests);
    if (!selectionLog.empty()) {
        LogError(selectionLog);
    }
    auto order = Resolver::SortLoadOrder(manifests, selected);
    if (!order) {
        return Unexpected(makePluginError(order.error().message, CommonErrorCode::InvalidState));
    }

    std::size_t                        queued               = 0;
    std::size_t                        queuedJs             = 0;
    bool                               anyLoadedTouchesView = false;
    std::set<std::string, std::less<>> failed;
    for (auto const& name: order.value()) {
        if (name == kCorePluginName) {
            continue;
        }
        {
            std::lock_guard lock(mMutex);
            if (mLoadedPlugins.contains(name)) {
                continue; // already loaded or pending from the initial load / an earlier rescan
            }
        }
        auto const& entry    = manifests.at(name);
        auto        manifest = entry.manifest;
        if (Resolver::IsPluginDirectoryDisabled(entry.directory) || manifest.type == "raw") {
            continue;
        }

        const auto activeSpecs =
                manifest.type == "mixed" ? ActivePlatformUnits(entry.subPlugins) : std::vector<SubPluginSpec>{};
        const bool requiresSyncDeps = manifest.type == "native" ||
                                      (manifest.type == "mixed" && std::ranges::any_of(activeSpecs, [](auto const& s) {
                                           return s.type == "native";
                                       }));

        bool dependencyMissing = false;
        {
            std::lock_guard lock(mMutex);
            for (const auto& dependency: manifest.dependencies | std::views::keys) {
                if (const auto depIt = mLoadedPlugins.find(dependency);
                    failed.contains(dependency) || depIt == mLoadedPlugins.end() || !depIt->second ||
                    (requiresSyncDeps && depIt->second->state() != ApiPlugin::PluginState::Loaded)) {
                    dependencyMissing = true;
                    break;
                }
            }
        }
        if (dependencyMissing) {
            failed.emplace(name);
            mReporter.recordFailed(name, "a dependency is not loaded");
            continue;
        }

        std::error_code dirEc;
        auto            pluginDirectory = std::filesystem::absolute(entry.directory, dirEc).lexically_normal();
        if (dirEc) {
            failed.emplace(name);
            mReporter.recordFailed(name, "invalid directory: " + dirEc.message());
            continue;
        }

        if (manifest.type == "native") {
            auto loaded = loadNativePlugin(std::move(manifest), pluginDirectory);
            if (!loaded) {
                failed.emplace(name);
                mReporter.recordFailed(name, loaded.error().message);
                continue;
            }
            commitNativePlugin(loaded.value());
            mReporter.recordLoaded(PluginLabel(name, loaded.value()->manifest().version));
            ++queued;
            continue;
        }

        if (manifest.type == "js") {
            auto built = MakeJsPlugin(std::move(manifest), pluginDirectory);
            if (!built) {
                failed.emplace(name);
                mReporter.recordFailed(name, built.error().message);
                continue;
            }
            auto plugin = built.value();
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loading);
            {
                std::lock_guard lock(mMutex);
                mLoadedPlugins.emplace(std::string(plugin->name()), plugin);
                mLoadOrder.emplace_back(plugin->name());
            }
            if (auto scheduled = mJs->enqueue(plugin); scheduled) {
                std::lock_guard lock(mMutex);
                ++mJsPending;
                ++queuedJs;
                ++queued;
            } else {
                PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
                {
                    std::lock_guard lock(mMutex);
                    mLoadedPlugins.erase(name);
                    std::erase(mLoadOrder, name);
                }
                failed.emplace(name);
                mReporter.recordFailed(name, "failed to schedule: " + scheduled.error().message);
            }
            continue;
        }

        if (manifest.type == "mixed") {
            bool touchesView = false;
            if (auto loaded = loadMixedPlugin(manifest, entry.subPlugins, pluginDirectory, false, &touchesView);
                !loaded) {
                failed.emplace(name);
                mReporter.recordFailed(name, loaded.error().message);
                continue;
            }
            anyLoadedTouchesView = anyLoadedTouchesView || touchesView;
            ++queued;
            continue;
        }

        auto plugin = std::make_shared<ApiPlugin::Plugin>(std::move(manifest), /*unloadable*/ true);
        PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loading);
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.emplace(std::string(plugin->name()), plugin);
            mLoadOrder.emplace_back(plugin->name());
            mPendingExternal.push_back(PendingExternal{.name       = std::string(plugin->name()),
                                                       .loaderId   = std::string(CategoryOf(plugin->manifest().type)),
                                                       .directory  = pluginDirectory,
                                                       .unit       = std::nullopt,
                                                       .unitPlugin = nullptr});
        }
        ++queued;
    }

    if (queued == 0) {
        return std::size_t{0};
    }

    if (queuedJs > 0 && Platform::NodeEnvironment::isRunnable() && mJs->isReady()) {
        mJs->driveQueuedPlugins();
    }

    bool jsInFlight = false;
    {
        std::lock_guard lock(mMutex);
        jsInFlight = mJsPending > 0;
    }
    if (!jsInFlight) {
        drainPendingExternal();
    }
    if (anyLoadedTouchesView && !Host::IsHeadless() && Platform::NodeEnvironment::isRunnable() && mJs->isReady() &&
        !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }
    return queued;
}

auto PluginRuntime::reloadPlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    auto guard                        = LifecycleGuard::acquire(
            *this, LifecycleOperation::Unloading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }

    if (externalLoader) {
        std::shared_ptr<ApiPlugin::Plugin> external;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoadedPlugins.find(pluginName);
            if (it == mLoadedPlugins.end()) {
                return Unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
            }
            if (pluginName == kCorePluginName || it->second->isBuiltin()) {
                return Unexpected(makePluginError("CloverCore cannot be reloaded", CommonErrorCode::Unsupported));
            }
            if (it->second->state() != ApiPlugin::PluginState::Loaded) {
                return Unexpected(
                        makePluginError(pluginName + " is not in Loaded state", CommonErrorCode::InvalidState));
            }
            for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
                if (otherName != pluginName && Resolver::ManifestDependsOn(otherPlugin->manifest(), pluginName)) {
                    return Unexpected(makePluginError(
                            std::format("{} cannot be reloaded because {} depends on it", pluginName, otherName),
                            CommonErrorCode::InvalidState));
                }
            }
            external = it->second;
            PluginAccess::setState(*external, ApiPlugin::PluginState::Loading);
        }
        if (auto result = externalLoader->reload(pluginName); !result) {
            {
                std::lock_guard lock(mMutex);
                PluginAccess::setState(*external, ApiPlugin::PluginState::Loaded);
            }
            return Unexpected(makePluginError(pluginName + " reload failed: " + result.error().message,
                                              CommonErrorCode::CallbackFailed));
        }
        {
            std::lock_guard lock(mMutex);
            PluginAccess::setState(*external, ApiPlugin::PluginState::Loaded);
        }
        LogInfo(pluginName + " reloaded");
        return {};
    }

    std::shared_ptr<ApiPlugin::JsPlugin>     js;
    std::shared_ptr<ApiPlugin::NativePlugin> native;
    std::shared_ptr<ApiPlugin::MixedPlugin>  mixed;
    {
        std::lock_guard lock(mMutex);
        const auto      pluginIt = mLoadedPlugins.find(pluginName);
        if (pluginIt == mLoadedPlugins.end()) {
            return Unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
        }
        if (pluginName == kCorePluginName || pluginIt->second->isBuiltin()) {
            return Unexpected(makePluginError("CloverCore cannot be reloaded", CommonErrorCode::Unsupported));
        }
        js     = std::dynamic_pointer_cast<ApiPlugin::JsPlugin>(pluginIt->second);
        native = std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(pluginIt->second);
        mixed  = std::dynamic_pointer_cast<ApiPlugin::MixedPlugin>(pluginIt->second);
        if (!js && !native && !mixed) {
            return Unexpected(makePluginError(pluginName + " only JS, native, and mixed plugins support reload",
                                              CommonErrorCode::Unsupported));
        }
        if (pluginIt->second->state() != ApiPlugin::PluginState::Loaded) {
            return Unexpected(makePluginError(pluginName + " is not in Loaded state", CommonErrorCode::InvalidState));
        }
        for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
            if (otherName != pluginName && Resolver::ManifestDependsOn(otherPlugin->manifest(), pluginName)) {
                return Unexpected(makePluginError(
                        std::format("{} cannot be reloaded because {} depends on it", pluginName, otherName),
                        CommonErrorCode::InvalidState));
            }
        }
        if (native && !native->hasUnloadHandler()) {
            return Unexpected(
                    makePluginError(pluginName + " does not support hot reload because it defines no unload()",
                                    CommonErrorCode::Unsupported));
        }
        if (mixed && !mixed->isUnloadable()) {
            return Unexpected(makePluginError(
                    pluginName + " does not support hot reload because a native sub-plugin defines no unload()",
                    CommonErrorCode::Unsupported));
        }
    }

    if (native) {
        return reloadNativePlugin(native);
    }
    if (mixed) {
        return reloadMixedPlugin(mixed);
    }
    return reloadJsPlugin(js);
}

auto PluginRuntime::reloadJsPlugin(std::shared_ptr<ApiPlugin::JsPlugin> const& plugin) -> Expected<void> {
    const std::string name(plugin->name());
    const auto        directory = plugin->directory();

    if (!Platform::NodeEnvironment::isRunnable() || !mJs->isReady()) {
        return Unexpected(
                makePluginError(name + " cannot reload while JS runtime is not ready", CommonErrorCode::Inactive));
    }

    auto parsed = Resolver::LoadParsedManifest(directory);
    if (!parsed) {
        return Unexpected(
                makePluginError(name + " manifest error: " + parsed.error().message, CommonErrorCode::ParseFailed));
    }
    if (parsed->manifest.type != "js") {
        return Unexpected(makePluginError(name + " is no longer a JS plugin; unload it and load it again",
                                          CommonErrorCode::Unsupported));
    }
    if (parsed->manifest.name != name) {
        return Unexpected(makePluginError(std::format("{} manifest name changed to '{}'; unload it and load it again",
                                                      name,
                                                      parsed->manifest.name),
                                          CommonErrorCode::Unsupported));
    }
    {
        std::lock_guard lock(mMutex);
        if (auto valid = ValidateHotManifest(parsed->manifest, mLoadedPlugins, name); !valid) {
            return Unexpected(valid.error());
        }
    }

    auto built = MakeJsPlugin(std::move(parsed->manifest), directory);
    if (!built) {
        return Unexpected(makePluginError(name + ": " + built.error().message, CommonErrorCode::NotFound));
    }
    auto refreshed = std::move(built.value());
    PluginAccess::setState(*refreshed, ApiPlugin::PluginState::Loading);

    if (auto scheduled = mJs->enqueue(refreshed); !scheduled) {
        return Unexpected(makePluginError(name + " failed to schedule: " + scheduled.error().message));
    }

    if (auto result = mJs->reloadPlugin(name); !result) {
        {
            std::lock_guard lock(mMutex);
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
            PluginAccess::setState(*refreshed, ApiPlugin::PluginState::Failed);
            mLoadedPlugins.erase(name);
            std::erase(mLoadOrder, name);
        }
        mJs->forget(name);
        notifyPluginUnloaded(name);
        return Unexpected(
                makePluginError(name + " reload failed: " + result.error().message, CommonErrorCode::CallbackFailed));
    }

    {
        std::lock_guard lock(mMutex);
        PluginAccess::setState(*refreshed, ApiPlugin::PluginState::Loaded);
        mLoadedPlugins.insert_or_assign(name, refreshed);
        mManifests.insert_or_assign(name, ManifestEntry{refreshed->manifest(), directory, {}});
    }
    LogInfo(name + " reloaded");
    return {};
}

auto PluginRuntime::loadPlugin(std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    auto guard                        = LifecycleGuard::acquire(
            *this, LifecycleOperation::Loading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }

    if (externalLoader) {
        ApiPlugin::Manifest manifest;
        {
            std::lock_guard lock(mMutex);
            if (mLoadedPlugins.contains(pluginName)) {
                return Unexpected(makePluginError(pluginName + " is already loaded", CommonErrorCode::AlreadyExists));
            }
            const auto it = mManifests.find(pluginName);
            if (it == mManifests.end()) {
                return Unexpected(makePluginError("unknown plugin: " + pluginName, CommonErrorCode::NotFound));
            }
            if (Resolver::IsPluginDirectoryDisabled(it->second.directory)) {
                return Unexpected(
                        makePluginError(pluginName + " is disabled (.disabled)", CommonErrorCode::InvalidState));
            }
            manifest = it->second.manifest;
            if (auto valid = ValidateHotManifest(manifest, mLoadedPlugins); !valid) {
                return Unexpected(valid.error());
            }
        }
        if (auto result = externalLoader->load(pluginName); !result) {
            return Unexpected(makePluginError(pluginName + " load failed: " + result.error().message,
                                              CommonErrorCode::CallbackFailed));
        }
        auto plugin = std::make_shared<ApiPlugin::Plugin>(std::move(manifest), /*unloadable*/ true);
        PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loaded);
        std::string label = PluginLabel(plugin->name(), plugin->manifest().version);
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.emplace(pluginName, plugin);
            mLoadOrder.emplace_back(pluginName);
        }
        LogInfo("Loaded " + label);
        return {};
    }

    if (pluginName.empty() || pluginName == "." || pluginName == ".." || pluginName.find('/') != std::string::npos ||
        pluginName.find('\\') != std::string::npos || pluginName.find(':') != std::string::npos ||
        pluginName.find(ApiPlugin::Detail::kSubUnitSeparator) != std::string::npos) {
        return Unexpected(makePluginError("invalid plugin name: " + pluginName, CommonErrorCode::InvalidArgument));
    }

    std::filesystem::path                pluginsDirectory;
    std::optional<std::filesystem::path> knownDirectory;
    {
        std::lock_guard lock(mMutex);
        if (mLoadedPlugins.contains(pluginName)) {
            return Unexpected(makePluginError(pluginName + " is already loaded", CommonErrorCode::AlreadyExists));
        }
        pluginsDirectory = mPluginsDirectory;
        if (const auto it = mManifests.find(pluginName); it != mManifests.end()) {
            knownDirectory = it->second.directory;
        }
    }

    std::error_code directoryEc;
    const auto      normalizedPluginsDir = std::filesystem::absolute(pluginsDirectory, directoryEc).lexically_normal();
    if (directoryEc) {
        return Unexpected(makePluginError(pluginName + " invalid plugins directory: " + directoryEc.message(),
                                          CommonErrorCode::InvalidArgument));
    }
    const auto candidateDir    = knownDirectory ? *knownDirectory : (normalizedPluginsDir / pluginName);
    const auto pluginDirectory = std::filesystem::absolute(candidateDir, directoryEc).lexically_normal();
    if (directoryEc || !CloverNT::Utils::System::IsPathInside(pluginDirectory, normalizedPluginsDir) ||
        pluginDirectory == normalizedPluginsDir) {
        return Unexpected(
                makePluginError(pluginName + " resolves outside plugins directory", CommonErrorCode::InvalidArgument));
    }
    if (Resolver::IsPluginDirectoryDisabled(pluginDirectory)) {
        return Unexpected(makePluginError(pluginName + " is disabled (.disabled)", CommonErrorCode::InvalidState));
    }
    auto parsedResult = Resolver::LoadParsedManifest(pluginDirectory);
    if (!parsedResult) {
        return Unexpected(makePluginError(pluginName + " manifest error: " + parsedResult.error().message,
                                          CommonErrorCode::ParseFailed));
    }
    auto manifest   = std::move(parsedResult->manifest);
    auto subPlugins = std::move(parsedResult->subPlugins);
    if (manifest.type != "js" && manifest.type != "native" && manifest.type != "mixed") {
        return Unexpected(makePluginError(pluginName + " only JS, native, and mixed plugins support hot load",
                                          CommonErrorCode::Unsupported));
    }

    {
        std::lock_guard lock(mMutex);
        if (mLoadedPlugins.contains(manifest.name)) {
            return Unexpected(makePluginError(manifest.name + " is already loaded", CommonErrorCode::AlreadyExists));
        }
        if (auto valid = ValidateHotManifest(manifest, mLoadedPlugins); !valid) {
            return Unexpected(valid.error());
        }
    }

    if (manifest.type == "mixed") {
        bool touchesView = false;
        auto loaded      = loadMixedPlugin(manifest, std::move(subPlugins), pluginDirectory, false, &touchesView);
        if (loaded && !Host::IsHeadless() && touchesView && Platform::NodeEnvironment::isRunnable() && mJs->isReady() &&
            !mJs->hasLifecycleHook()) {
            mJs->reloadWindows();
        }
        return loaded;
    }

    if (manifest.type == "native") {
        auto loaded = loadNativePlugin(std::move(manifest), pluginDirectory);
        if (!loaded) {
            return Unexpected(makePluginError(pluginName + " load failed: " + loaded.error().message,
                                              CommonErrorCode::CallbackFailed));
        }
        commitNativePlugin(loaded.value());
        LogInfo("Loaded " + PluginLabel(pluginName, loaded.value()->manifest().version));
        return {};
    }

    auto built = MakeJsPlugin(std::move(manifest), pluginDirectory);
    if (!built) {
        return Unexpected(makePluginError(pluginName + ": " + built.error().message, CommonErrorCode::NotFound));
    }
    auto plugin = built.value();
    PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loading);
    {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.emplace(pluginName, plugin);
        mLoadOrder.emplace_back(pluginName);
    }
    if (auto scheduled = mJs->enqueue(plugin); !scheduled) {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.erase(pluginName);
        std::erase(mLoadOrder, pluginName);
        return Unexpected(makePluginError(pluginName + " failed to schedule: " + scheduled.error().message));
    }

    auto result = mJs->loadPlugin(pluginName);
    {
        std::lock_guard lock(mMutex);
        if (result) {
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loaded);
            mManifests.insert_or_assign(pluginName, ManifestEntry{plugin->manifest(), pluginDirectory, {}});
        } else {
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
            mLoadedPlugins.erase(pluginName);
            std::erase(mLoadOrder, pluginName);
        }
    }
    if (!result) {
        mJs->forget(pluginName);
        notifyPluginUnloaded(pluginName);
        return Unexpected(makePluginError(pluginName + " load failed: " + result.error().message,
                                          CommonErrorCode::CallbackFailed));
    }
    if (!Host::IsHeadless() && Resolver::PluginTouchesView(*plugin) && Platform::NodeEnvironment::isRunnable() &&
        mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }
    LogInfo("Loaded " + PluginLabel(plugin->name(), plugin->manifest().version));
    return {};
}

auto PluginRuntime::enablePlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    (void) externalLoader;
    auto dirRes = resolveManagedPluginDirectory(pluginName);
    if (!dirRes) {
        return Unexpected(dirRes.error());
    }
    const auto      markerPath = *dirRes / Resolver::kDisabledMarkerFile;
    std::error_code ec;
    if (std::filesystem::exists(markerPath, ec)) {
        std::filesystem::remove(markerPath, ec);
        if (ec) {
            return Unexpected(
                    makePluginError("failed to remove .disabled marker for " + pluginName + ": " + ec.message(),
                                    CommonErrorCode::OperationFailed));
        }
    }
    if (const auto loadedPlugin = getPlugin(pluginName); loadedPlugin != nullptr) {
        LogInfo(pluginName + " re-enabled (.disabled removed)");
        return {};
    }
    return loadPlugin(name);
}

auto PluginRuntime::disablePlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    (void) externalLoader;
    auto dirRes = resolveManagedPluginDirectory(pluginName);
    if (!dirRes) {
        return Unexpected(dirRes.error());
    }
    const auto      markerPath = *dirRes / Resolver::kDisabledMarkerFile;
    std::error_code ec;
    const bool      alreadyExisted = std::filesystem::exists(markerPath, ec) && !ec;
    if (!alreadyExisted) {
        std::ofstream marker(markerPath, std::ios::binary | std::ios::trunc);
        if (!marker) {
            return Unexpected(makePluginError("failed to create .disabled marker for " + pluginName,
                                              CommonErrorCode::OperationFailed));
        }
    }
    if (const auto loadedPlugin = getPlugin(pluginName); loadedPlugin != nullptr) {
        const auto native       = std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(loadedPlugin);
        const bool canHotUnload = native ? native->hasUnloadHandler() : loadedPlugin->isUnloadable();
        if (!canHotUnload) {
            LogInfo(pluginName + " disabled (.disabled created; takes effect on next launch)");
            return {};
        }
        if (auto unloaded = unloadPlugin(name); !unloaded) {
            if (!alreadyExisted) {
                std::error_code rmEc;
                (void) std::filesystem::remove(markerPath, rmEc);
            }
            return unloaded;
        }
    }
    LogInfo(pluginName + " disabled");
    return {};
}

} // namespace CloverNT::Core::Plugin
