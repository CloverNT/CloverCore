#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Plugin/PluginRuntimeInternal.hpp>
#include <CloverNT/Core/Renderer/RendererNativeLibs.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>

namespace CloverNT::Core::Plugin {

namespace ApiPlugin = CloverNT::Plugin;
using namespace CloverNT::Core::Plugin::Internal;

PluginRuntime::PluginRuntime()
    : mJs(std::make_unique<JsHost::JsRuntime>(JsHost::JsRuntime::Callbacks{
              .onLoadStarting = [this] { mReporter.ensureHeader(); },
              .onPluginResult = [this](const std::string_view name,
                                       const bool             ok,
                                       const std::string_view error) { onJsPluginResult(name, ok, error); },
              .onPluginsDone  = [this] { onJsPluginsDone(); },
      })) {}

PluginRuntime::~PluginRuntime() = default;

void PluginRuntime::syncRendererNativeLibsLocked() const {
    if (Host::IsHeadless()) {
        return;
    }

    const auto                       envInfo = Host::GetEnvironment(::CloverNT::Utils::PathToUtf8(mCoreDirectory));
    Renderer::RendererNativeManifest manifest{};
    manifest.host = Renderer::RendererHostSnapshot{
            .mainPid    = BridgeIpc::CurrentProcessId(),
            .mode       = envInfo.mode,
            .platform   = envInfo.platform,
            .arch       = envInfo.arch,
            .qqVersion  = envInfo.qqVersion,
            .buildId    = envInfo.buildId,
            .appId      = envInfo.appId,
            .qua        = envInfo.qua,
            .coreDir    = envInfo.coreDir,
            .pluginsDir = envInfo.pluginsDir,
            .configDir  = envInfo.configDir,
            .dataDir    = envInfo.dataDir,
            .logsDir    = envInfo.logsDir,
            .appDir     = envInfo.appDir,
    };

    auto optionsToStage = [](const std::optional<ApiPlugin::RendererOptions>& opts) noexcept {
        return (opts && opts->loadStage == "early") ? Renderer::RendererLoadStage::Early
                                                    : Renderer::RendererLoadStage::Ready;
    };
    auto optionsToFlags = [](const std::optional<ApiPlugin::RendererOptions>& opts) noexcept -> std::uint32_t {
        return (!opts || opts->bindShim) ? Renderer::kRendererPluginFlagBindShim : 0u;
    };

    auto appendFromManifest = [&](const std::string&                               name,
                                  const std::string&                               ownerKey,
                                  const std::optional<ApiPlugin::Version>&         version,
                                  const std::string&                               rel,
                                  const std::filesystem::path&                     dir,
                                  const std::optional<ApiPlugin::RendererOptions>& opts) {
        std::error_code ec;
        const auto      absDir = std::filesystem::absolute(dir, ec).lexically_normal();
        if (ec) {
            return;
        }
        if (auto validated = ValidateNativeEntry(rel, absDir); validated) {
            auto canonical = std::filesystem::weakly_canonical(*validated, ec);
            auto entry     = !ec && !canonical.empty() ? std::move(canonical) : std::move(*validated);
            manifest.plugins.push_back(Renderer::RendererPluginRecord{
                    .name       = name,
                    .ownerKey   = ownerKey,
                    .version    = version ? version->toString() : std::string{},
                    .entryPath  = entry,
                    .stagedPath = entry,
                    .pluginDir  = absDir,
                    .loadStage  = optionsToStage(opts),
                    .flags      = optionsToFlags(opts),
                    .generation = 1u,
            });
        }
    };

    auto appendFromNative = [&](ApiPlugin::NativePlugin const& native) {
        if (!native.rendererEntryPath()) {
            return;
        }
        const auto& m      = native.manifest();
        const auto& staged = native.rendererStagedPath() ? *native.rendererStagedPath() : *native.rendererEntryPath();
        manifest.plugins.push_back(Renderer::RendererPluginRecord{
                .name       = std::string(native.name()),
                .ownerKey   = OwnerKeyOf(native),
                .version    = m.version ? m.version->toString() : std::string{},
                .entryPath  = *native.rendererEntryPath(),
                .stagedPath = staged,
                .pluginDir  = native.directory(),
                .loadStage  = optionsToStage(m.rendererOptions),
                .flags      = optionsToFlags(m.rendererOptions),
                .generation = native.rendererGeneration() != 0 ? native.rendererGeneration() : 1u,
        });
    };

    if (!mConfiguredPluginsLoaded) {
        auto [selected, _] = Resolver::ResolveLoadSet(mManifests);
        if (const auto order = Resolver::SortLoadOrder(mManifests, selected); order) {
            for (const auto& name: *order) {
                if (name == kCorePluginName) {
                    continue;
                }
                const auto it = mManifests.find(name);
                if (it == mManifests.end() || Resolver::IsPluginDirectoryDisabled(it->second.directory)) {
                    continue;
                }
                if (const auto& [m, directory, subPlugins] = it->second; m.type == "native" && m.rendererEntry) {
                    appendFromManifest(m.name, m.name, m.version, *m.rendererEntry, directory, m.rendererOptions);
                } else if (m.type == "mixed") {
                    for (const auto& spec: ActivePlatformUnits(subPlugins)) {
                        if (spec.type == "native" && spec.rendererEntry) {
                            appendFromManifest(m.name,
                                               MakeUnitOwnerKey(m.name, spec.id),
                                               m.version,
                                               *spec.rendererEntry,
                                               directory,
                                               spec.rendererOptions);
                        }
                    }
                }
            }
        }
    } else {
        for (const auto& name: mLoadOrder) {
            const auto it = mLoadedPlugins.find(name);
            if (it == mLoadedPlugins.end() || !it->second) {
                continue;
            }
            if (const auto st = it->second->state();
                st != ApiPlugin::PluginState::Loaded && st != ApiPlugin::PluginState::Loading) {
                continue;
            }
            if (const auto* native = dynamic_cast<ApiPlugin::NativePlugin const*>(it->second.get())) {
                appendFromNative(*native);
            } else if (const auto* mixed = dynamic_cast<ApiPlugin::MixedPlugin const*>(it->second.get())) {
                for (const auto& unit: mixed->subPlugins()) {
                    if (!unit) {
                        continue;
                    }
                    if (const auto ust = unit->state();
                        ust != ApiPlugin::PluginState::Loaded && ust != ApiPlugin::PluginState::Loading) {
                        continue;
                    }
                    if (const auto* nativeUnit = dynamic_cast<ApiPlugin::NativePlugin const*>(unit.get())) {
                        appendFromNative(*nativeUnit);
                    }
                }
            }
        }
    }

    const auto gen = Renderer::PublishRendererNativeManifest(manifest);
    if (auto bridgeRt = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>()) {
        bridgeRt->broadcastRendererPluginSync(gen);
    }
}

void PluginRuntime::syncRendererNativeLibs() const {
    std::lock_guard lock(mMutex);
    syncRendererNativeLibsLocked();
}

void PluginRuntime::notifyPluginUnloaded(const std::string_view logicalPluginName) {
    if (logicalPluginName.empty()) {
        return;
    }
    if (mJs) {
        mJs->onPluginUnloaded(logicalPluginName);
    }
    (void) CloverNT::Storage::PluginStorage::closeForPlugin(logicalPluginName);
    CloverNT::Storage::RawPluginConfig::evictForPlugin(logicalPluginName);
}


void PluginRuntime::onJsPluginResult(const std::string_view name, const bool ok, const std::string_view error) {
    std::string mixedParent;
    {
        std::lock_guard lock(mMutex);
        if (const auto unitIt = mPendingMixedJsUnits.find(name); unitIt != mPendingMixedJsUnits.end()) {
            mixedParent = unitIt->second;
            mPendingMixedJsUnits.erase(unitIt);
            if (const auto bootIt = mPendingMixed.find(mixedParent); bootIt != mPendingMixed.end()) {
                for (auto const& unit: PluginAccess::subPlugins(*bootIt->second.mixed)) {
                    if (unit && OwnerKeyOf(*unit) == name) {
                        PluginAccess::setState(*unit,
                                               ok ? ApiPlugin::PluginState::Loaded : ApiPlugin::PluginState::Failed);
                        break;
                    }
                }
                if (bootIt->second.remainingJsUnits > 0) {
                    --bootIt->second.remainingJsUnits;
                }
                if (!ok) {
                    bootIt->second.failed = true;
                    if (bootIt->second.failureReason.empty()) {
                        bootIt->second.failureReason = std::format("unit '{}' failed: {}", name, error);
                    }
                }
            }
        }
    }
    if (!mixedParent.empty()) {
        if (!ok) {
            mJs->forget(name);
        }
        settlePendingMixedBoot(mixedParent);
        return;
    }

    if (const auto plugin = getPlugin(name)) {
        if (ok) {
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loaded);
            mReporter.recordLoaded(PluginLabel(name, plugin->manifest().version));
            return;
        }
        PluginAccess::setState(*plugin, ApiPlugin::PluginState::Failed);
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(std::string(name));
            std::erase(mLoadOrder, std::string(name));
        }
        mJs->forget(name);
        notifyPluginUnloaded(name);
    }
    if (ok) {
        mReporter.recordLoaded(name);
    } else {
        mReporter.recordFailed(name, error);
    }
}

void PluginRuntime::onJsPluginsDone() {
    {
        std::lock_guard lock(mMutex);
        mJsPending = 0;
    }
    drainPendingExternal();
    mReporter.finish();
}

auto PluginRuntime::makePluginError(std::string message, const CommonErrorCode code) -> Error {
    LogError(message);
    return MakeError(ErrorCategory::Plugin, code, message);
}

auto PluginRuntime::lifecycleOperationName(const LifecycleOperation operation) noexcept -> std::string_view {
    switch (operation) {
    case LifecycleOperation::None:
        return "None";
    case LifecycleOperation::Loading:
        return "Loading";
    case LifecycleOperation::Unloading:
        return "Unloading";
    case LifecycleOperation::ShuttingDown:
        return "ShuttingDown";
    }
    return "Unknown";
}


PluginRuntime::LifecycleGuard::LifecycleGuard(LifecycleGuard&& other) noexcept
    : mRuntime(std::exchange(other.mRuntime, nullptr)) {}

auto PluginRuntime::LifecycleGuard::operator=(LifecycleGuard&& other) noexcept -> LifecycleGuard& {
    if (this != &other) {
        release();
        mRuntime = std::exchange(other.mRuntime, nullptr);
    }
    return *this;
}

PluginRuntime::LifecycleGuard::~LifecycleGuard() {
    release();
}

auto PluginRuntime::LifecycleGuard::acquire(PluginRuntime&           runtime,
                                            const LifecycleOperation operation,
                                            const std::string_view   busyMessage) -> Expected<LifecycleGuard> {
    std::lock_guard lock(runtime.mMutex);
    if (runtime.mLifecycleOperation != LifecycleOperation::None) {
        std::string message{busyMessage};
        message += ": ";
        message += lifecycleOperationName(runtime.mLifecycleOperation);
        return Unexpected(makePluginError(std::move(message), CommonErrorCode::InvalidState));
    }
    runtime.mLifecycleOperation = operation;
    return LifecycleGuard(runtime);
}

void PluginRuntime::LifecycleGuard::release() noexcept {
    if (mRuntime == nullptr) {
        return;
    }
    std::lock_guard lock(mRuntime->mMutex);
    mRuntime->mLifecycleOperation = LifecycleOperation::None;
    mRuntime                      = nullptr;
}

auto PluginRuntime::onLoad() -> Expected<void> {
    return initializeState();
}

auto PluginRuntime::onUnload() -> Expected<void> {
    return clearState();
}

auto PluginRuntime::onEnable() -> Expected<void> {
    if (!Host::IsHeadless() && mRendererConfigRpcId == 0) {
        const Reflect::ScopedOwnerPlugin coreOwner{"CloverCore"};
        if (auto h = Bridge::Bridge::handle(
                    "renderer.getPluginConfig",
                    [](const std::string& pluginName) -> Expected<Reflect::BridgeValue> {
                        if (pluginName.empty()) {
                            return Unexpected(MakeError(
                                    ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "pluginName is empty"));
                        }
                        const auto cfg = CloverNT::Storage::RawPluginConfig::forPlugin(pluginName);
                        if (!cfg) {
                            return Reflect::BridgeValue{Reflect::BridgeValue::Object{}};
                        }
                        (void) cfg->reload();
                        return cfg->getAll();
                    },
                    Bridge::HandleOptions{
                            .visibility = Bridge::Visibility::Public,
                            .exposure   = Bridge::Exposure::Renderer,
                            .overwrite  = true,
                    });
            h) {
            mRendererConfigRpcId = h->release();
        }
    }
    if (Platform::EnvironmentContext environment; Platform::NodeEnvironment::current(environment)) {
        mJs->attach(environment);
    }
    return loadConfiguredPlugins();
}

auto PluginRuntime::onDisable() -> Expected<void> {
    if (mRendererConfigRpcId != 0) {
        (void) Bridge::Bridge::unhandle(std::exchange(mRendererConfigRpcId, 0u));
    }
    const bool shuttingDown = Utils::System::IsProcessShuttingDown();
    auto       result       = shuttingDown ? unloadForProcessExit() : unloadLoadedPlugins();
    mJs->detach();
    if (shuttingDown) {
        return {};
    }
    return result;
}

void PluginRuntime::attachJsEnvironment(const Platform::EnvironmentContext& environment) {
    mJs->attach(environment);
}

void PluginRuntime::detachJsEnvironment() {
    mJs->detach();
}

void PluginRuntime::driveQueuedJsPlugins() {
    mJs->driveQueuedPlugins();
}

auto PluginRuntime::getPlugin(const std::string_view name) const -> std::shared_ptr<ApiPlugin::Plugin> {
    std::lock_guard lock(mMutex);
    const auto      it = mLoadedPlugins.find(name);
    return it == mLoadedPlugins.end() ? nullptr : it->second;
}

auto PluginRuntime::currentPlugin() -> std::shared_ptr<ApiPlugin::Plugin> {
    return CurrentPluginTls().lock();
}

auto PluginRuntime::plugins() const -> std::vector<std::shared_ptr<ApiPlugin::Plugin>> {
    std::lock_guard                                 lock(mMutex);
    std::vector<std::shared_ptr<ApiPlugin::Plugin>> result;
    result.reserve(mLoadedPlugins.size());
    for (const auto& plugin: mLoadedPlugins | std::views::values) {
        if (plugin && plugin->state() == ApiPlugin::PluginState::Loaded) {
            result.emplace_back(plugin);
        }
    }
    return result;
}

auto PluginRuntime::loadedPluginManifests() const -> std::vector<ApiPlugin::Manifest> {
    std::lock_guard                  lock(mMutex);
    std::vector<ApiPlugin::Manifest> result;
    result.reserve(mLoadedPlugins.size());
    for (const auto& plugin: mLoadedPlugins | std::views::values) {
        if (!plugin) {
            continue;
        }
        if (const auto st = plugin->state();
            st == ApiPlugin::PluginState::Loaded || st == ApiPlugin::PluginState::Loading) {
            result.push_back(plugin->manifest());
        }
    }
    return result;
}

auto PluginRuntime::registerLoader(std::shared_ptr<ApiPlugin::PluginLoader> loader) -> Expected<void> {
    if (!loader) {
        return Unexpected(makePluginError("loader is null", CommonErrorCode::InvalidArgument));
    }
    const auto id = std::string(loader->id());
    if (id.empty() || IsReservedLoaderId(id) || id.contains(':') || id.contains(ApiPlugin::Detail::kSubUnitSeparator)) {
        return Unexpected(makePluginError("invalid loader id: '" + id + "'", CommonErrorCode::InvalidArgument));
    }
    {
        std::lock_guard lock(mMutex);
        for (auto const& existing: mLoaders) {
            if (existing && existing->id() == id) {
                return Unexpected(makePluginError("loader already registered: " + id, CommonErrorCode::AlreadyExists));
            }
        }
        mLoaders.emplace_back(std::move(loader));
    }
    LogInfo("registered plugin loader '" + id + "'");
    return {};
}

auto PluginRuntime::unregisterLoader(const std::string_view id) -> Expected<void> {
    {
        std::lock_guard lock(mMutex);
        const auto      before = mLoaders.size();
        std::erase_if(mLoaders, [&](auto const& loader) { return loader && loader->id() == id; });
        if (mLoaders.size() == before) {
            return Unexpected(makePluginError("loader not registered: " + std::string(id), CommonErrorCode::NotFound));
        }
    }
    LogInfo("unregistered plugin loader '" + std::string(id) + "'");
    return {};
}

auto PluginRuntime::findLoaderLocked(const std::string_view id) const -> std::shared_ptr<ApiPlugin::PluginLoader> {
    for (auto const& loader: mLoaders) {
        if (loader && loader->id() == id) {
            return loader;
        }
    }
    return nullptr;
}

auto PluginRuntime::resolveRoute(const std::string_view name) const
        -> std::pair<std::shared_ptr<ApiPlugin::PluginLoader>, std::string> {
    const auto [prefix, bare] = SplitNamespace(name);

    std::lock_guard lock(mMutex);

    const bool  prefixKnown = !prefix.empty() && (IsBuiltinCategory(prefix) || findLoaderLocked(prefix) != nullptr);
    std::string pluginName  = prefixKnown ? std::string(bare) : std::string(name);

    std::string category;
    if (const auto it = mManifests.find(pluginName); it != mManifests.end()) {
        category = std::string(CategoryOf(it->second.manifest.type));
    } else if (const auto lit = mLoadedPlugins.find(pluginName); lit != mLoadedPlugins.end()) {
        category = std::string(CategoryOf(lit->second->manifest().type));
    } else if (prefixKnown) {
        category = std::string(prefix); // unknown plugin: trust the explicit prefix
    }

    if (category.empty() || IsBuiltinCategory(category)) {
        return {nullptr, std::move(pluginName)};
    }
    return {findLoaderLocked(category), std::move(pluginName)};
}


auto PluginRuntime::initializeState() -> Expected<void> {
    std::lock_guard lock(mMutex);
    if (mInitialized) {
        return {};
    }

    mLoadedPlugins.clear();
    mManifests.clear();
    mLoadOrder.clear();
    mPendingExternal.clear();
    mPendingMixed.clear();
    mPendingMixedJsUnits.clear();
    mExternalUnits.clear();
    mConfiguredPluginsLoaded = false;
    mHasFailedUnload         = false;

    auto* const module = Utils::System::GetCurrentModuleHandle();
    mCoreDirectory     = CloverNT::Utils::System::GetModuleDirectory(module);
    mPluginsDirectory  = std::filesystem::path(CloverPluginsDirectory());

    auto coreManifest = Resolver::MakeCoreManifest();
    auto corePlugin   = std::make_shared<ApiPlugin::Plugin>(coreManifest, false, true);
    PluginAccess::setState(*corePlugin, ApiPlugin::PluginState::Loaded);
    mLoadedPlugins.emplace(coreManifest.name, corePlugin);
    mLoadOrder.emplace_back(coreManifest.name);
    mManifests.emplace(coreManifest.name,
                       ManifestEntry{.manifest = coreManifest, .directory = mCoreDirectory, .subPlugins = {}});

    std::error_code ec;
    if (!std::filesystem::exists(mPluginsDirectory, ec)) {
        if (ec) {
            return Unexpected(makePluginError("failed to access plugins directory: " + ec.message(),
                                              CommonErrorCode::OperationFailed));
        }

        mInitialized = true;
        LogInfo("plugins directory does not exist: " + mPluginsDirectory.string());
        return {};
    }

    std::filesystem::directory_iterator iterator(mPluginsDirectory, ec);
    if (ec) {
        return Unexpected(makePluginError("failed to enumerate plugins directory: " + ec.message(),
                                          CommonErrorCode::OperationFailed));
    }

    for (auto const& entry: iterator) {
        if (std::error_code entryEc; !entry.is_directory(entryEc) || entryEc) {
            continue;
        }

        auto parsed = Resolver::LoadParsedManifest(entry.path());
        if (!parsed) {
            LogError(entry.path().string() + ": " + parsed.error().message);
            continue;
        }
        auto manifestValue = std::move(parsed->manifest);
        if (manifestValue.type == "raw") {
            continue;
        }
        auto manifestName = manifestValue.name;
        if (mManifests.contains(manifestName)) {
            LogError("duplicate plugin name: " + manifestName);
            continue;
        }
        mManifests.emplace(std::move(manifestName),
                           ManifestEntry{std::move(manifestValue), entry.path(), std::move(parsed->subPlugins)});
    }

    mInitialized = true;
    syncRendererNativeLibsLocked();
    return {};
}

auto PluginRuntime::loadConfiguredPlugins() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::Loading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }

    bool needsInitialize = false;
    {
        std::lock_guard lock(mMutex);
        needsInitialize = !mInitialized;
    }
    if (needsInitialize) {
        if (auto result = initializeState(); !result) {
            return result;
        }
    }

    Resolver::ManifestMap manifests;
    {
        std::lock_guard lock(mMutex);
        if (mHasFailedUnload) {
            return Unexpected(makePluginError(
                    "Plugin runtime has failed unload residue; shutdown or reinitialize before enabling plugins",
                    CommonErrorCode::InvalidState));
        }
        if (mConfiguredPluginsLoaded) {
            return {};
        }
        manifests = mManifests;
        mLoadOrder.clear();
        mLoadOrder.emplace_back(kCorePluginName);
        mPendingExternal.clear();
        mPendingMixed.clear();
        mPendingMixedJsUnits.clear();
        mExternalUnits.clear();
        mJsPending = 0;
    }

    mReporter.reset();

    auto [selected, log] = Resolver::ResolveLoadSet(manifests);
    if (!log.empty()) {
        LogError(log);
    }

    auto order = Resolver::SortLoadOrder(manifests, selected);
    if (!order) {
        return Unexpected(makePluginError(order.error().message, CommonErrorCode::InvalidState));
    }

    for (auto const& name: order.value()) {
        if (name != kCorePluginName) {
            mReporter.ensureHeader();
            break;
        }
    }

    std::set<std::string, std::less<>> failed;
    for (auto const& name: order.value()) {
        if (name == kCorePluginName) {
            continue;
        }
        auto const& entry    = manifests.at(name);
        auto        manifest = entry.manifest;
        if (Resolver::IsPluginDirectoryDisabled(entry.directory)) {
            continue;
        }

        if (manifest.type == "raw") {
            continue;
        }

        const auto activeSpecs =
                manifest.type == "mixed" ? ActivePlatformUnits(entry.subPlugins) : std::vector<SubPluginSpec>{};
        const bool requiresSyncDeps = manifest.type == "native" ||
                                      (manifest.type == "mixed" && std::ranges::any_of(activeSpecs, [](auto const& s) {
                                           return s.type == "native";
                                       }));

        bool dependencyFailed = false;
        {
            std::lock_guard lock(mMutex);
            for (const auto& dependency: manifest.dependencies | std::views::keys) {
                if (const auto depIt = mLoadedPlugins.find(dependency);
                    failed.contains(dependency) || depIt == mLoadedPlugins.end() || !depIt->second ||
                    (requiresSyncDeps && depIt->second->state() != ApiPlugin::PluginState::Loaded)) {
                    dependencyFailed = true;
                    break;
                }
            }
        }
        if (dependencyFailed) {
            failed.emplace(name);
            mReporter.recordFailed(name, "a dependency failed to load");
            continue;
        }

        std::error_code ec;
        auto            pluginDirectory = std::filesystem::absolute(entry.directory, ec).lexically_normal();
        if (ec) {
            failed.emplace(name);
            mReporter.recordFailed(name, "invalid directory: " + ec.message());
            continue;
        }

        if (manifest.type == "mixed") {
            if (activeSpecs.empty()) {
                continue;
            }

            struct PreparedJsUnit {
                std::string                          ownerKey;
                std::shared_ptr<ApiPlugin::JsPlugin> plugin;
            };
            std::map<std::string, std::shared_ptr<ApiPlugin::JsPlugin>, std::less<>> preparedJsById;
            std::string                                                              prepError;
            for (auto const& spec: activeSpecs) {
                if (spec.type == "native") {
                    if (!spec.entry.empty()) {
                        if (auto validEntry = ValidateNativeEntry(spec.entry, pluginDirectory); !validEntry) {
                            prepError = std::format("unit '{}': {}", spec.id, validEntry.error().message);
                            break;
                        }
                    }
                    if (!Host::IsHeadless() && spec.rendererEntry) {
                        if (auto validRenderer = ValidateNativeEntry(*spec.rendererEntry, pluginDirectory);
                            !validRenderer) {
                            prepError = std::format(
                                    "unit '{}': invalid rendererEntry path: {}", spec.id, *spec.rendererEntry);
                            break;
                        }
                    }
                    if (spec.entry.empty() && (Host::IsHeadless() || !spec.rendererEntry)) {
                        prepError = std::format("unit '{}': native unit has no loadable entry", spec.id);
                        break;
                    }
                } else if (spec.type == "js") {
                    auto built = MakeJsPlugin(MakeUnitManifest(manifest, spec), pluginDirectory);
                    if (!built) {
                        prepError = std::format("unit '{}': {}", spec.id, built.error().message);
                        break;
                    }
                    const auto ownerKey = MakeUnitOwnerKey(name, spec.id);
                    SetOwnerKey(built.value().get(), ownerKey);
                    preparedJsById.emplace(spec.id, std::move(built.value()));
                }
            }
            if (!prepError.empty()) {
                failed.emplace(name);
                mReporter.recordFailed(name, prepError);
                continue;
            }

            auto mixed = std::make_shared<ApiPlugin::MixedPlugin>(manifest, pluginDirectory, /*unloadable*/ true);
            PluginAccess::setState(*mixed, ApiPlugin::PluginState::Loading);

            bool        unloadable      = true;
            std::string unitLoadFailure = {};
            for (auto const& spec: activeSpecs) {
                if (spec.type != "native") {
                    continue;
                }
                const auto ownerKey = MakeUnitOwnerKey(name, spec.id);
                auto       loaded   = loadNativeUnit(MakeUnitManifest(manifest, spec), pluginDirectory, ownerKey);
                if (!loaded) {
                    unitLoadFailure = std::format("unit '{}': {}", spec.id, loaded.error().message);
                    break;
                }
                PluginAccess::setState(*loaded.value(), ApiPlugin::PluginState::Loaded);
                unloadable = unloadable && loaded.value()->isUnloadable();
                PluginAccess::subPlugins(*mixed).push_back(loaded.value());
            }
            if (!unitLoadFailure.empty()) {
                for (auto const& unit: std::views::reverse(PluginAccess::subPlugins(*mixed))) {
                    if (unit && unit->state() == ApiPlugin::PluginState::Loaded) {
                        (void) teardownUnit(unit, OwnerKeyOf(*unit), TeardownMode::BulkUnload);
                    }
                }
                PluginAccess::setState(*mixed, ApiPlugin::PluginState::Failed);
                failed.emplace(name);
                mReporter.recordFailed(name, unitLoadFailure);
                continue;
            }

            std::map<std::string, ApiPlugin::PluginPtr, std::less<>> loadedNativeByKey;
            for (auto const& unit: PluginAccess::subPlugins(*mixed)) {
                loadedNativeByKey.emplace(OwnerKeyOf(*unit), unit);
            }
            PluginAccess::subPlugins(*mixed).clear();

            std::vector<PreparedJsUnit>  jsToSchedule;
            std::vector<PendingExternal> extToQueue;
            for (auto const& spec: activeSpecs) {
                const auto ownerKey = MakeUnitOwnerKey(name, spec.id);
                if (spec.type == "native") {
                    PluginAccess::subPlugins(*mixed).push_back(loadedNativeByKey.at(ownerKey));
                } else if (spec.type == "js") {
                    auto jsUnit = preparedJsById.at(spec.id);
                    PluginAccess::setState(*jsUnit, ApiPlugin::PluginState::Loading);
                    PluginAccess::subPlugins(*mixed).push_back(jsUnit);
                    jsToSchedule.push_back(PreparedJsUnit{ownerKey, std::move(jsUnit)});
                } else {
                    auto unitManifest = MakeUnitManifest(manifest, spec);
                    auto extUnit      = std::make_shared<ApiPlugin::Plugin>(unitManifest, /*unloadable*/ true);
                    SetOwnerKey(extUnit.get(), ownerKey);
                    PluginAccess::setState(*extUnit, ApiPlugin::PluginState::Loading);
                    PluginAccess::subPlugins(*mixed).push_back(extUnit);
                    extToQueue.push_back(PendingExternal{
                            .name       = name,
                            .loaderId   = std::string(CategoryOf(spec.type)),
                            .directory  = pluginDirectory,
                            .unit       = MakeUnitDescriptor(name, ownerKey, pluginDirectory, unitManifest, spec),
                            .unitPlugin = std::move(extUnit),
                    });
                }
            }

            if (jsToSchedule.empty() && extToQueue.empty()) {
                PluginAccess::setUnloadable(*mixed, unloadable);
                PluginAccess::setState(*mixed, ApiPlugin::PluginState::Loaded);
                {
                    std::lock_guard lock(mMutex);
                    mLoadedPlugins.emplace(name, mixed);
                    mLoadOrder.emplace_back(name);
                }
                mReporter.recordLoaded(PluginLabel(name, mixed->manifest().version));
                continue;
            }

            {
                std::lock_guard lock(mMutex);
                mLoadedPlugins.emplace(name, mixed);
                mLoadOrder.emplace_back(name);
                mPendingMixed.emplace(name,
                                      PendingMixedBoot{
                                              .mixed                  = mixed,
                                              .remainingJsUnits       = jsToSchedule.size(),
                                              .remainingExternalUnits = extToQueue.size(),
                                              .unloadable             = unloadable,
                                      });
                for (auto const& item: jsToSchedule) {
                    mPendingMixedJsUnits.emplace(item.ownerKey, name);
                }
                for (auto& extItem: extToQueue) {
                    mPendingExternal.push_back(std::move(extItem));
                }
            }

            std::string scheduleError;
            std::size_t scheduledCount = 0;
            for (const auto& [ownerKey, plugin]: jsToSchedule) {
                if (auto scheduled = mJs->enqueue(plugin); scheduled) {
                    std::lock_guard lock(mMutex);
                    ++mJsPending;
                    ++scheduledCount;
                } else {
                    scheduleError =
                            std::format("unit '{}' failed to schedule: {}", ownerKey, scheduled.error().message);
                    break;
                }
            }
            if (!scheduleError.empty()) {
                for (std::size_t i = 0; i < scheduledCount; ++i) {
                    mJs->forget(jsToSchedule[i].ownerKey);
                }
                {
                    std::lock_guard lock(mMutex);
                    mJsPending -= static_cast<int>(scheduledCount);
                    std::erase_if(mPendingMixedJsUnits, [&](auto const& pair) { return pair.second == name; });
                    std::erase_if(mPendingExternal, [&](PendingExternal const& ext) { return ext.name == name; });
                    mPendingMixed.erase(name);
                    mLoadedPlugins.erase(name);
                    std::erase(mLoadOrder, name);
                }
                for (auto const& unit: std::views::reverse(PluginAccess::subPlugins(*mixed))) {
                    if (unit && unit->state() == ApiPlugin::PluginState::Loaded) {
                        (void) teardownUnit(unit, OwnerKeyOf(*unit), TeardownMode::BulkUnload);
                    }
                }
                PluginAccess::setState(*mixed, ApiPlugin::PluginState::Failed);
                failed.emplace(name);
                mReporter.recordFailed(name, scheduleError);
            }
            continue;
        }

        if (manifest.type != "native" && manifest.type != "js") {
            auto plugin = std::make_shared<ApiPlugin::Plugin>(std::move(manifest), /*unloadable*/ true);
            PluginAccess::setState(*plugin, ApiPlugin::PluginState::Loading);
            {
                std::lock_guard lock(mMutex);
                mLoadedPlugins.emplace(std::string(plugin->name()), plugin);
                mLoadOrder.emplace_back(plugin->name());
                mPendingExternal.push_back(PendingExternal{std::string(plugin->name()),
                                                           std::string(CategoryOf(plugin->manifest().type)),
                                                           pluginDirectory,
                                                           std::nullopt,
                                                           nullptr});
            }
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

        auto loaded = loadNativePlugin(std::move(manifest), pluginDirectory);
        if (!loaded) {
            failed.emplace(name);
            mReporter.recordFailed(name, loaded.error().message);
            continue;
        }
        commitNativePlugin(loaded.value());
        mReporter.recordLoaded(PluginLabel(name, loaded.value()->manifest().version));
    }

    bool noJsPending = false;
    {
        std::lock_guard lock(mMutex);
        noJsPending = mJsPending == 0;
    }
    if (noJsPending) {
        drainPendingExternal();
        mReporter.finish();
    }

    {
        std::lock_guard lock(mMutex);
        mConfiguredPluginsLoaded = true;
        mHasFailedUnload         = false;
        syncRendererNativeLibsLocked();
    }
    return {};
}


auto PluginRuntime::clearState() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::ShuttingDown, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return Unexpected(guard.error());
    }

    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return {};
        }
    }

    const auto mode =
            Utils::System::IsProcessShuttingDown() ? TeardownMode::ProcessExit : TeardownMode::RuntimeShutdown;
    auto unloadResult = unloadLoadedPluginsImpl(mode);

    {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.clear();
        mManifests.clear();
        mLoadOrder.clear();
        mPendingExternal.clear();
        mPendingMixed.clear();
        mPendingMixedJsUnits.clear();
        mExternalUnits.clear();
        mCoreDirectory.clear();
        mPluginsDirectory.clear();
        mConfiguredPluginsLoaded = false;
        mHasFailedUnload         = false;
        mInitialized             = false;
    }
    if (mRendererConfigRpcId != 0) {
        (void) Bridge::Bridge::unhandle(std::exchange(mRendererConfigRpcId, 0u));
    }
    CloverNT::Storage::PluginStorage::closeAll();
    CloverNT::Storage::PluginStorage::clearManifestDefaultBackends();
    CloverNT::Storage::RawPluginConfig::clearAll();
    Renderer::ClearRendererNativeManifest();
    return unloadResult;
}

} // namespace CloverNT::Core::Plugin
