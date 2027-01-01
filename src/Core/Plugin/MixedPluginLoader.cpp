#include <CloverNT/Core/Plugin/PluginRuntimeInternal.hpp>

namespace CloverNT::Core::Plugin {

namespace ApiPlugin = CloverNT::Plugin;
using namespace CloverNT::Core::Plugin::Internal;

void PluginRuntime::settlePendingMixedBoot(std::string const& pluginName) {
    std::shared_ptr<ApiPlugin::MixedPlugin> loadedMixed;
    std::shared_ptr<ApiPlugin::MixedPlugin> failedMixed;
    std::string                             failureReason;
    {
        std::lock_guard lock(mMutex);
        const auto      it = mPendingMixed.find(pluginName);
        if (it == mPendingMixed.end()) {
            return;
        }
        if (it->second.failed) {
            std::erase_if(mPendingExternal, [&](PendingExternal const& ext) { return ext.name == pluginName; });
            it->second.remainingExternalUnits = 0;
            if (it->second.remainingJsUnits > 0) {
                return; // wait for queued JS units of this plugin in driveJsLoad to finish
            }
            failedMixed   = it->second.mixed;
            failureReason = it->second.failureReason;
            std::erase_if(mPendingMixedJsUnits, [&](auto const& pair) { return pair.second == pluginName; });
            mPendingMixed.erase(it);
        } else {
            if (it->second.remainingJsUnits > 0 || it->second.remainingExternalUnits > 0) {
                return;
            }
            std::string missingDep;
            for (const auto& dep: it->second.mixed->manifest().dependencies | std::views::keys) {
                if (const auto depIt = mLoadedPlugins.find(dep);
                    depIt == mLoadedPlugins.end() || !depIt->second ||
                    depIt->second->state() != ApiPlugin::PluginState::Loaded) {
                    missingDep = dep;
                    break;
                }
            }
            if (!missingDep.empty()) {
                failedMixed   = it->second.mixed;
                failureReason = "dependency '" + missingDep + "' is not loaded";
            } else {
                loadedMixed = it->second.mixed;
                PluginAccess::setUnloadable(*loadedMixed, it->second.unloadable);
                PluginAccess::setState(*loadedMixed, ApiPlugin::PluginState::Loaded);
            }
            std::erase_if(mPendingMixedJsUnits, [&](auto const& pair) { return pair.second == pluginName; });
            mPendingMixed.erase(it);
        }
    }

    if (loadedMixed) {
        syncRendererNativeLibs();
        mReporter.recordLoaded(PluginLabel(pluginName, loadedMixed->manifest().version));
        return;
    }
    if (failedMixed) {
        for (auto const& unit: std::views::reverse(PluginAccess::subPlugins(*failedMixed))) {
            if (!unit || unit->state() != ApiPlugin::PluginState::Loaded) {
                continue;
            }
            const auto ownerKey = OwnerKeyOf(*unit);
            if (auto torn = teardownUnit(unit, ownerKey, TeardownMode::BulkUnload); !torn) {
                GetLogger().warn("Rollback of failed mixed plugin '{}' unit '{}' reported errors: {}",
                                 pluginName,
                                 ownerKey,
                                 torn.error().message);
            }
        }
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(pluginName);
            std::erase(mLoadOrder, pluginName);
            PluginAccess::setState(*failedMixed, ApiPlugin::PluginState::Failed);
            syncRendererNativeLibsLocked();
        }
        notifyPluginUnloaded(pluginName);
        mReporter.recordFailed(pluginName, failureReason.empty() ? "sub-plugin failed to load" : failureReason);
    }
}


void PluginRuntime::drainPendingExternal() {
    std::vector<PendingExternal> pending;
    {
        std::lock_guard lock(mMutex);
        pending.swap(mPendingExternal);
    }
    for (auto const& item: pending) {
        if (item.unit.has_value()) {
            std::shared_ptr<ApiPlugin::PluginLoader> loader;
            std::shared_ptr<ApiPlugin::Plugin>       plugin;
            std::string                              missingDep;
            bool                                     skipUnit = false;
            {
                std::lock_guard lock(mMutex);
                const auto      bootIt = mPendingMixed.find(item.name);
                if (bootIt == mPendingMixed.end() || bootIt->second.failed) {
                    skipUnit = true;
                } else {
                    loader              = findLoaderLocked(item.loaderId);
                    const auto pluginIt = mLoadedPlugins.find(item.name);
                    plugin              = pluginIt == mLoadedPlugins.end() ? nullptr : pluginIt->second;
                    if (plugin) {
                        for (const auto& dep: plugin->manifest().dependencies | std::views::keys) {
                            if (const auto depIt = mLoadedPlugins.find(dep);
                                depIt == mLoadedPlugins.end() || !depIt->second ||
                                depIt->second->state() != ApiPlugin::PluginState::Loaded) {
                                missingDep = dep;
                                break;
                            }
                        }
                    }
                }
            }
            if (skipUnit || !plugin) {
                continue;
            }
            const auto failMixedUnit = [&](std::string reason) {
                if (item.unitPlugin) {
                    PluginAccess::setState(*item.unitPlugin, ApiPlugin::PluginState::Failed);
                }
                {
                    std::lock_guard lock(mMutex);
                    if (const auto bootIt = mPendingMixed.find(item.name); bootIt != mPendingMixed.end()) {
                        bootIt->second.failed = true;
                        if (bootIt->second.failureReason.empty()) {
                            bootIt->second.failureReason = std::move(reason);
                        }
                        if (bootIt->second.remainingExternalUnits > 0) {
                            --bootIt->second.remainingExternalUnits;
                        }
                    }
                }
                settlePendingMixedBoot(item.name);
            };
            if (!missingDep.empty()) {
                failMixedUnit("dependency '" + missingDep + "' is not loaded");
                continue;
            }
            if (!loader) {
                failMixedUnit("no loader registered for sub-plugin type '" + item.loaderId + "'");
                continue;
            }
            if (!loader->supportsSubPlugin()) {
                failMixedUnit("loader '" + item.loaderId + "' does not support mixed sub-plugins");
                continue;
            }
            if (auto result = loader->loadUnit(*item.unit); !result) {
                failMixedUnit(std::format("unit '{}' failed: {}", item.unit->ownerKey, result.error().message));
                continue;
            }
            if (item.unitPlugin) {
                PluginAccess::setState(*item.unitPlugin, ApiPlugin::PluginState::Loaded);
            }
            {
                std::lock_guard lock(mMutex);
                mExternalUnits.insert_or_assign(item.unit->ownerKey, *item.unit);
                if (const auto bootIt = mPendingMixed.find(item.name);
                    (bootIt != mPendingMixed.end()) && (bootIt->second.remainingExternalUnits > 0)) {
                    --bootIt->second.remainingExternalUnits;
                }
            }
            settlePendingMixedBoot(item.name);
            continue;
        }

        std::shared_ptr<ApiPlugin::PluginLoader> loader;
        std::shared_ptr<ApiPlugin::Plugin>       plugin;
        {
            std::lock_guard lock(mMutex);
            loader              = findLoaderLocked(item.loaderId);
            const auto pluginIt = mLoadedPlugins.find(item.name);
            plugin              = pluginIt == mLoadedPlugins.end() ? nullptr : pluginIt->second;
        }
        if (!plugin) {
            continue; // unloaded/removed before the drain ran
        }
        const auto drop = [&](const std::string_view reason) {
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
            {
                std::lock_guard lock(mMutex);
                mLoadedPlugins.erase(item.name);
                std::erase(mLoadOrder, item.name);
            }
            mReporter.recordFailed(item.name, reason);
        };
        std::string missingDep;
        {
            std::lock_guard lock(mMutex);
            for (const auto& dep: plugin->manifest().dependencies | std::views::keys) {
                if (const auto depIt = mLoadedPlugins.find(dep);
                    depIt == mLoadedPlugins.end() || !depIt->second ||
                    depIt->second->state() != ApiPlugin::PluginState::Loaded) {
                    missingDep = dep;
                    break;
                }
            }
        }
        if (!missingDep.empty()) {
            drop("dependency '" + missingDep + "' is not loaded");
            continue;
        }
        if (!loader) {
            drop("no loader registered for type '" + item.loaderId + "'");
            continue;
        }
        if (auto result = loader->load(item.name); !result) {
            drop(result.error().message);
            continue;
        }
        PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loaded);
        mReporter.recordLoaded(PluginLabel(item.name, plugin->manifest().version));
    }
}


auto PluginRuntime::teardownMixedPlugin(std::shared_ptr<ApiPlugin::MixedPlugin> const& mixed, const TeardownMode mode)
        -> Expected<void> {
    const bool        recoverable   = mode == TeardownMode::HotUnload;
    const bool        finalShutdown = mode == TeardownMode::RuntimeShutdown || mode == TeardownMode::ProcessExit;
    const std::string name(mixed->name());
    auto&             subPlugins = PluginAccess::subPlugins(*mixed);

    if (!finalShutdown) {
        for (auto const& unit: subPlugins) {
            const auto native = std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(unit);
            if (native && unit->state() == ApiPlugin::PluginState::Loaded &&
                RunsInModuleOf(reinterpret_cast<const void*>(PluginAccess::loadCallback(*native)))) {
                return Unexpected(
                        makePluginError(name + " cannot be unloaded while the calling thread is running its code",
                                        CommonErrorCode::InvalidState));
            }
        }
    }

    if (recoverable) {
        const bool hasNative = std::ranges::any_of(subPlugins, [](auto const& u) {
            return std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(u) != nullptr;
        });
        if (hasNative) {
            if (auto runtime = RequireHookRuntime(); !runtime) {
                return Unexpected(runtime.error());
            }
        }
        std::lock_guard lock(mMutex);
        for (auto const& unit: subPlugins) {
            if (!unit || unit->state() != ApiPlugin::PluginState::Loaded) {
                continue;
            }
            const auto category = CategoryOf(unit->manifest().type);
            if (!IsBuiltinCategory(category) && findLoaderLocked(category) == nullptr) {
                return Unexpected(makePluginError(
                        std::format("{} cannot be unloaded: loader '{}' is not registered", name, category),
                        CommonErrorCode::NotFound));
            }
        }
    }

    const auto previousState = mixed->state();
    PluginAccess::setState(*mixed, ApiPlugin::PluginState::Unloading);

    std::vector<std::string> errors;
    bool                     anyUnitCommitted = false;
    TeardownMode             effectiveMode    = mode;

    for (auto const& unit: std::views::reverse(subPlugins)) {
        if (!unit) {
            continue;
        }
        const auto ownerKey  = OwnerKeyOf(*unit);
        const auto unitState = unit->state();
        if (unitState == ApiPlugin::PluginState::Loading) {
            if (std::dynamic_pointer_cast<ApiPlugin::JsPlugin>(unit) != nullptr) {
                mJs->forget(ownerKey);
            } else {
                std::lock_guard lock(mMutex);
                mExternalUnits.erase(ownerKey);
            }
            PluginAccess::setState(*unit, ApiPlugin::PluginState::Unloaded);
            anyUnitCommitted = true;
            continue;
        }
        if (unitState != ApiPlugin::PluginState::Loaded && unitState != ApiPlugin::PluginState::Failed) {
            continue;
        }

        bool committed = false;
        auto result    = teardownUnit(unit, ownerKey, effectiveMode, &committed);
        if (committed) {
            anyUnitCommitted = true;
        }
        if (!result) {
            if (recoverable && !anyUnitCommitted) {
                std::lock_guard lock(mMutex);
                PluginAccess::setState(*mixed,
                                       unit->state() == ApiPlugin::PluginState::Failed ? ApiPlugin::PluginState::Failed
                                                                                       : previousState);
                return Unexpected(result.error());
            }
            AppendError(errors, result.error().message);
            if (effectiveMode == TeardownMode::HotUnload) {
                effectiveMode = TeardownMode::BulkUnload;
            }
        }
    }

    {
        std::lock_guard lock(mMutex);
        std::erase_if(mPendingMixedJsUnits, [&](auto const& pair) { return pair.second == name; });
        std::erase_if(mPendingExternal, [&](PendingExternal const& ext) { return ext.name == name; });
        mPendingMixed.erase(name);
        mLoadedPlugins.erase(name);
        std::erase(mLoadOrder, name);
        PluginAccess::setState(*mixed,
                               errors.empty() ? ApiPlugin::PluginState::Unloaded : ApiPlugin::PluginState::Failed);
        syncRendererNativeLibsLocked();
    }
    for (auto const& unit: subPlugins) {
        if (const auto nativeUnit = std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(unit)) {
            auto& rendererImgDir = PluginAccess::rendererImageDirectory(*nativeUnit);
            Platform::DiscardRendererNativeImage(rendererImgDir);
            rendererImgDir.clear();
        }
    }
    notifyPluginUnloaded(name);

    if (!errors.empty()) {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::OperationFailed,
                                    name + " unload cleanup failed: " + JoinErrors(errors)));
    }
    LogInfo(name + (mode == TeardownMode::ProcessExit ? " stopped" : " unloaded"));
    return {};
}


auto PluginRuntime::loadMixedPlugin(const ApiPlugin::Manifest&   manifest,
                                    std::vector<SubPluginSpec>   subPlugins,
                                    std::filesystem::path const& directory,
                                    const bool                   silentLog,
                                    bool* const                  outTouchesView) -> Expected<void> {
    const std::string name        = manifest.name;
    const auto        activeSpecs = ActivePlatformUnits(subPlugins);
    if (activeSpecs.empty()) {
        return Unexpected(
                makePluginError(name + " has no sub-plugins supporting this platform", CommonErrorCode::Unsupported));
    }

    std::map<std::string, std::shared_ptr<ApiPlugin::JsPlugin>, std::less<>>     preparedJsById;
    std::map<std::string, std::shared_ptr<ApiPlugin::PluginLoader>, std::less<>> preparedLoadersById;
    bool                                                                         touchesView = false;

    for (auto const& spec: activeSpecs) {
        if (spec.type == "native") {
            if (!spec.entry.empty()) {
                if (auto validEntry = ValidateNativeEntry(spec.entry, directory); !validEntry) {
                    return Unexpected(
                            makePluginError(std::format("{} unit '{}': {}", name, spec.id, validEntry.error().message),
                                            CommonErrorCode::NotFound));
                }
            }
            if (!Host::IsHeadless() && spec.rendererEntry) {
                if (auto validRenderer = ValidateNativeEntry(*spec.rendererEntry, directory); !validRenderer) {
                    return Unexpected(makePluginError(
                            std::format(
                                    "{} unit '{}': invalid rendererEntry path: {}", name, spec.id, *spec.rendererEntry),
                            CommonErrorCode::NotFound));
                }
            }
            if (spec.entry.empty() && (Host::IsHeadless() || !spec.rendererEntry)) {
                return Unexpected(
                        makePluginError(std::format("{} unit '{}': native unit has no loadable entry", name, spec.id),
                                        CommonErrorCode::Unsupported));
            }
        } else if (spec.type == "js") {
            if (!Platform::NodeEnvironment::isRunnable() || !mJs->isReady()) {
                return Unexpected(makePluginError(name + " cannot load JS sub-plugin before JS runtime is ready",
                                                  CommonErrorCode::Inactive));
            }
            auto built = MakeJsPlugin(MakeUnitManifest(manifest, spec), directory);
            if (!built) {
                return Unexpected(makePluginError(std::format("{} unit '{}': {}", name, spec.id, built.error().message),
                                                  CommonErrorCode::NotFound));
            }
            const auto ownerKey = MakeUnitOwnerKey(name, spec.id);
            SetOwnerKey(built.value().get(), ownerKey);
            touchesView = touchesView || built.value()->preloadEntry().has_value() ||
                          built.value()->rendererEntry().has_value();
            preparedJsById.emplace(spec.id, std::move(built.value()));
        } else {
            const auto                               category = CategoryOf(spec.type);
            std::shared_ptr<ApiPlugin::PluginLoader> loader;
            {
                std::lock_guard lock(mMutex);
                loader = findLoaderLocked(category);
            }
            if (!loader) {
                return Unexpected(makePluginError(
                        std::format("{} unit '{}': no loader registered for type '{}'", name, spec.id, category),
                        CommonErrorCode::NotFound));
            }
            if (!loader->supportsSubPlugin()) {
                return Unexpected(
                        makePluginError(std::format("{} unit '{}': loader '{}' does not support mixed sub-plugins",
                                                    name,
                                                    spec.id,
                                                    category),
                                        CommonErrorCode::Unsupported));
            }
            preparedLoadersById.emplace(spec.id, std::move(loader));
        }
    }

    if (outTouchesView != nullptr) {
        *outTouchesView = touchesView;
    }

    auto mixed = std::make_shared<ApiPlugin::MixedPlugin>(manifest, directory, /*unloadable*/ true);
    PluginAccess::setState(*mixed, ApiPlugin::PluginState::Loading);
    {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.emplace(name, mixed);
        mLoadOrder.emplace_back(name);
    }

    const auto rollback = [&](std::string const& reason, const CommonErrorCode code) -> Expected<void> {
        for (auto const& unit: std::views::reverse(PluginAccess::subPlugins(*mixed))) {
            if (unit && unit->state() == ApiPlugin::PluginState::Loaded) {
                (void) teardownUnit(unit, OwnerKeyOf(*unit), TeardownMode::BulkUnload);
            }
        }
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(name);
            std::erase(mLoadOrder, name);
            PluginAccess::setState(*mixed, ApiPlugin::PluginState::Failed);
        }
        notifyPluginUnloaded(name);
        return Unexpected(makePluginError(reason, code));
    };

    bool unloadable = true;
    for (auto const& spec: activeSpecs) {
        const auto ownerKey = MakeUnitOwnerKey(name, spec.id);
        if (spec.type == "native") {
            auto loaded = loadNativeUnit(MakeUnitManifest(manifest, spec), directory, ownerKey);
            if (!loaded) {
                return rollback(std::format("{} unit '{}' load failed: {}", name, spec.id, loaded.error().message),
                                CommonErrorCode::CallbackFailed);
            }
            PluginAccess::setState(*loaded.value(), ApiPlugin::PluginState::Loaded);
            unloadable = unloadable && loaded.value()->isUnloadable();
            PluginAccess::subPlugins(*mixed).push_back(loaded.value());
        } else if (spec.type == "js") {
            auto jsUnit = preparedJsById.at(spec.id);
            PluginAccess::setState(*jsUnit, ApiPlugin::PluginState::Loading);
            if (auto scheduled = mJs->enqueue(jsUnit); !scheduled) {
                return rollback(
                        std::format("{} unit '{}' failed to schedule: {}", name, spec.id, scheduled.error().message),
                        CommonErrorCode::OperationFailed);
            }
            if (auto loaded = mJs->loadPlugin(ownerKey); !loaded) {
                mJs->forget(ownerKey);
                PluginAccess::setState(*jsUnit, ApiPlugin::PluginState::Failed);
                return rollback(std::format("{} unit '{}' load failed: {}", name, spec.id, loaded.error().message),
                                CommonErrorCode::CallbackFailed);
            }
            PluginAccess::setState(*jsUnit, ApiPlugin::PluginState::Loaded);
            PluginAccess::subPlugins(*mixed).push_back(std::move(jsUnit));
        } else {
            auto        unitManifest = MakeUnitManifest(manifest, spec);
            auto        desc         = MakeUnitDescriptor(name, ownerKey, directory, unitManifest, spec);
            const auto& loader       = preparedLoadersById.at(spec.id);
            if (auto loaded = loader->loadUnit(desc); !loaded) {
                return rollback(std::format("{} unit '{}' load failed: {}", name, spec.id, loaded.error().message),
                                CommonErrorCode::CallbackFailed);
            }
            auto extUnit = std::make_shared<ApiPlugin::Plugin>(std::move(unitManifest), /*unloadable*/ true);
            Core::Plugin::SetOwnerKey(extUnit.get(), ownerKey);
            PluginAccess::setState(*extUnit, ApiPlugin::PluginState::Loaded);
            {
                std::lock_guard lock(mMutex);
                mExternalUnits.insert_or_assign(ownerKey, std::move(desc));
            }
            PluginAccess::subPlugins(*mixed).push_back(std::move(extUnit));
        }
    }

    {
        std::lock_guard lock(mMutex);
        PluginAccess::setUnloadable(*mixed, unloadable);
        PluginAccess::setState(*mixed, ApiPlugin::PluginState::Loaded);
        mManifests.insert_or_assign(name, ManifestEntry{mixed->manifest(), directory, std::move(subPlugins)});
        syncRendererNativeLibsLocked();
    }
    if (!silentLog) {
        LogInfo("Loaded " + PluginLabel(name, mixed->manifest().version));
    }
    return {};
}

auto PluginRuntime::reloadMixedPlugin(std::shared_ptr<ApiPlugin::MixedPlugin> const& plugin) -> Expected<void> {
    const std::string name(plugin->name());
    const auto        directory = plugin->directory();

    auto parsed = Resolver::LoadParsedManifest(directory);
    if (!parsed) {
        return Unexpected(
                makePluginError(name + " manifest error: " + parsed.error().message, CommonErrorCode::ParseFailed));
    }
    if (parsed->manifest.type != "mixed") {
        return Unexpected(makePluginError(name + " is no longer a mixed plugin; unload it and load it again",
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

    const auto activeSpecs = ActivePlatformUnits(parsed->subPlugins);
    if (activeSpecs.empty()) {
        return Unexpected(
                makePluginError(name + " has no sub-plugins supporting this platform", CommonErrorCode::Unsupported));
    }
    for (auto const& spec: activeSpecs) {
        if (spec.type == "native") {
            if (!spec.entry.empty()) {
                if (auto validEntry = ValidateNativeEntry(spec.entry, directory); !validEntry) {
                    return Unexpected(
                            makePluginError(std::format("{} unit '{}': {}", name, spec.id, validEntry.error().message),
                                            CommonErrorCode::NotFound));
                }
            }
            if (!Host::IsHeadless() && spec.rendererEntry) {
                if (auto validRenderer = ValidateNativeEntry(*spec.rendererEntry, directory); !validRenderer) {
                    return Unexpected(makePluginError(
                            std::format(
                                    "{} unit '{}': invalid rendererEntry path: {}", name, spec.id, *spec.rendererEntry),
                            CommonErrorCode::NotFound));
                }
            }
            if (spec.entry.empty() && (Host::IsHeadless() || !spec.rendererEntry)) {
                return Unexpected(
                        makePluginError(std::format("{} unit '{}': native unit has no loadable entry", name, spec.id),
                                        CommonErrorCode::Unsupported));
            }
        } else if (spec.type == "js") {
            if (!Platform::NodeEnvironment::isRunnable() || !mJs->isReady()) {
                return Unexpected(makePluginError(name + " cannot reload JS sub-plugin while JS runtime is not ready",
                                                  CommonErrorCode::Inactive));
            }
            if (auto built = MakeJsPlugin(MakeUnitManifest(parsed->manifest, spec), directory); !built) {
                return Unexpected(makePluginError(std::format("{} unit '{}': {}", name, spec.id, built.error().message),
                                                  CommonErrorCode::NotFound));
            }
        } else {
            const auto                               category = CategoryOf(spec.type);
            std::shared_ptr<ApiPlugin::PluginLoader> loader;
            {
                std::lock_guard lock(mMutex);
                loader = findLoaderLocked(category);
            }
            if (!loader) {
                return Unexpected(makePluginError(
                        std::format("{} unit '{}': no loader registered for type '{}'", name, spec.id, category),
                        CommonErrorCode::NotFound));
            }
            if (!loader->supportsSubPlugin()) {
                return Unexpected(
                        makePluginError(std::format("{} unit '{}': loader '{}' does not support mixed sub-plugins",
                                                    name,
                                                    spec.id,
                                                    category),
                                        CommonErrorCode::Unsupported));
            }
        }
    }

    const bool oldTouchesView = Resolver::PluginTouchesView(*plugin);

    if (auto torn = teardownPlugin(plugin, TeardownMode::HotUnload); !torn) {
        return Unexpected(torn.error());
    }

    bool newTouchesView = false;
    auto loaded = loadMixedPlugin(parsed->manifest, std::move(parsed->subPlugins), directory, true, &newTouchesView);
    if (!Host::IsHeadless() && (oldTouchesView || (loaded && newTouchesView)) &&
        Platform::NodeEnvironment::isRunnable() && mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }
    if (!loaded) {
        return Unexpected(
                makePluginError(name + " reload failed and the plugin stays unloaded: " + loaded.error().message,
                                CommonErrorCode::CallbackFailed));
    }
    LogInfo(name + " reloaded");
    return {};
}


} // namespace CloverNT::Core::Plugin
