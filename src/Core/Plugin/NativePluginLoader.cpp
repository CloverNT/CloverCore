#include <CloverNT/Core/Plugin/PluginRuntimeInternal.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>

namespace CloverNT::Core::Plugin {

namespace ApiPlugin = CloverNT::Plugin;
using namespace CloverNT::Core::Plugin::Internal;

auto PluginRuntime::loadNativeUnit(ApiPlugin::Manifest          manifest,
                                   std::filesystem::path const& directory,
                                   const std::string_view       ownerKey)
        -> Expected<std::shared_ptr<ApiPlugin::NativePlugin>> {
    std::filesystem::path entryPath;
    if (!manifest.entry.empty()) {
        auto validatedEntry = ValidateNativeEntry(manifest.entry, directory);
        if (!validatedEntry) {
            return Unexpected(validatedEntry.error());
        }
        entryPath = std::move(validatedEntry.value());
    }

    std::optional<std::filesystem::path> rendererEntryPath;
    if (!Host::IsHeadless() && manifest.rendererEntry) {
        auto validatedRenderer = ValidateNativeEntry(*manifest.rendererEntry, directory);
        if (!validatedRenderer) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::NotFound,
                                        "invalid rendererEntry path: " + *manifest.rendererEntry));
        }
        std::error_code ec;
        auto            absRenderer = std::filesystem::weakly_canonical(*validatedRenderer, ec);
        rendererEntryPath = !ec && !absRenderer.empty() ? std::move(absRenderer) : std::move(*validatedRenderer);
    }

    if (entryPath.empty() && !rendererEntryPath) {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    Host::IsHeadless() ? CommonErrorCode::Unsupported : CommonErrorCode::NotFound,
                                    "native plugin has no loadable entry for the current runtime mode"));
    }

    const std::string name     = manifest.name;
    const std::string ownerStr = std::string(ownerKey);
    auto              plugin   = std::make_shared<ApiPlugin::NativePlugin>(std::move(manifest), directory, entryPath);
    if (ownerStr != name) {
        SetOwnerKey(plugin.get(), ownerStr);
    }
    PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loading);

    if (rendererEntryPath) {
        auto staged = Platform::StageRendererNativeImage(ownerStr, *rendererEntryPath, directory);
        if (!staged) {
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::OperationFailed,
                                        "failed to stage renderer library: " + staged.error().message));
        }
        PluginAccess::rendererEntryPath(*plugin)      = std::move(*rendererEntryPath);
        PluginAccess::rendererStagedPath(*plugin)     = std::move(staged->entryPath);
        PluginAccess::rendererImageDirectory(*plugin) = std::move(staged->imageDirectory);
        PluginAccess::rendererGeneration(*plugin)     = mNextRendererGeneration.fetch_add(1, std::memory_order_relaxed);
    }

    if (entryPath.empty()) {
        PluginAccess::setUnloadable(*plugin, true);
        return plugin;
    }

    const auto fail = [&](const std::string& reason, const CommonErrorCode code) -> std::unexpected<Error> {
        auto& lib      = PluginAccess::library(*plugin);
        auto& imageDir = PluginAccess::imageDirectory(*plugin);
        if (lib.isLoaded()) {
            const auto* probe = reinterpret_cast<const void*>(PluginAccess::loadCallback(*plugin));
            if (auto closed = lib.close(); !closed) {
                GetLogger().warn("{} failed to free library after load failure: {}", ownerStr, closed.error().message);
            } else if (probe != nullptr && Utils::System::GetModuleHandleOf(probe) != nullptr) {
                GetLogger().warn("{} library remains mapped after failed load; skipping image cleanup", ownerStr);
            } else {
                Platform::DiscardNativeImage(imageDir);
                imageDir.clear();
            }
        } else {
            Platform::DiscardNativeImage(imageDir);
            imageDir.clear();
        }
        auto& rendererImgDir = PluginAccess::rendererImageDirectory(*plugin);
        Platform::DiscardRendererNativeImage(rendererImgDir);
        rendererImgDir.clear();
        PluginAccess::rendererStagedPath(*plugin).reset();
        PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
        return Unexpected(MakeError(ErrorCategory::Plugin, code, reason));
    };

    auto image =
            Platform::LoadNativeImage(PluginAccess::library(*plugin), name, plugin->entryPath(), plugin->directory());
    if (!image) {
        return fail("failed to load library: " + image.error().message, CommonErrorCode::OperationFailed);
    }
    PluginAccess::imageDirectory(*plugin) = std::move(image.value());

#if !defined(CloverNT_HEADLESS_MODE)
    if (auto bound = Shim::BindModule(plugin->nativeHandle(), {.moduleLabel = ownerStr}); !bound) {
        return fail("failed to bind V8/Node imports: " + bound.error().message, CommonErrorCode::Unsupported);
    }
#endif

    auto loadCallback =
            PluginAccess::library(*plugin).getSymbol<ApiPlugin::NativePlugin::Callback>("clovernt_plugin_load");
    if (!loadCallback) {
        return fail("does not export clovernt_plugin_load: " + loadCallback.error().message, CommonErrorCode::NotFound);
    }
    PluginAccess::loadCallback(*plugin) = loadCallback.value();

    struct ScopedRegistrationWindow {
        ApiPlugin::NativePlugin& plugin;
        explicit ScopedRegistrationWindow(ApiPlugin::NativePlugin& p) noexcept : plugin(p) {
            PluginAccess::setRegistrationOpen(plugin, true);
        }
        ~ScopedRegistrationWindow() noexcept {
            PluginAccess::setRegistrationOpen(plugin, false);
        }
    };

    std::string failure;
    try {
        CurrentPluginScope             currentPlugin(plugin);
        const ScopedRegistrationWindow registrationWindow(*plugin);
        if (!GuardHardwareFault([&] { return PluginAccess::loadCallback(*plugin)(*plugin); })) {
            failure = "load callback failed";
        }
    } catch (const std::exception& e) {
        failure = std::string("load callback threw: ") + e.what();
    } catch (...) {
        failure = "load callback threw an unknown exception";
    }
    if (!failure.empty()) {
        std::vector<std::string> cleanupErrors;
        if (auto runtime = RequireHookRuntime()) {
            if (auto cleared = runtime->get().clearPluginResources(ownerStr); !cleared) {
                AppendError(cleanupErrors, "failed to clear plugin resources: " + cleared.error().message);
            }
        } else {
            AppendError(cleanupErrors, "resource runtime unavailable: " + runtime.error().message);
        }
        if (auto* const jsHookRt = Subsystems::JsHookRuntime::Current(); jsHookRt != nullptr) {
            jsHookRt->clearPluginResources(ownerStr);
        }
        if (auto clearedCommands = Command::CommandRegistry::clearPlugin(ownerStr); !clearedCommands) {
            AppendError(cleanupErrors, "failed to clear plugin commands: " + clearedCommands.error().message);
        }
        if (auto clearedBridge = Bridge::Bridge::clearPlugin(ownerStr); !clearedBridge) {
            AppendError(cleanupErrors, "failed to clear plugin bridge: " + clearedBridge.error().message);
        }
        if (auto clearedEvents = Event::EventBus::clearPlugin(ownerStr); !clearedEvents) {
            AppendError(cleanupErrors, "failed to clear plugin events: " + clearedEvents.error().message);
        }
        if (auto idleCommands = Command::CommandRegistry::waitPluginIdle(ownerStr); !idleCommands) {
            AppendError(cleanupErrors, "failed to wait for plugin command handlers: " + idleCommands.error().message);
        }
        if (auto idleBridge = Bridge::Bridge::waitPluginIdle(ownerStr); !idleBridge) {
            AppendError(cleanupErrors, "failed to wait for plugin bridge callbacks: " + idleBridge.error().message);
        }
        if (auto idle = Event::EventBus::waitPluginIdle(ownerStr); !idle) {
            AppendError(cleanupErrors, "failed to wait for plugin event listeners: " + idle.error().message);
        }
        if (!cleanupErrors.empty()) {
            DynamicLibraryAccess::releaseWithoutClose(PluginAccess::library(*plugin));
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
            const auto combined = failure + "; cleanup incomplete (" + JoinErrors(cleanupErrors) + ")";
            GetLogger().warn("{} library close skipped after failed load: {}", ownerStr, JoinErrors(cleanupErrors));
            return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::CallbackFailed, combined));
        }
        return fail(failure, CommonErrorCode::CallbackFailed);
    }

    PluginAccess::setUnloadable(*plugin, plugin->hasUnloadHandler());
    return plugin;
}

auto PluginRuntime::loadNativePlugin(ApiPlugin::Manifest manifest, std::filesystem::path const& directory)
        -> Expected<std::shared_ptr<ApiPlugin::NativePlugin>> {
    const std::string name = manifest.name;
    return loadNativeUnit(std::move(manifest), directory, name);
}

void PluginRuntime::commitNativePlugin(std::shared_ptr<ApiPlugin::NativePlugin> const& plugin) {
    std::lock_guard   lock(mMutex);
    const std::string name(plugin->name());
    PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loaded);
    mLoadedPlugins.insert_or_assign(name, plugin);
    mLoadOrder.emplace_back(name);
    mManifests.insert_or_assign(
            name, ManifestEntry{.manifest = plugin->manifest(), .directory = plugin->directory(), .subPlugins = {}});
    syncRendererNativeLibsLocked();
}


auto PluginRuntime::reloadNativePlugin(std::shared_ptr<ApiPlugin::NativePlugin> const& plugin) -> Expected<void> {
    const std::string name(plugin->name());
    const auto        directory = plugin->directory();

    auto manifest = Resolver::LoadManifest(directory);
    if (!manifest) {
        return Unexpected(
                makePluginError(name + " manifest error: " + manifest.error().message, CommonErrorCode::ParseFailed));
    }
    if (manifest->type != "native") {
        return Unexpected(makePluginError(name + " is no longer a native plugin; unload it and load it again",
                                          CommonErrorCode::Unsupported));
    }
    {
        std::lock_guard lock(mMutex);
        if (auto valid = ValidateHotManifest(*manifest, mLoadedPlugins, name); !valid) {
            return Unexpected(valid.error());
        }
    }

    if (auto torn = teardownPlugin(plugin, TeardownMode::HotUnload); !torn) {
        return Unexpected(torn.error());
    }
    auto loaded = loadNativePlugin(std::move(manifest.value()), directory);
    if (!loaded) {
        return Unexpected(
                makePluginError(name + " reload failed and the plugin stays unloaded: " + loaded.error().message,
                                CommonErrorCode::CallbackFailed));
    }
    commitNativePlugin(loaded.value());
    LogInfo(name + " reloaded");
    return {};
}


} // namespace CloverNT::Core::Plugin
