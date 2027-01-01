#include <CloverNT/Core/Plugin/PluginRuntimeInternal.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>

namespace CloverNT::Core::Plugin {

namespace ApiPlugin = CloverNT::Plugin;
using namespace CloverNT::Core::Plugin::Internal;


auto PluginRuntime::teardownUnit(std::shared_ptr<ApiPlugin::Plugin> const& unit,
                                 const std::string_view                    ownerKey,
                                 const TeardownMode                        mode,
                                 bool* const                               outCommitted) -> Expected<void> {
    if (outCommitted != nullptr) {
        *outCommitted = false;
    }
    const bool        recoverable   = mode == TeardownMode::HotUnload;
    const bool        finalShutdown = mode == TeardownMode::RuntimeShutdown || mode == TeardownMode::ProcessExit;
    const std::string ownerStr(ownerKey);
    const auto        native = std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(unit);
    const auto        js     = std::dynamic_pointer_cast<ApiPlugin::JsPlugin>(unit);

    const bool nativeHasMain = native && native->hasMainEntry() && PluginAccess::library(*native).isLoaded();

    if (nativeHasMain && !finalShutdown &&
        RunsInModuleOf(reinterpret_cast<const void*>(PluginAccess::loadCallback(*native)))) {
        return Unexpected(makePluginError(ownerStr + " cannot be unloaded while the calling thread is running its code",
                                          CommonErrorCode::InvalidState));
    }

    std::shared_ptr<ApiPlugin::PluginLoader>       externalLoader;
    std::optional<ApiPlugin::PluginUnitDescriptor> unitDesc;
    const auto                                     category      = CategoryOf(unit->manifest().type);
    const bool                                     isExternalCat = !IsBuiltinCategory(category);
    if (!native && !js && isExternalCat) {
        std::lock_guard lock(mMutex);
        externalLoader = findLoaderLocked(category);
        if (const auto descIt = mExternalUnits.find(ownerStr); descIt != mExternalUnits.end()) {
            unitDesc = descIt->second;
        }
    }

    const auto previousState = unit->state();
    PluginAccess::setState(*unit, ApiPlugin::PluginState::Unloading);

    auto runtime = RequireHookRuntime();
    if (nativeHasMain && !runtime && recoverable) {
        std::lock_guard lock(mMutex);
        PluginAccess::setState(*unit, previousState);
        return Unexpected(runtime.error());
    }

    bool suspended = true;
    if (nativeHasMain && runtime) {
        if (auto result = runtime->get().suspendPluginResources(ownerStr); !result) {
            suspended = false;
            if (recoverable) {
                std::lock_guard lock(mMutex);
                PluginAccess::setState(*unit, previousState);
                return Unexpected(
                        makePluginError(ownerStr + " failed to suspend plugin resources: " + result.error().message));
            }
        }
    }

    bool        callbackOk = true;
    std::string callbackError;
    if (nativeHasMain) {
        if (native->hasUnloadHandler() && suspended) {
            try {
                CurrentPluginScope currentPlugin(native);
                callbackOk = GuardHardwareFault([&] { return native->invokeUnloadHandler(); });
            } catch (const std::exception& e) {
                callbackOk    = false;
                callbackError = ownerStr + " unload callback threw: " + e.what();
            } catch (...) {
                callbackOk = false;
            }
            if (!callbackOk && callbackError.empty()) {
                callbackError = ownerStr + " unload callback failed";
            }
        } else if (!suspended) {
            callbackOk    = false;
            callbackError = ownerStr + " unload callback skipped because resources could not be suspended";
        }
    } else if (native) {
        // Pure renderer-entry native plugin: no main-process unload handler.
        callbackOk = true;
    } else if (isExternalCat) {
        if (!externalLoader) {
            if (recoverable) {
                callbackOk    = false;
                callbackError = ownerStr + " unload failed: loader '" + std::string(category) + "' is not registered";
            }
        } else {
            if (auto result = unitDesc ? externalLoader->unloadUnit(*unitDesc) : externalLoader->unload(ownerStr);
                !result && result.error().code != static_cast<std::int32_t>(CommonErrorCode::Inactive)) {
                callbackOk    = false;
                callbackError = ownerStr + " unload failed: " + result.error().message;
            }
        }
    } else if (!Utils::System::IsProcessShuttingDown() && Platform::NodeEnvironment::isRunnable()) {
        if (auto result = mJs->unloadPlugin(ownerStr);
            !result && result.error().code != static_cast<std::int32_t>(CommonErrorCode::Inactive)) {
            callbackOk    = false;
            callbackError = ownerStr + " unload failed: " + result.error().message;
        }
    }

    if (!callbackOk && recoverable) {
        std::string resumeError;
        auto        restored = previousState;
        if (nativeHasMain && runtime && suspended) {
            if (auto resumed = runtime->get().resumePluginResources(ownerStr); !resumed) {
                resumeError = " and resource resume failed: " + resumed.error().message;
                restored    = ApiPlugin::PluginState::Failed;
            }
        }
        {
            std::lock_guard lock(mMutex);
            PluginAccess::setState(*unit, restored);
        }
        return Unexpected(makePluginError(
                (callbackError.empty() ? ownerStr + " unload callback failed" : callbackError) + resumeError,
                CommonErrorCode::CallbackFailed));
    }

    if (outCommitted != nullptr) {
        *outCommitted = true;
    }

    std::vector<std::string> errors;
    if (!callbackOk) {
        AppendError(errors,
                    callbackError.empty() ? ownerStr + " unload callback failed; forcing cleanup" : callbackError);
    }

    bool cleanupOk = callbackOk;
    if (nativeHasMain) {
        if (runtime) {
            if (auto cleared = runtime->get().clearPluginResources(ownerStr); !cleared) {
                AppendError(errors, ownerStr + " failed to clear plugin resources: " + cleared.error().message);
                cleanupOk = false;
            }
        } else {
            AppendError(errors, ownerStr + " resource runtime unavailable during unload: " + runtime.error().message);
            cleanupOk = false;
        }
    }
    if (auto* const jsHookRt = Subsystems::JsHookRuntime::Current(); jsHookRt != nullptr) {
        jsHookRt->clearPluginResources(ownerStr);
    }
    if (auto clearedCommands = Command::CommandRegistry::clearPlugin(ownerStr); !clearedCommands) {
        AppendError(errors, ownerStr + " failed to clear plugin commands: " + clearedCommands.error().message);
        cleanupOk = false;
    }
    if (auto clearedBridge = Bridge::Bridge::clearPlugin(ownerStr); !clearedBridge) {
        AppendError(errors, ownerStr + " failed to clear plugin bridge: " + clearedBridge.error().message);
        cleanupOk = false;
    }
    if (auto clearedEvents = Event::EventBus::clearPlugin(ownerStr); !clearedEvents) {
        AppendError(errors, ownerStr + " failed to clear plugin events: " + clearedEvents.error().message);
        cleanupOk = false;
    }
    if (auto idleCommands = Command::CommandRegistry::waitPluginIdle(ownerStr); !idleCommands) {
        AppendError(errors, ownerStr + " failed to wait for plugin command handlers: " + idleCommands.error().message);
        cleanupOk = false;
    }
    if (auto idleBridge = Bridge::Bridge::waitPluginIdle(ownerStr); !idleBridge) {
        AppendError(errors, ownerStr + " failed to wait for plugin bridge callbacks: " + idleBridge.error().message);
        cleanupOk = false;
    }
    if (auto idle = Event::EventBus::waitPluginIdle(ownerStr); !idle) {
        AppendError(errors, ownerStr + " failed to wait for plugin event listeners: " + idle.error().message);
        cleanupOk = false;
    }

    if (native) {
        if (nativeHasMain) {
            auto& lib      = PluginAccess::library(*native);
            auto& imageDir = PluginAccess::imageDirectory(*native);
            if (mode == TeardownMode::ProcessExit || (!cleanupOk && finalShutdown)) {
                DynamicLibraryAccess::releaseWithoutClose(lib);
            } else if (cleanupOk) {
                const auto* probe = reinterpret_cast<const void*>(PluginAccess::loadCallback(*native));
                if (auto* const probeMod = Utils::System::GetModuleHandleOf(probe); probeMod != nullptr && mJs) {
                    mJs->evictNativeModule(probeMod);
                }
                if (auto closed = lib.close(); !closed) {
                    AppendError(errors, ownerStr + " failed to free library: " + closed.error().message);
                } else if (Utils::System::GetModuleHandleOf(probe) != nullptr) {
                    AppendError(errors,
                                ownerStr +
                                        " library stays loaded after being freed; something else still references it");
                } else {
                    Platform::DiscardNativeImage(imageDir);
                    imageDir.clear();
                }
            } else {
                DynamicLibraryAccess::releaseWithoutClose(lib);
                AppendError(errors, ownerStr + " library close skipped because plugin cleanup was incomplete");
            }
        }
    } else if (isExternalCat) {
        std::lock_guard lock(mMutex);
        mExternalUnits.erase(ownerStr);
    } else {
        mJs->forget(ownerStr);
    }

    {
        std::lock_guard lock(mMutex);
        PluginAccess::setState(*unit,
                               errors.empty() ? ApiPlugin::PluginState::Unloaded : ApiPlugin::PluginState::Failed);
    }

    if (!errors.empty()) {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::OperationFailed,
                                    ownerStr + " unload cleanup failed: " + JoinErrors(errors)));
    }
    return {};
}

auto PluginRuntime::teardownPlugin(std::shared_ptr<ApiPlugin::Plugin> const& plugin, const TeardownMode mode)
        -> Expected<void> {
    if (const auto mixed = std::dynamic_pointer_cast<ApiPlugin::MixedPlugin>(plugin)) {
        return teardownMixedPlugin(mixed, mode);
    }

    const std::string name(plugin->name());
    const auto        native    = std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(plugin);
    bool              committed = false;
    auto              result    = teardownUnit(plugin, name, mode, &committed);
    if (!committed) {
        return result;
    }

    {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.erase(name);
        std::erase(mLoadOrder, name);
        syncRendererNativeLibsLocked();
    }
    if (native) {
        auto& rendererImgDir = PluginAccess::rendererImageDirectory(*native);
        Platform::DiscardRendererNativeImage(rendererImgDir);
        rendererImgDir.clear();
    }
    notifyPluginUnloaded(name);

    if (!result) {
        return result;
    }
    LogInfo(name + (native && mode == TeardownMode::ProcessExit ? " stopped" : " unloaded"));
    return {};
}

auto PluginRuntime::unloadPlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    auto guard                        = LifecycleGuard::acquire(
            *this, LifecycleOperation::Unloading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }

    if (externalLoader) {
        std::shared_ptr<ApiPlugin::Plugin> external;
        auto                               previousState = ApiPlugin::PluginState::Loaded;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoadedPlugins.find(pluginName);
            if (it == mLoadedPlugins.end()) {
                return Unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
            }
            if (pluginName == kCorePluginName || it->second->isBuiltin()) {
                return Unexpected(
                        makePluginError("CloverCore cannot be unloaded directly", CommonErrorCode::Unsupported));
            }
            previousState = it->second->state();
            if (previousState != ApiPlugin::PluginState::Loaded && previousState != ApiPlugin::PluginState::Failed) {
                return Unexpected(makePluginError(pluginName + " is not in a loaded or failed state",
                                                  CommonErrorCode::InvalidState));
            }
            for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
                if (otherName != pluginName && Resolver::ManifestDependsOn(otherPlugin->manifest(), pluginName)) {
                    return Unexpected(makePluginError(
                            std::format("{} cannot be unloaded because {} depends on it", pluginName, otherName),
                            CommonErrorCode::InvalidState));
                }
            }
            external = it->second;
            PluginAccess::setState(*external, ApiPlugin::PluginState::Unloading);
        }
        if (auto result = externalLoader->unload(pluginName); !result) {
            std::lock_guard lock(mMutex);
            PluginAccess::setState(*external, previousState);
            return Unexpected(result.error());
        }
        std::vector<std::string> errors;
        if (auto* const jsHookRt = Subsystems::JsHookRuntime::Current(); jsHookRt != nullptr) {
            jsHookRt->clearPluginResources(pluginName);
        }
        if (auto clearedCommands = Command::CommandRegistry::clearPlugin(pluginName); !clearedCommands) {
            AppendError(errors, pluginName + " failed to clear plugin commands: " + clearedCommands.error().message);
        }
        if (auto clearedBridge = Bridge::Bridge::clearPlugin(pluginName); !clearedBridge) {
            AppendError(errors, pluginName + " failed to clear plugin bridge: " + clearedBridge.error().message);
        }
        if (auto clearedEvents = Event::EventBus::clearPlugin(pluginName); !clearedEvents) {
            AppendError(errors, pluginName + " failed to clear plugin events: " + clearedEvents.error().message);
        }
        if (auto idleCommands = Command::CommandRegistry::waitPluginIdle(pluginName); !idleCommands) {
            AppendError(errors,
                        pluginName + " failed to wait for plugin command handlers: " + idleCommands.error().message);
        }
        if (auto idleBridge = Bridge::Bridge::waitPluginIdle(pluginName); !idleBridge) {
            AppendError(errors,
                        pluginName + " failed to wait for plugin bridge callbacks: " + idleBridge.error().message);
        }
        if (auto idle = Event::EventBus::waitPluginIdle(pluginName); !idle) {
            AppendError(errors, pluginName + " failed to wait for plugin event listeners: " + idle.error().message);
        }
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(pluginName);
            std::erase(mLoadOrder, pluginName);
            PluginAccess::setState(*external,
                                   errors.empty() ? ApiPlugin::PluginState::Unloaded : ApiPlugin::PluginState::Failed);
        }
        notifyPluginUnloaded(pluginName);
        if (!errors.empty()) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::OperationFailed,
                                        pluginName + " unload cleanup failed: " + JoinErrors(errors)));
        }
        LogInfo(pluginName + " unloaded");
        return {};
    }

    std::shared_ptr<ApiPlugin::Plugin> plugin;
    {
        std::lock_guard lock(mMutex);
        const auto      pluginIt = mLoadedPlugins.find(pluginName);
        if (pluginIt == mLoadedPlugins.end()) {
            return Unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
        }
        if (pluginName == kCorePluginName || pluginIt->second->isBuiltin()) {
            return Unexpected(makePluginError("CloverCore cannot be unloaded directly", CommonErrorCode::Unsupported));
        }
        const auto currentState = pluginIt->second->state();
        if (currentState != ApiPlugin::PluginState::Loaded && currentState != ApiPlugin::PluginState::Failed) {
            return Unexpected(
                    makePluginError(pluginName + " is not in a loaded or failed state", CommonErrorCode::InvalidState));
        }
        for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
            if (otherName == pluginName) {
                continue;
            }
            if (Resolver::ManifestDependsOn(otherPlugin->manifest(), pluginName)) {
                return Unexpected(makePluginError(
                        std::format("{} cannot be unloaded because {} depends on it", pluginName, otherName),
                        CommonErrorCode::InvalidState));
            }
        }

        const auto native = std::dynamic_pointer_cast<ApiPlugin::NativePlugin>(pluginIt->second);
        const auto js     = std::dynamic_pointer_cast<ApiPlugin::JsPlugin>(pluginIt->second);
        const auto mixed  = std::dynamic_pointer_cast<ApiPlugin::MixedPlugin>(pluginIt->second);
        if (native && !native->isUnloadable()) {
            return Unexpected(
                    makePluginError(pluginName + " does not support hot unload", CommonErrorCode::Unsupported));
        }
        if (mixed && !mixed->isUnloadable() && currentState != ApiPlugin::PluginState::Failed) {
            return Unexpected(
                    makePluginError(pluginName + " does not support hot unload", CommonErrorCode::Unsupported));
        }
        if (!native && !js && !mixed) {
            return Unexpected(
                    makePluginError(pluginName + " does not support hot unload", CommonErrorCode::Unsupported));
        }
        plugin = pluginIt->second;
    }

    const bool touchesView = Resolver::PluginTouchesView(*plugin);
    auto       result      = teardownPlugin(plugin, TeardownMode::HotUnload);
    if (!Host::IsHeadless() && touchesView && getPlugin(pluginName) == nullptr &&
        Platform::NodeEnvironment::isRunnable() && mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }
    return result;
}

auto PluginRuntime::unloadAll() -> Expected<void> {
    return unloadLoadedPlugins();
}

auto PluginRuntime::unloadLoadedPlugins() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::Unloading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }
    return unloadLoadedPluginsImpl(TeardownMode::BulkUnload);
}

auto PluginRuntime::unloadForProcessExit() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::ShuttingDown, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }
    return unloadLoadedPluginsImpl(TeardownMode::ProcessExit);
}

auto PluginRuntime::unloadLoadedPluginsImpl(const TeardownMode mode) -> Expected<void> {
    const bool               finalShutdown = mode == TeardownMode::RuntimeShutdown || mode == TeardownMode::ProcessExit;
    std::vector<std::string> order;
    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return {};
        }
        order = mLoadOrder;
    }

    std::vector<std::string> errors;
    bool                     anyFailed              = false;
    bool                     anyUnloadedTouchesView = false;
    for (auto& it: std::views::reverse(order)) {
        if (it == kCorePluginName) {
            continue;
        }
        std::shared_ptr<ApiPlugin::Plugin> plugin;
        {
            std::lock_guard lock(mMutex);
            const auto      pluginIt = mLoadedPlugins.find(it);
            if (pluginIt == mLoadedPlugins.end()) {
                continue;
            }
            plugin = pluginIt->second;
        }

        const bool touchesView = !finalShutdown && Resolver::PluginTouchesView(*plugin);
        if (auto torn = teardownPlugin(plugin, mode); !torn) {
            if (touchesView && getPlugin(it) == nullptr) {
                anyUnloadedTouchesView = true;
            }
            errors.emplace_back(torn.error().message);
            anyFailed = true;
            if (!finalShutdown) {
                break;
            }
        } else if (touchesView && getPlugin(it) == nullptr) {
            anyUnloadedTouchesView = true;
        }
    }

    if (!finalShutdown && anyUnloadedTouchesView && !Host::IsHeadless() && Platform::NodeEnvironment::isRunnable() &&
        mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }

    {
        std::lock_guard lock(mMutex);
        mConfiguredPluginsLoaded = false;
        mHasFailedUnload         = !finalShutdown && anyFailed;
    }

    if (!errors.empty()) {
        return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::OperationFailed, JoinErrors(errors)));
    }
    return {};
}

} // namespace CloverNT::Core::Plugin
