#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/MixedPlugin.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Modules/HookRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
#include <CloverNT/Core/Modules/PluginRuntime.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntime.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/PluginResolver.hpp>
#include <CloverNT/Core/Platform/NativeImage.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Core/PluginOwner.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace CloverNT {
namespace {

    using Core::Modules::Resolver::CorePluginName;

    thread_local std::weak_ptr<Plugin::Plugin> tCurrentPlugin;

    class CurrentPluginScope {
    public:
        explicit CurrentPluginScope(const std::shared_ptr<Plugin::Plugin>& plugin) : mPrevious(tCurrentPlugin) {
            tCurrentPlugin = plugin;
        }

        CurrentPluginScope(CurrentPluginScope const&)                    = delete;
        auto operator=(CurrentPluginScope const&) -> CurrentPluginScope& = delete;

        ~CurrentPluginScope() {
            tCurrentPlugin = mPrevious;
        }

    private:
        std::weak_ptr<Plugin::Plugin> mPrevious;
    };

    auto logger() -> Logger& {
        return Core::coreLogger();
    }

    void logInfo(std::string const& message) {
        logger().info("{}", message);
    }

    // "id:name" -> {"id","name"}; "name" -> {"", "name"}
    auto splitNamespace(std::string_view full) -> std::pair<std::string_view, std::string_view> {
        const auto pos = full.find(':');
        if (pos == std::string_view::npos) {
            return {std::string_view{}, full};
        }
        return {full.substr(0, pos), full.substr(pos + 1)};
    }

    auto categoryOf(std::string_view type) -> std::string_view {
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

    constexpr bool isBuiltinCategory(const std::string_view category) noexcept {
        return category == "clover" || category == "cloverjs" || category == "clovermixed";
    }

    constexpr bool isReservedLoaderId(const std::string_view id) noexcept {
        return id == "raw" || id == "native" || id == "js" || id == "mixed" || isBuiltinCategory(id);
    }

    void logError(std::string const& message) {
        logger().error("{}", message);
    }

    void appendError(std::vector<std::string>& errors, std::string message) {
        errors.emplace_back(std::move(message));
    }

    auto joinErrors(std::vector<std::string> const& errors) -> std::string {
        std::string message;
        for (auto const& error: errors) {
            if (!message.empty()) {
                message += "; ";
            }
            message += error;
        }
        return message;
    }

    auto hookRuntime() -> Expected<Core::Modules::ModuleRef<Core::Modules::HookRuntime>> {
        return Core::Modules::Manager::getInstance().requireModule<Core::Modules::HookRuntime>();
    }

    std::string pluginLabel(std::string_view name, std::optional<Plugin::Version> const& version) {
        return version ? std::format("{} v{}", name, version->toString()) : std::string(name);
    }

    bool runsInModuleOf(const void* addressInModule) {
        const auto module = Core::Utils::System::GetModuleHandleOf(addressInModule);
        if (module == nullptr) {
            return false;
        }
        const auto trace = StackTrace::capture(0, 128);
        return std::ranges::any_of(trace.addresses(), [&](const void* frame) {
            return Core::Utils::System::GetModuleHandleOf(frame) == module;
        });
    }

    auto validateNativeEntry(std::string const& relative, std::filesystem::path const& directory)
            -> Expected<std::filesystem::path> {
        const auto entryPath = (directory / relative).lexically_normal();
        if (std::error_code ec; relative.empty() || std::filesystem::path(relative).is_absolute() ||
                                !Utils::System::IsPathInside(entryPath, directory) ||
                                !std::filesystem::is_regular_file(entryPath, ec) || ec) {
            return unexpected(
                    makeError(ErrorCategory::Plugin, CommonErrorCode::NotFound, "invalid entry path: " + relative));
        }
        return entryPath;
    }

    auto makeJsPlugin(Plugin::Manifest manifest, std::filesystem::path const& pluginDirectory)
            -> Expected<std::shared_ptr<Plugin::JsPlugin>> {
        const auto resolveEntry = [&](std::string const& relative) -> std::optional<std::filesystem::path> {
            auto resolved = (pluginDirectory / relative).lexically_normal();
            if (std::error_code entryEc; std::filesystem::path(relative).is_absolute() ||
                                         !Utils::System::IsPathInside(resolved, pluginDirectory) ||
                                         !std::filesystem::is_regular_file(resolved, entryEc) || entryEc) {
                return std::nullopt;
            }
            return resolved;
        };

        std::optional<std::filesystem::path> mainEntry;
        std::optional<std::filesystem::path> preloadEntry;
        std::optional<std::filesystem::path> rendererEntry;
        bool                                 entryError = false;
        const bool                           headless   = Host::isHeadless();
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
            return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::NotFound, "invalid JS entry path(s)"));
        }
        return std::make_shared<Plugin::JsPlugin>(
                std::move(manifest), pluginDirectory, mainEntry, preloadEntry, rendererEntry);
    }

    auto makeUnitManifest(Plugin::Manifest const& rootManifest, Core::Modules::PluginRuntime::SubPluginSpec const& spec)
            -> Plugin::Manifest {
        Plugin::Manifest unit = rootManifest;
        unit.type             = spec.type;
        unit.entry            = spec.entry;
        unit.preloadEntry     = spec.preloadEntry;
        unit.rendererEntry    = spec.rendererEntry;
        unit.format           = spec.format ? spec.format : rootManifest.format;
        unit.platform         = spec.platform;
        unit.environments     = spec.environments;
        for (auto const& [k, v]: spec.extraInfo) {
            unit.extraInfo[k] = v;
        }
        return unit;
    }

    auto makeUnitDescriptor(const std::string_view                             pluginName,
                            const std::string_view                             ownerKey,
                            std::filesystem::path const&                       directory,
                            Plugin::Manifest const&                            unitManifest,
                            Core::Modules::PluginRuntime::SubPluginSpec const& spec) -> Plugin::PluginUnitDescriptor {
        return Plugin::PluginUnitDescriptor{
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

    auto activePlatformUnits(std::vector<Core::Modules::PluginRuntime::SubPluginSpec> const& specs)
            -> std::vector<Core::Modules::PluginRuntime::SubPluginSpec> {
        std::vector<Core::Modules::PluginRuntime::SubPluginSpec> active;
        for (auto const& spec: specs) {
            if (Core::Modules::Resolver::supportsCurrentRuntime(spec)) {
                active.push_back(spec);
            }
        }
        return active;
    }

    auto validateHotManifest(Plugin::Manifest const&                                                    manifest,
                             std::map<std::string, std::shared_ptr<Plugin::Plugin>, std::less<>> const& loadedPlugins,
                             const std::string_view ignoreSelf = {}) -> Expected<void> {
        namespace Resolver = Core::Modules::Resolver;
        if (!Resolver::supportsCurrentRuntime(manifest)) {
            return unexpected(makeError(ErrorCategory::Plugin,
                                        CommonErrorCode::Unsupported,
                                        manifest.name + " does not support this platform or environment"));
        }
        for (const auto& [dependency, requiredVersion]: manifest.dependencies) {
            if (dependency == ignoreSelf) {
                continue;
            }
            const auto depIt = loadedPlugins.find(dependency);
            if (depIt == loadedPlugins.end() || !depIt->second ||
                depIt->second->state() != Plugin::PluginState::Loaded) {
                return unexpected(makeError(ErrorCategory::Plugin,
                                            CommonErrorCode::InvalidState,
                                            std::format("{} is missing dependency {}", manifest.name, dependency)));
            }
            if (!Resolver::versionMatches(depIt->second->manifest(), requiredVersion)) {
                return unexpected(
                        makeError(ErrorCategory::Plugin,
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
                conflictIt->second->state() == Plugin::PluginState::Loaded &&
                (!conflictVersion || !conflictIt->second->manifest().version ||
                 Resolver::versionMatches(conflictIt->second->manifest(), conflictVersion))) {
                return unexpected(
                        makeError(ErrorCategory::Plugin,
                                  CommonErrorCode::InvalidState,
                                  std::format("{} conflicts with loaded plugin {}", manifest.name, conflict)));
            }
        }
        for (const auto& [otherName, otherPlugin]: loadedPlugins) {
            if (otherName == ignoreSelf || !otherPlugin || otherPlugin->state() != Plugin::PluginState::Loaded) {
                continue;
            }
            if (const auto conflictIt = otherPlugin->manifest().conflicts.find(manifest.name);
                conflictIt != otherPlugin->manifest().conflicts.end() &&
                (!conflictIt->second || !manifest.version || Resolver::versionMatches(manifest, conflictIt->second))) {
                return unexpected(
                        makeError(ErrorCategory::Plugin,
                                  CommonErrorCode::InvalidState,
                                  std::format("{} conflicts with loaded plugin {}", manifest.name, otherName)));
            }
        }
        return {};
    }

} // namespace
} // namespace CloverNT

namespace CloverNT::Core::Modules {

PluginRuntime::PluginRuntime()
    : mJs(std::make_unique<JsRuntime>(JsRuntime::Callbacks{
              .onLoadStarting = [this] { mReporter.ensureHeader(); },
              .onPluginResult = [this](const std::string_view name,
                                       const bool             ok,
                                       const std::string_view error) { onJsPluginResult(name, ok, error); },
              .onPluginsDone  = [this] { onJsPluginsDone(); },
      })) {}

PluginRuntime::~PluginRuntime() = default;

void PluginRuntime::LoadReporter::reset() {
    std::lock_guard lock(mMutex);
    mLoaded         = 0;
    mHeaderPrinted  = false;
    mSummaryPrinted = false;
}

void PluginRuntime::LoadReporter::ensureHeader() {
    std::lock_guard lock(mMutex);
    if (!mHeaderPrinted) {
        logger().info("Loading plugins...");
        mHeaderPrinted = true;
    }
}

void PluginRuntime::LoadReporter::recordLoaded(const std::string_view label) {
    ensureHeader();
    std::lock_guard lock(mMutex);
    logger().info("Loaded {}", label);
    ++mLoaded;
}

void PluginRuntime::LoadReporter::recordFailed(const std::string_view name, const std::string_view reason) {
    ensureHeader();
    std::lock_guard lock(mMutex);
    logger().error("Failed to load {}: {}", name, reason);
}

void PluginRuntime::LoadReporter::finish() {
    std::lock_guard lock(mMutex);
    if (!mSummaryPrinted) {
        logger().info("Loaded {} plugin(s).", mLoaded);
        mSummaryPrinted = true;
    }
}

void PluginRuntime::settlePendingMixedBoot(std::string const& pluginName) {
    std::shared_ptr<Plugin::MixedPlugin> loadedMixed;
    std::shared_ptr<Plugin::MixedPlugin> failedMixed;
    std::string                          failureReason;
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
                    depIt->second->state() != Plugin::PluginState::Loaded) {
                    missingDep = dep;
                    break;
                }
            }
            if (!missingDep.empty()) {
                failedMixed   = it->second.mixed;
                failureReason = "dependency '" + missingDep + "' is not loaded";
            } else {
                loadedMixed = it->second.mixed;
                loadedMixed->setUnloadable(it->second.unloadable);
                loadedMixed->setState(Plugin::PluginState::Loaded);
            }
            std::erase_if(mPendingMixedJsUnits, [&](auto const& pair) { return pair.second == pluginName; });
            mPendingMixed.erase(it);
        }
    }

    if (loadedMixed) {
        mReporter.recordLoaded(pluginLabel(pluginName, loadedMixed->manifest().version));
        return;
    }
    if (failedMixed) {
        for (auto const& unit: std::views::reverse(failedMixed->mSubPlugins)) {
            if (!unit || unit->state() != Plugin::PluginState::Loaded) {
                continue;
            }
            const auto ownerKey = Plugin::Detail::ownerKeyOf(*unit);
            if (auto torn = teardownUnit(unit, ownerKey, TeardownMode::BulkUnload); !torn) {
                logger().warn("Rollback of failed mixed plugin '{}' unit '{}' reported errors: {}",
                              pluginName,
                              ownerKey,
                              torn.error().message);
            }
        }
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(pluginName);
            std::erase(mLoadOrder, pluginName);
            failedMixed->setState(Plugin::PluginState::Failed);
        }
        mReporter.recordFailed(pluginName, failureReason.empty() ? "sub-plugin failed to load" : failureReason);
    }
}

void PluginRuntime::onJsPluginResult(const std::string_view name, const bool ok, const std::string_view error) {
    std::string mixedParent;
    {
        std::lock_guard lock(mMutex);
        if (const auto unitIt = mPendingMixedJsUnits.find(name); unitIt != mPendingMixedJsUnits.end()) {
            mixedParent = unitIt->second;
            mPendingMixedJsUnits.erase(unitIt);
            if (const auto bootIt = mPendingMixed.find(mixedParent); bootIt != mPendingMixed.end()) {
                for (auto const& unit: bootIt->second.mixed->mSubPlugins) {
                    if (unit && Plugin::Detail::ownerKeyOf(*unit) == name) {
                        unit->setState(ok ? Plugin::PluginState::Loaded : Plugin::PluginState::Failed);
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
            plugin->setState(Plugin::PluginState::Loaded);
            mReporter.recordLoaded(pluginLabel(name, plugin->manifest().version));
            return;
        }
        plugin->setState(Plugin::PluginState::Failed);
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(std::string(name));
            std::erase(mLoadOrder, std::string(name));
        }
        mJs->forget(name);
    }
    if (ok) {
        mReporter.recordLoaded(std::string(name));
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
    logError(message);
    return makeError(ErrorCategory::Plugin, code, message);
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

class PluginRuntime::LifecycleGuard final {
public:
    LifecycleGuard(LifecycleGuard const&)            = delete;
    LifecycleGuard& operator=(LifecycleGuard const&) = delete;

    LifecycleGuard(LifecycleGuard&& other) noexcept : mRuntime(std::exchange(other.mRuntime, nullptr)) {}

    auto operator=(LifecycleGuard&& other) noexcept -> LifecycleGuard& {
        if (this != &other) {
            release();
            mRuntime = std::exchange(other.mRuntime, nullptr);
        }
        return *this;
    }

    ~LifecycleGuard() {
        release();
    }

    [[nodiscard]] static auto acquire(PluginRuntime& runtime, const LifecycleOperation operation, std::string message)
            -> Expected<LifecycleGuard> {
        std::lock_guard lock(runtime.mMutex);
        if (runtime.mLifecycleOperation != LifecycleOperation::None) {
            message += ": ";
            message += lifecycleOperationName(runtime.mLifecycleOperation);
            return unexpected(makePluginError(std::move(message), CommonErrorCode::InvalidState));
        }
        runtime.mLifecycleOperation = operation;
        return LifecycleGuard(runtime);
    }

private:
    explicit LifecycleGuard(PluginRuntime& runtime) noexcept : mRuntime(&runtime) {}

    void release() noexcept {
        if (mRuntime == nullptr) {
            return;
        }
        std::lock_guard lock(mRuntime->mMutex);
        mRuntime->mLifecycleOperation = LifecycleOperation::None;
        mRuntime                      = nullptr;
    }

    PluginRuntime* mRuntime{};
};

auto PluginRuntime::onLoad() -> Expected<void> {
    return initializeState();
}

auto PluginRuntime::onUnload() -> Expected<void> {
    return clearState();
}

auto PluginRuntime::onEnable() -> Expected<void> {
    if (Platform::EnvironmentContext environment; Platform::NodeEnvironment::current(environment)) {
        mJs->attach(environment);
    }
    return loadConfiguredPlugins();
}

auto PluginRuntime::onDisable() -> Expected<void> {
    const bool shuttingDown = Utils::System::isProcessShuttingDown();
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

auto PluginRuntime::getPlugin(const std::string_view name) const -> std::shared_ptr<Plugin::Plugin> {
    std::lock_guard lock(mMutex);
    const auto      it = mLoadedPlugins.find(name);
    return it == mLoadedPlugins.end() ? nullptr : it->second;
}

auto PluginRuntime::currentPlugin() -> std::shared_ptr<Plugin::Plugin> {
    return tCurrentPlugin.lock();
}

auto PluginRuntime::plugins() const -> std::vector<std::shared_ptr<Plugin::Plugin>> {
    std::lock_guard                              lock(mMutex);
    std::vector<std::shared_ptr<Plugin::Plugin>> result;
    result.reserve(mLoadedPlugins.size());
    for (const auto& plugin: mLoadedPlugins | std::views::values) {
        if (plugin && plugin->state() == Plugin::PluginState::Loaded) {
            result.emplace_back(plugin);
        }
    }
    return result;
}

auto PluginRuntime::loadedPluginManifests() const -> std::vector<Plugin::Manifest> {
    std::lock_guard               lock(mMutex);
    std::vector<Plugin::Manifest> result;
    result.reserve(mLoadedPlugins.size());
    for (const auto& plugin: mLoadedPlugins | std::views::values) {
        if (!plugin) {
            continue;
        }
        if (const auto st = plugin->state(); st == Plugin::PluginState::Loaded || st == Plugin::PluginState::Loading) {
            result.push_back(plugin->manifest());
        }
    }
    return result;
}

auto PluginRuntime::registerLoader(std::shared_ptr<Plugin::PluginLoader> loader) -> Expected<void> {
    if (!loader) {
        return unexpected(makePluginError("loader is null", CommonErrorCode::InvalidArgument));
    }
    const auto id = std::string(loader->id());
    if (id.empty() || isReservedLoaderId(id) || id.find(':') != std::string::npos ||
        id.find(Plugin::Detail::kSubUnitSeparator) != std::string::npos) {
        return unexpected(makePluginError("invalid loader id: '" + id + "'", CommonErrorCode::InvalidArgument));
    }
    {
        std::lock_guard lock(mMutex);
        for (auto const& existing: mLoaders) {
            if (existing && existing->id() == id) {
                return unexpected(makePluginError("loader already registered: " + id, CommonErrorCode::AlreadyExists));
            }
        }
        mLoaders.emplace_back(std::move(loader));
    }
    logInfo("registered plugin loader '" + id + "'");
    return {};
}

auto PluginRuntime::unregisterLoader(const std::string_view id) -> Expected<void> {
    {
        std::lock_guard lock(mMutex);
        const auto      before = mLoaders.size();
        std::erase_if(mLoaders, [&](auto const& loader) { return loader && loader->id() == id; });
        if (mLoaders.size() == before) {
            return unexpected(makePluginError("loader not registered: " + std::string(id), CommonErrorCode::NotFound));
        }
    }
    logInfo("unregistered plugin loader '" + std::string(id) + "'");
    return {};
}

auto PluginRuntime::findLoaderLocked(const std::string_view id) const -> std::shared_ptr<Plugin::PluginLoader> {
    for (auto const& loader: mLoaders) {
        if (loader && loader->id() == id) {
            return loader;
        }
    }
    return nullptr;
}

auto PluginRuntime::resolveRoute(const std::string_view name) const
        -> std::pair<std::shared_ptr<Plugin::PluginLoader>, std::string> {
    const auto [prefix, bare] = splitNamespace(name);

    std::lock_guard lock(mMutex);

    const bool  prefixKnown = !prefix.empty() && (isBuiltinCategory(prefix) || findLoaderLocked(prefix) != nullptr);
    std::string pluginName  = prefixKnown ? std::string(bare) : std::string(name);

    std::string category;
    if (const auto it = mManifests.find(pluginName); it != mManifests.end()) {
        category = std::string(categoryOf(it->second.manifest.type));
    } else if (const auto lit = mLoadedPlugins.find(pluginName); lit != mLoadedPlugins.end()) {
        category = std::string(categoryOf(lit->second->manifest().type));
    } else if (prefixKnown) {
        category = std::string(prefix); // unknown plugin: trust the explicit prefix
    }

    if (category.empty() || isBuiltinCategory(category)) {
        return {nullptr, std::move(pluginName)};
    }
    return {findLoaderLocked(category), std::move(pluginName)};
}

auto PluginRuntime::resolveManagedPluginDirectory(const std::string_view pluginName) const
        -> Expected<std::filesystem::path> {
    if (pluginName == CorePluginName) {
        return unexpected(
                makePluginError("builtin core plugin cannot be enabled or disabled", CommonErrorCode::Unsupported));
    }
    if (pluginName.empty() || pluginName == "." || pluginName == ".." || pluginName.find('/') != std::string::npos ||
        pluginName.find('\\') != std::string::npos || pluginName.find(':') != std::string::npos ||
        pluginName.find(Plugin::Detail::kSubUnitSeparator) != std::string::npos) {
        return unexpected(
                makePluginError("invalid plugin name: " + std::string(pluginName), CommonErrorCode::InvalidArgument));
    }

    std::filesystem::path                pluginsDirectory;
    std::optional<std::filesystem::path> knownDirectory;
    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return unexpected(makePluginError("plugin runtime is not initialized", CommonErrorCode::InvalidState));
        }
        if (const auto lit = mLoadedPlugins.find(pluginName);
            lit != mLoadedPlugins.end() && lit->second && lit->second->isBuiltin()) {
            return unexpected(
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
        return unexpected(makePluginError(std::string(pluginName) + " invalid plugins directory: " + ec.message(),
                                          CommonErrorCode::InvalidArgument));
    }
    const auto candidateDir    = knownDirectory ? *knownDirectory : (normalizedPluginsDir / pluginName);
    const auto pluginDirectory = std::filesystem::absolute(candidateDir, ec).lexically_normal();
    if (ec || !CloverNT::Utils::System::IsPathInside(pluginDirectory, normalizedPluginsDir) ||
        pluginDirectory == normalizedPluginsDir) {
        return unexpected(makePluginError(std::string(pluginName) + " resolves outside plugins directory",
                                          CommonErrorCode::InvalidArgument));
    }
    if (!std::filesystem::is_directory(pluginDirectory, ec) || ec ||
        !std::filesystem::is_regular_file(pluginDirectory / "clover.json", ec) || ec) {
        return unexpected(makePluginError("unknown plugin: " + std::string(pluginName), CommonErrorCode::NotFound));
    }
    return pluginDirectory;
}

auto PluginRuntime::scan() const -> std::vector<Plugin::PluginListing> {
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

    std::vector<Plugin::PluginListing> result;
    std::error_code                    ec;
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
        auto manifest = Resolver::loadManifest(entry.path());
        if (!manifest) {
            continue;
        }
        auto const& value    = manifest.value();
        const auto  category = categoryOf(value.type);
        result.emplace_back(Plugin::PluginListing{
                .name        = std::string(category) + ":" + value.name,
                .type        = std::string(category),
                .version     = value.version,
                .author      = value.author.value_or(std::string{}),
                .description = value.description.value_or(std::string{}),
                .passive     = value.passive,
                .loaded      = loadedNames.contains(value.name),
                .disabled    = Resolver::isPluginDirectoryDisabled(entry.path()),
        });
    }
    return result;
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

    const auto module = Utils::System::GetCurrentModuleHandle();
    mCoreDirectory    = CloverNT::Utils::System::GetModuleDirectory(module);
    mPluginsDirectory = std::filesystem::path(CloverPluginsDirectory());

    auto coreManifest = Resolver::makeCoreManifest();
    auto corePlugin   = std::make_shared<Plugin::Plugin>(coreManifest, false, true);
    corePlugin->setState(Plugin::PluginState::Loaded);
    mLoadedPlugins.emplace(coreManifest.name, corePlugin);
    mLoadOrder.emplace_back(coreManifest.name);
    mManifests.emplace(coreManifest.name,
                       ManifestEntry{.manifest = coreManifest, .directory = mCoreDirectory, .subPlugins = {}});

    std::error_code ec;
    if (!std::filesystem::exists(mPluginsDirectory, ec)) {
        if (ec) {
            return unexpected(makePluginError("failed to access plugins directory: " + ec.message(),
                                              CommonErrorCode::OperationFailed));
        }

        mInitialized = true;
        logInfo("plugins directory does not exist: " + mPluginsDirectory.string());
        return {};
    }

    std::filesystem::directory_iterator iterator(mPluginsDirectory, ec);
    if (ec) {
        return unexpected(makePluginError("failed to enumerate plugins directory: " + ec.message(),
                                          CommonErrorCode::OperationFailed));
    }

    for (auto const& entry: iterator) {
        if (std::error_code entryEc; !entry.is_directory(entryEc) || entryEc) {
            continue;
        }

        auto parsed = Resolver::loadParsedManifest(entry.path());
        if (!parsed) {
            logError(entry.path().string() + ": " + parsed.error().message);
            continue;
        }
        auto manifestValue = std::move(parsed->manifest);
        if (manifestValue.type == "raw") {
            continue;
        }
        auto manifestName = manifestValue.name;
        if (mManifests.contains(manifestName)) {
            logError("duplicate plugin name: " + manifestName);
            continue;
        }
        mManifests.emplace(std::move(manifestName),
                           ManifestEntry{std::move(manifestValue), entry.path(), std::move(parsed->subPlugins)});
    }

    mInitialized = true;
    return {};
}

auto PluginRuntime::loadConfiguredPlugins() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::Loading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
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
            return unexpected(makePluginError(
                    "Plugin runtime has failed unload residue; shutdown or reinitialize before enabling plugins",
                    CommonErrorCode::InvalidState));
        }
        if (mConfiguredPluginsLoaded) {
            return {};
        }
        manifests = mManifests;
        mLoadOrder.clear();
        mLoadOrder.emplace_back(CorePluginName);
        mPendingExternal.clear();
        mPendingMixed.clear();
        mPendingMixedJsUnits.clear();
        mExternalUnits.clear();
        mJsPending = 0;
    }

    mReporter.reset();

    auto [selected, log] = Resolver::resolveLoadSet(manifests);
    if (!log.empty()) {
        logError(log);
    }

    auto order = Resolver::sortLoadOrder(manifests, selected);
    if (!order) {
        return unexpected(makePluginError(order.error().message, CommonErrorCode::InvalidState));
    }

    for (auto const& name: order.value()) {
        if (name != CorePluginName) {
            mReporter.ensureHeader();
            break;
        }
    }

    std::set<std::string, std::less<>> failed;
    for (auto const& name: order.value()) {
        if (name == CorePluginName) {
            continue;
        }
        auto const& entry    = manifests.at(name);
        auto        manifest = entry.manifest;
        if (Resolver::isPluginDirectoryDisabled(entry.directory)) {
            continue;
        }

        if (manifest.type == "raw") {
            continue;
        }

        const auto activeSpecs =
                manifest.type == "mixed" ? activePlatformUnits(entry.subPlugins) : std::vector<SubPluginSpec>{};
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
                    (requiresSyncDeps && depIt->second->state() != Plugin::PluginState::Loaded)) {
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
                std::string                       ownerKey;
                std::shared_ptr<Plugin::JsPlugin> plugin;
            };
            std::map<std::string, std::shared_ptr<Plugin::JsPlugin>, std::less<>> preparedJsById;
            std::string                                                           prepError;
            for (auto const& spec: activeSpecs) {
                if (spec.type == "native") {
                    if (auto validEntry = validateNativeEntry(spec.entry, pluginDirectory); !validEntry) {
                        prepError = std::format("unit '{}': {}", spec.id, validEntry.error().message);
                        break;
                    }
                } else if (spec.type == "js") {
                    auto built = makeJsPlugin(makeUnitManifest(manifest, spec), pluginDirectory);
                    if (!built) {
                        prepError = std::format("unit '{}': {}", spec.id, built.error().message);
                        break;
                    }
                    const auto ownerKey = Plugin::Detail::makeUnitOwnerKey(name, spec.id);
                    Plugin::Detail::setOwnerKey(built.value().get(), ownerKey);
                    preparedJsById.emplace(spec.id, std::move(built.value()));
                }
            }
            if (!prepError.empty()) {
                failed.emplace(name);
                mReporter.recordFailed(name, prepError);
                continue;
            }

            auto mixed = std::make_shared<Plugin::MixedPlugin>(manifest, pluginDirectory, /*unloadable*/ true);
            mixed->setState(Plugin::PluginState::Loading);

            bool        unloadable      = true;
            std::string unitLoadFailure = {};
            for (auto const& spec: activeSpecs) {
                if (spec.type != "native") {
                    continue;
                }
                const auto ownerKey = Plugin::Detail::makeUnitOwnerKey(name, spec.id);
                auto       loaded   = loadNativeUnit(makeUnitManifest(manifest, spec), pluginDirectory, ownerKey);
                if (!loaded) {
                    unitLoadFailure = std::format("unit '{}': {}", spec.id, loaded.error().message);
                    break;
                }
                loaded.value()->setState(Plugin::PluginState::Loaded);
                unloadable = unloadable && loaded.value()->hasUnloadHandler();
                mixed->mSubPlugins.push_back(loaded.value());
            }
            if (!unitLoadFailure.empty()) {
                for (auto const& unit: std::views::reverse(mixed->mSubPlugins)) {
                    if (unit && unit->state() == Plugin::PluginState::Loaded) {
                        (void) teardownUnit(unit, Plugin::Detail::ownerKeyOf(*unit), TeardownMode::BulkUnload);
                    }
                }
                mixed->setState(Plugin::PluginState::Failed);
                failed.emplace(name);
                mReporter.recordFailed(name, unitLoadFailure);
                continue;
            }

            std::map<std::string, Plugin::PluginPtr, std::less<>> loadedNativeByKey;
            for (auto const& unit: mixed->mSubPlugins) {
                loadedNativeByKey.emplace(Plugin::Detail::ownerKeyOf(*unit), unit);
            }
            mixed->mSubPlugins.clear();

            std::vector<PreparedJsUnit>  jsToSchedule;
            std::vector<PendingExternal> extToQueue;
            for (auto const& spec: activeSpecs) {
                const auto ownerKey = Plugin::Detail::makeUnitOwnerKey(name, spec.id);
                if (spec.type == "native") {
                    mixed->mSubPlugins.push_back(loadedNativeByKey.at(ownerKey));
                } else if (spec.type == "js") {
                    auto jsUnit = preparedJsById.at(spec.id);
                    jsUnit->setState(Plugin::PluginState::Loading);
                    mixed->mSubPlugins.push_back(jsUnit);
                    jsToSchedule.push_back(PreparedJsUnit{ownerKey, std::move(jsUnit)});
                } else {
                    auto unitManifest = makeUnitManifest(manifest, spec);
                    auto extUnit      = std::make_shared<Plugin::Plugin>(unitManifest, /*unloadable*/ true);
                    Plugin::Detail::setOwnerKey(extUnit.get(), ownerKey);
                    extUnit->setState(Plugin::PluginState::Loading);
                    mixed->mSubPlugins.push_back(extUnit);
                    extToQueue.push_back(PendingExternal{
                            .name       = name,
                            .loaderId   = std::string(categoryOf(spec.type)),
                            .directory  = pluginDirectory,
                            .unit       = makeUnitDescriptor(name, ownerKey, pluginDirectory, unitManifest, spec),
                            .unitPlugin = std::move(extUnit),
                    });
                }
            }

            if (jsToSchedule.empty() && extToQueue.empty()) {
                mixed->setUnloadable(unloadable);
                mixed->setState(Plugin::PluginState::Loaded);
                {
                    std::lock_guard lock(mMutex);
                    mLoadedPlugins.emplace(name, mixed);
                    mLoadOrder.emplace_back(name);
                }
                mReporter.recordLoaded(pluginLabel(name, mixed->manifest().version));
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
                for (auto const& unit: std::views::reverse(mixed->mSubPlugins)) {
                    if (unit && unit->state() == Plugin::PluginState::Loaded) {
                        (void) teardownUnit(unit, Plugin::Detail::ownerKeyOf(*unit), TeardownMode::BulkUnload);
                    }
                }
                mixed->setState(Plugin::PluginState::Failed);
                failed.emplace(name);
                mReporter.recordFailed(name, scheduleError);
            }
            continue;
        }

        if (manifest.type != "native" && manifest.type != "js") {
            auto plugin = std::make_shared<Plugin::Plugin>(std::move(manifest), /*unloadable*/ true);
            plugin->setState(Plugin::PluginState::Loading);
            {
                std::lock_guard lock(mMutex);
                mLoadedPlugins.emplace(std::string(plugin->name()), plugin);
                mLoadOrder.emplace_back(plugin->name());
                mPendingExternal.push_back(PendingExternal{std::string(plugin->name()),
                                                           std::string(categoryOf(plugin->manifest().type)),
                                                           pluginDirectory,
                                                           std::nullopt,
                                                           nullptr});
            }
            continue;
        }

        if (manifest.type == "js") {
            auto built = makeJsPlugin(std::move(manifest), pluginDirectory);
            if (!built) {
                failed.emplace(name);
                mReporter.recordFailed(name, built.error().message);
                continue;
            }
            auto plugin = built.value();
            plugin->setState(Plugin::PluginState::Loading);
            {
                std::lock_guard lock(mMutex);
                mLoadedPlugins.emplace(std::string(plugin->name()), plugin);
                mLoadOrder.emplace_back(plugin->name());
            }
            if (auto scheduled = mJs->enqueue(plugin); scheduled) {
                std::lock_guard lock(mMutex);
                ++mJsPending;
            } else {
                plugin->setState(Plugin::PluginState::Failed);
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
        mReporter.recordLoaded(pluginLabel(name, loaded.value()->manifest().version));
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
    }
    return {};
}

auto PluginRuntime::loadNativeUnit(Plugin::Manifest             manifest,
                                   std::filesystem::path const& directory,
                                   const std::string_view ownerKey) -> Expected<std::shared_ptr<Plugin::NativePlugin>> {
    auto validatedEntry = validateNativeEntry(manifest.entry, directory);
    if (!validatedEntry) {
        return unexpected(validatedEntry.error());
    }
    const auto entryPath = std::move(validatedEntry.value());

    const std::string name     = manifest.name;
    const std::string ownerStr = std::string(ownerKey);
    auto              plugin   = std::make_shared<Plugin::NativePlugin>(std::move(manifest), directory, entryPath);
    if (ownerStr != name) {
        Plugin::Detail::setOwnerKey(plugin.get(), ownerStr);
    }
    plugin->setState(Plugin::PluginState::Loading);

    const auto fail = [&](const std::string& reason, const CommonErrorCode code) -> std::unexpected<Error> {
        if (plugin->mLibrary.isLoaded()) {
            const auto* probe = reinterpret_cast<const void*>(plugin->mLoadCallback);
            if (auto closed = plugin->mLibrary.close(); !closed) {
                logger().warn("{} failed to free library after load failure: {}", ownerStr, closed.error().message);
            } else if (probe != nullptr && Utils::System::GetModuleHandleOf(probe) != nullptr) {
                logger().warn("{} library remains mapped after failed load; skipping image cleanup", ownerStr);
            } else {
                Platform::discardNativeImage(plugin->mImageDirectory);
                plugin->mImageDirectory.clear();
            }
        } else {
            Platform::discardNativeImage(plugin->mImageDirectory);
            plugin->mImageDirectory.clear();
        }
        plugin->setState(Plugin::PluginState::Failed);
        return unexpected(makeError(ErrorCategory::Plugin, code, reason));
    };

    auto image = Platform::loadNativeImage(plugin->mLibrary, name, plugin->entryPath(), plugin->directory());
    if (!image) {
        return fail("failed to load library: " + image.error().message, CommonErrorCode::OperationFailed);
    }
    plugin->mImageDirectory = std::move(image.value());

#if !defined(CloverNT_HEADLESS_MODE)
    if (auto bound = Shim::bindModule(static_cast<ModuleHandle>(plugin->nativeHandle()), {.moduleLabel = ownerStr});
        !bound) {
        return fail("failed to bind V8/Node imports: " + bound.error().message, CommonErrorCode::Unsupported);
    }
#endif

    auto loadCallback = plugin->mLibrary.getSymbol<Plugin::NativePlugin::Callback>("clovernt_plugin_load");
    if (!loadCallback) {
        return fail("does not export clovernt_plugin_load: " + loadCallback.error().message, CommonErrorCode::NotFound);
    }
    plugin->mLoadCallback = loadCallback.value();

    std::string failure;
    try {
        CurrentPluginScope currentPlugin(plugin);
        if (!guardVeh([&] { return plugin->mLoadCallback(*plugin); })) {
            failure = "load callback failed";
        }
    } catch (const std::exception& e) {
        failure = std::string("load callback threw: ") + e.what();
    } catch (...) {
        failure = "load callback threw an unknown exception";
    }
    if (!failure.empty()) {
        std::vector<std::string> cleanupErrors;
        if (auto runtime = hookRuntime()) {
            if (auto cleared = runtime->get().clearPluginResources(ownerStr); !cleared) {
                appendError(cleanupErrors, "failed to clear plugin resources: " + cleared.error().message);
            }
        } else {
            appendError(cleanupErrors, "resource runtime unavailable: " + runtime.error().message);
        }
        if (auto clearedBridge = CloverNT::Bridge::Bridge::clearPlugin(ownerStr); !clearedBridge) {
            appendError(cleanupErrors, "failed to clear plugin bridge: " + clearedBridge.error().message);
        }
        if (auto clearedEvents = CloverNT::Event::EventBus::clearPlugin(ownerStr); !clearedEvents) {
            appendError(cleanupErrors, "failed to clear plugin events: " + clearedEvents.error().message);
        }
        if (auto idleBridge = CloverNT::Bridge::Bridge::waitPluginIdle(ownerStr); !idleBridge) {
            appendError(cleanupErrors, "failed to wait for plugin bridge callbacks: " + idleBridge.error().message);
        }
        if (auto idle = CloverNT::Event::EventBus::waitPluginIdle(ownerStr); !idle) {
            appendError(cleanupErrors, "failed to wait for plugin event listeners: " + idle.error().message);
        }
        if (!cleanupErrors.empty()) {
            plugin->mLibrary.releaseWithoutClose();
            plugin->setState(Plugin::PluginState::Failed);
            const auto combined = failure + "; cleanup incomplete (" + joinErrors(cleanupErrors) + ")";
            logger().warn("{} library close skipped after failed load: {}", ownerStr, joinErrors(cleanupErrors));
            return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::CallbackFailed, combined));
        }
        return fail(failure, CommonErrorCode::CallbackFailed);
    }

    plugin->setUnloadable(plugin->hasUnloadHandler());
    return plugin;
}

auto PluginRuntime::loadNativePlugin(Plugin::Manifest manifest, std::filesystem::path const& directory)
        -> Expected<std::shared_ptr<Plugin::NativePlugin>> {
    const std::string name = manifest.name;
    return loadNativeUnit(std::move(manifest), directory, name);
}

void PluginRuntime::commitNativePlugin(std::shared_ptr<Plugin::NativePlugin> const& plugin) {
    std::lock_guard   lock(mMutex);
    const std::string name(plugin->name());
    plugin->setState(Plugin::PluginState::Loaded);
    mLoadedPlugins.insert_or_assign(name, plugin);
    mLoadOrder.emplace_back(name);
    mManifests.insert_or_assign(name, ManifestEntry{plugin->manifest(), plugin->directory(), {}});
}

void PluginRuntime::drainPendingExternal() {
    std::vector<PendingExternal> pending;
    {
        std::lock_guard lock(mMutex);
        pending.swap(mPendingExternal);
    }
    for (auto const& item: pending) {
        if (item.unit.has_value()) {
            std::shared_ptr<Plugin::PluginLoader> loader;
            std::shared_ptr<Plugin::Plugin>       plugin;
            std::string                           missingDep;
            bool                                  skipUnit = false;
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
                                depIt->second->state() != Plugin::PluginState::Loaded) {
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
                    item.unitPlugin->setState(Plugin::PluginState::Failed);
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
                item.unitPlugin->setState(Plugin::PluginState::Loaded);
            }
            {
                std::lock_guard lock(mMutex);
                mExternalUnits.insert_or_assign(item.unit->ownerKey, *item.unit);
                if (const auto bootIt = mPendingMixed.find(item.name); bootIt != mPendingMixed.end()) {
                    if (bootIt->second.remainingExternalUnits > 0) {
                        --bootIt->second.remainingExternalUnits;
                    }
                }
            }
            settlePendingMixedBoot(item.name);
            continue;
        }

        std::shared_ptr<Plugin::PluginLoader> loader;
        std::shared_ptr<Plugin::Plugin>       plugin;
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
            plugin->setState(Plugin::PluginState::Failed);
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
                    depIt->second->state() != Plugin::PluginState::Loaded) {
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
        plugin->setState(Plugin::PluginState::Loaded);
        mReporter.recordLoaded(pluginLabel(item.name, plugin->manifest().version));
    }
}

auto PluginRuntime::rescan() -> Expected<std::size_t> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::Loading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
    }

    std::filesystem::path pluginsDirectory;
    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return unexpected(makePluginError("plugin runtime is not initialized", CommonErrorCode::InvalidState));
        }
        pluginsDirectory = mPluginsDirectory;
    }

    std::error_code ec;
    if (!std::filesystem::exists(pluginsDirectory, ec) || ec) {
        return std::size_t{0};
    }
    std::filesystem::directory_iterator iterator(pluginsDirectory, ec);
    if (ec) {
        return unexpected(makePluginError("failed to enumerate plugins directory: " + ec.message(),
                                          CommonErrorCode::OperationFailed));
    }

    bool discoveredAny = false;
    for (auto const& entry: iterator) {
        if (std::error_code entryEc; !entry.is_directory(entryEc) || entryEc) {
            continue;
        }
        auto parsed = Resolver::loadParsedManifest(entry.path());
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
    auto [selected, selectionLog] = Resolver::resolveLoadSet(manifests);
    if (!selectionLog.empty()) {
        logError(selectionLog);
    }
    auto order = Resolver::sortLoadOrder(manifests, selected);
    if (!order) {
        return unexpected(makePluginError(order.error().message, CommonErrorCode::InvalidState));
    }

    std::size_t                        queued = 0;
    std::set<std::string, std::less<>> failed;
    for (auto const& name: order.value()) {
        if (name == CorePluginName) {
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
        if (Resolver::isPluginDirectoryDisabled(entry.directory)) {
            continue;
        }
        if (manifest.type == "raw" || manifest.type == "native" || manifest.type == "js" || manifest.type == "mixed") {
            continue; // rescan only hot-loads external-type plugins via their registered loader
        }

        bool dependencyMissing = false;
        {
            std::lock_guard lock(mMutex);
            for (const auto& dependency: manifest.dependencies | std::views::keys) {
                if (failed.contains(dependency) || !mLoadedPlugins.contains(dependency)) {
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

        auto plugin = std::make_shared<Plugin::Plugin>(std::move(manifest), /*unloadable*/ true);
        plugin->setState(Plugin::PluginState::Loading);
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.emplace(std::string(plugin->name()), plugin);
            mLoadOrder.emplace_back(plugin->name());
            mPendingExternal.push_back(PendingExternal{.name       = std::string(plugin->name()),
                                                       .loaderId   = std::string(categoryOf(plugin->manifest().type)),
                                                       .directory  = pluginDirectory,
                                                       .unit       = std::nullopt,
                                                       .unitPlugin = nullptr});
        }
        ++queued;
    }

    if (queued == 0) {
        return std::size_t{0};
    }

    bool jsInFlight = false;
    {
        std::lock_guard lock(mMutex);
        jsInFlight = mJsPending > 0;
    }
    if (!jsInFlight) {
        drainPendingExternal();
    }
    return queued;
}

auto PluginRuntime::teardownUnit(std::shared_ptr<Plugin::Plugin> const& unit,
                                 const std::string_view                 ownerKey,
                                 const TeardownMode                     mode,
                                 bool* const                            outCommitted) -> Expected<void> {
    if (outCommitted != nullptr) {
        *outCommitted = false;
    }
    const bool        recoverable   = mode == TeardownMode::HotUnload;
    const bool        finalShutdown = mode == TeardownMode::RuntimeShutdown || mode == TeardownMode::ProcessExit;
    const std::string ownerStr(ownerKey);
    const auto        native = std::dynamic_pointer_cast<Plugin::NativePlugin>(unit);
    const auto        js     = std::dynamic_pointer_cast<Plugin::JsPlugin>(unit);

    if (native && !finalShutdown && runsInModuleOf(reinterpret_cast<const void*>(native->mLoadCallback))) {
        return unexpected(makePluginError(ownerStr + " cannot be unloaded while the calling thread is running its code",
                                          CommonErrorCode::InvalidState));
    }

    std::shared_ptr<Plugin::PluginLoader>       externalLoader;
    std::optional<Plugin::PluginUnitDescriptor> unitDesc;
    const auto                                  category      = categoryOf(unit->manifest().type);
    const bool                                  isExternalCat = !isBuiltinCategory(category);
    if (!native && !js && isExternalCat) {
        std::lock_guard lock(mMutex);
        externalLoader = findLoaderLocked(category);
        if (const auto descIt = mExternalUnits.find(ownerStr); descIt != mExternalUnits.end()) {
            unitDesc = descIt->second;
        }
    }

    const auto previousState = unit->state();
    unit->setState(Plugin::PluginState::Unloading);

    auto runtime = hookRuntime();
    if (native && !runtime && recoverable) {
        std::lock_guard lock(mMutex);
        unit->setState(previousState);
        return unexpected(runtime.error());
    }

    bool suspended = true;
    if (native && runtime) {
        if (auto result = runtime->get().suspendPluginResources(ownerStr); !result) {
            suspended = false;
            if (recoverable) {
                std::lock_guard lock(mMutex);
                unit->setState(previousState);
                return unexpected(
                        makePluginError(ownerStr + " failed to suspend plugin resources: " + result.error().message));
            }
        }
    }

    bool        callbackOk = true;
    std::string callbackError;
    if (native) {
        if (native->hasUnloadHandler() && suspended) {
            try {
                CurrentPluginScope currentPlugin(native);
                callbackOk = guardVeh([&] { return native->invokeUnloadHandler(); });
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
    } else if (isExternalCat) {
        if (!externalLoader) {
            if (recoverable) {
                callbackOk    = false;
                callbackError = ownerStr + " unload failed: loader '" + std::string(category) + "' is not registered";
            }
        } else {
            auto result = unitDesc ? externalLoader->unloadUnit(*unitDesc) : externalLoader->unload(ownerStr);
            if (!result && result.error().code != static_cast<std::int32_t>(CommonErrorCode::Inactive)) {
                callbackOk    = false;
                callbackError = ownerStr + " unload failed: " + result.error().message;
            }
        }
    } else if (!Utils::System::isProcessShuttingDown() && Platform::NodeEnvironment::isRunnable()) {
        if (auto result = mJs->unloadPlugin(ownerStr);
            !result && result.error().code != static_cast<std::int32_t>(CommonErrorCode::Inactive)) {
            callbackOk    = false;
            callbackError = ownerStr + " unload failed: " + result.error().message;
        }
    }

    if (!callbackOk && recoverable) {
        std::string resumeError;
        auto        restored = previousState;
        if (native && runtime && suspended) {
            if (auto resumed = runtime->get().resumePluginResources(ownerStr); !resumed) {
                resumeError = " and resource resume failed: " + resumed.error().message;
                restored    = Plugin::PluginState::Failed;
            }
        }
        {
            std::lock_guard lock(mMutex);
            unit->setState(restored);
        }
        return unexpected(makePluginError(
                (callbackError.empty() ? ownerStr + " unload callback failed" : callbackError) + resumeError,
                CommonErrorCode::CallbackFailed));
    }

    if (outCommitted != nullptr) {
        *outCommitted = true;
    }

    std::vector<std::string> errors;
    if (!callbackOk) {
        appendError(errors,
                    callbackError.empty() ? ownerStr + " unload callback failed; forcing cleanup" : callbackError);
    }

    bool cleanupOk = callbackOk;
    if (native) {
        if (runtime) {
            if (auto cleared = runtime->get().clearPluginResources(ownerStr); !cleared) {
                appendError(errors, ownerStr + " failed to clear plugin resources: " + cleared.error().message);
                cleanupOk = false;
            }
        } else {
            appendError(errors, ownerStr + " resource runtime unavailable during unload: " + runtime.error().message);
            cleanupOk = false;
        }
    }
    if (auto clearedBridge = CloverNT::Bridge::Bridge::clearPlugin(ownerStr); !clearedBridge) {
        appendError(errors, ownerStr + " failed to clear plugin bridge: " + clearedBridge.error().message);
        cleanupOk = false;
    }
    if (auto clearedEvents = CloverNT::Event::EventBus::clearPlugin(ownerStr); !clearedEvents) {
        appendError(errors, ownerStr + " failed to clear plugin events: " + clearedEvents.error().message);
        cleanupOk = false;
    }
    if (auto idleBridge = CloverNT::Bridge::Bridge::waitPluginIdle(ownerStr); !idleBridge) {
        appendError(errors, ownerStr + " failed to wait for plugin bridge callbacks: " + idleBridge.error().message);
        cleanupOk = false;
    }
    if (auto idle = CloverNT::Event::EventBus::waitPluginIdle(ownerStr); !idle) {
        appendError(errors, ownerStr + " failed to wait for plugin event listeners: " + idle.error().message);
        cleanupOk = false;
    }

    if (native) {
        if (mode == TeardownMode::ProcessExit) {
            native->mLibrary.releaseWithoutClose();
        } else if (cleanupOk) {
            const auto* probe = reinterpret_cast<const void*>(native->mLoadCallback);
            if (auto closed = native->mLibrary.close(); !closed) {
                appendError(errors, ownerStr + " failed to free library: " + closed.error().message);
            } else if (Utils::System::GetModuleHandleOf(probe) != nullptr) {
                appendError(errors,
                            ownerStr + " library stays loaded after being freed; something else still references it");
            } else {
                Platform::discardNativeImage(native->mImageDirectory);
                native->mImageDirectory.clear();
            }
        } else if (finalShutdown) {
            native->mLibrary.releaseWithoutClose();
        } else {
            native->mLibrary.releaseWithoutClose();
            appendError(errors, ownerStr + " library close skipped because plugin cleanup was incomplete");
        }
    } else if (isExternalCat) {
        std::lock_guard lock(mMutex);
        mExternalUnits.erase(ownerStr);
    } else {
        mJs->forget(ownerStr);
    }

    {
        std::lock_guard lock(mMutex);
        unit->setState(errors.empty() ? Plugin::PluginState::Unloaded : Plugin::PluginState::Failed);
    }

    if (!errors.empty()) {
        return unexpected(makeError(ErrorCategory::Plugin,
                                    CommonErrorCode::OperationFailed,
                                    ownerStr + " unload cleanup failed: " + joinErrors(errors)));
    }
    return {};
}

auto PluginRuntime::teardownMixedPlugin(std::shared_ptr<Plugin::MixedPlugin> const& mixed, const TeardownMode mode)
        -> Expected<void> {
    const bool        recoverable   = mode == TeardownMode::HotUnload;
    const bool        finalShutdown = mode == TeardownMode::RuntimeShutdown || mode == TeardownMode::ProcessExit;
    const std::string name(mixed->name());

    if (!finalShutdown) {
        for (auto const& unit: mixed->mSubPlugins) {
            const auto native = std::dynamic_pointer_cast<Plugin::NativePlugin>(unit);
            if (native && unit->state() == Plugin::PluginState::Loaded &&
                runsInModuleOf(reinterpret_cast<const void*>(native->mLoadCallback))) {
                return unexpected(
                        makePluginError(name + " cannot be unloaded while the calling thread is running its code",
                                        CommonErrorCode::InvalidState));
            }
        }
    }

    if (recoverable) {
        const bool hasNative = std::ranges::any_of(mixed->mSubPlugins, [](auto const& u) {
            return std::dynamic_pointer_cast<Plugin::NativePlugin>(u) != nullptr;
        });
        if (hasNative) {
            if (auto runtime = hookRuntime(); !runtime) {
                return unexpected(runtime.error());
            }
        }
        std::lock_guard lock(mMutex);
        for (auto const& unit: mixed->mSubPlugins) {
            if (!unit || unit->state() != Plugin::PluginState::Loaded) {
                continue;
            }
            const auto category = categoryOf(unit->manifest().type);
            if (!isBuiltinCategory(category) && findLoaderLocked(category) == nullptr) {
                return unexpected(makePluginError(
                        std::format("{} cannot be unloaded: loader '{}' is not registered", name, category),
                        CommonErrorCode::NotFound));
            }
        }
    }

    const auto previousState = mixed->state();
    mixed->setState(Plugin::PluginState::Unloading);

    std::vector<std::string> errors;
    bool                     anyUnitCommitted = false;
    TeardownMode             effectiveMode    = mode;

    for (auto const& unit: std::views::reverse(mixed->mSubPlugins)) {
        if (!unit) {
            continue;
        }
        const auto ownerKey  = Plugin::Detail::ownerKeyOf(*unit);
        const auto unitState = unit->state();
        if (unitState == Plugin::PluginState::Loading) {
            if (std::dynamic_pointer_cast<Plugin::JsPlugin>(unit) != nullptr) {
                mJs->forget(ownerKey);
            } else {
                std::lock_guard lock(mMutex);
                mExternalUnits.erase(ownerKey);
            }
            unit->setState(Plugin::PluginState::Unloaded);
            anyUnitCommitted = true;
            continue;
        }
        if (unitState != Plugin::PluginState::Loaded && unitState != Plugin::PluginState::Failed) {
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
                mixed->setState(unit->state() == Plugin::PluginState::Failed ? Plugin::PluginState::Failed
                                                                             : previousState);
                return unexpected(result.error());
            }
            appendError(errors, result.error().message);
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
        mixed->setState(errors.empty() ? Plugin::PluginState::Unloaded : Plugin::PluginState::Failed);
    }
    (void) Storage::PluginStorage::closeForPlugin(name);

    if (!errors.empty()) {
        return unexpected(makeError(ErrorCategory::Plugin,
                                    CommonErrorCode::OperationFailed,
                                    name + " unload cleanup failed: " + joinErrors(errors)));
    }
    logInfo(name + (mode == TeardownMode::ProcessExit ? " stopped" : " unloaded"));
    return {};
}

auto PluginRuntime::teardownPlugin(std::shared_ptr<Plugin::Plugin> const& plugin, const TeardownMode mode)
        -> Expected<void> {
    if (const auto mixed = std::dynamic_pointer_cast<Plugin::MixedPlugin>(plugin)) {
        return teardownMixedPlugin(mixed, mode);
    }

    const std::string name(plugin->name());
    const auto        native    = std::dynamic_pointer_cast<Plugin::NativePlugin>(plugin);
    bool              committed = false;
    auto              result    = teardownUnit(plugin, name, mode, &committed);
    if (!committed) {
        return result;
    }

    {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.erase(name);
        std::erase(mLoadOrder, name);
    }
    (void) Storage::PluginStorage::closeForPlugin(name);

    if (!result) {
        return result;
    }
    logInfo(name + (native && mode == TeardownMode::ProcessExit ? " stopped" : " unloaded"));
    return {};
}

auto PluginRuntime::unloadPlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    auto guard                        = LifecycleGuard::acquire(
            *this, LifecycleOperation::Unloading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
    }

    if (externalLoader) {
        std::shared_ptr<Plugin::Plugin> external;
        Plugin::PluginState             previousState = Plugin::PluginState::Loaded;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoadedPlugins.find(pluginName);
            if (it == mLoadedPlugins.end()) {
                return unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
            }
            if (pluginName == CorePluginName || it->second->isBuiltin()) {
                return unexpected(
                        makePluginError("CloverCore cannot be unloaded directly", CommonErrorCode::Unsupported));
            }
            previousState = it->second->state();
            if (previousState != Plugin::PluginState::Loaded && previousState != Plugin::PluginState::Failed) {
                return unexpected(makePluginError(pluginName + " is not in a loaded or failed state",
                                                  CommonErrorCode::InvalidState));
            }
            for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
                if (otherName != pluginName && Resolver::manifestDependsOn(otherPlugin->manifest(), pluginName)) {
                    return unexpected(makePluginError(
                            std::format("{} cannot be unloaded because {} depends on it", pluginName, otherName),
                            CommonErrorCode::InvalidState));
                }
            }
            external = it->second;
            external->setState(Plugin::PluginState::Unloading);
        }
        if (auto result = externalLoader->unload(pluginName); !result) {
            std::lock_guard lock(mMutex);
            external->setState(previousState);
            return unexpected(result.error());
        }
        std::vector<std::string> errors;
        if (auto clearedBridge = Bridge::Bridge::clearPlugin(pluginName); !clearedBridge) {
            appendError(errors, pluginName + " failed to clear plugin bridge: " + clearedBridge.error().message);
        }
        if (auto clearedEvents = CloverNT::Event::EventBus::clearPlugin(pluginName); !clearedEvents) {
            appendError(errors, pluginName + " failed to clear plugin events: " + clearedEvents.error().message);
        }
        if (auto idleBridge = Bridge::Bridge::waitPluginIdle(pluginName); !idleBridge) {
            appendError(errors,
                        pluginName + " failed to wait for plugin bridge callbacks: " + idleBridge.error().message);
        }
        if (auto idle = CloverNT::Event::EventBus::waitPluginIdle(pluginName); !idle) {
            appendError(errors, pluginName + " failed to wait for plugin event listeners: " + idle.error().message);
        }
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(pluginName);
            std::erase(mLoadOrder, pluginName);
            external->setState(errors.empty() ? Plugin::PluginState::Unloaded : Plugin::PluginState::Failed);
        }
        (void) Storage::PluginStorage::closeForPlugin(pluginName);
        if (!errors.empty()) {
            return unexpected(makeError(ErrorCategory::Plugin,
                                        CommonErrorCode::OperationFailed,
                                        pluginName + " unload cleanup failed: " + joinErrors(errors)));
        }
        logInfo(pluginName + " unloaded");
        return {};
    }

    std::shared_ptr<Plugin::Plugin> plugin;
    {
        std::lock_guard lock(mMutex);
        const auto      pluginIt = mLoadedPlugins.find(pluginName);
        if (pluginIt == mLoadedPlugins.end()) {
            return unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
        }
        if (pluginName == CorePluginName || pluginIt->second->isBuiltin()) {
            return unexpected(makePluginError("CloverCore cannot be unloaded directly", CommonErrorCode::Unsupported));
        }
        const auto currentState = pluginIt->second->state();
        if (currentState != Plugin::PluginState::Loaded && currentState != Plugin::PluginState::Failed) {
            return unexpected(
                    makePluginError(pluginName + " is not in a loaded or failed state", CommonErrorCode::InvalidState));
        }
        for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
            if (otherName == pluginName) {
                continue;
            }
            if (Resolver::manifestDependsOn(otherPlugin->manifest(), pluginName)) {
                return unexpected(makePluginError(
                        std::format("{} cannot be unloaded because {} depends on it", pluginName, otherName),
                        CommonErrorCode::InvalidState));
            }
        }

        const auto native = std::dynamic_pointer_cast<Plugin::NativePlugin>(pluginIt->second);
        const auto js     = std::dynamic_pointer_cast<Plugin::JsPlugin>(pluginIt->second);
        const auto mixed  = std::dynamic_pointer_cast<Plugin::MixedPlugin>(pluginIt->second);
        if (native && !native->hasUnloadHandler()) {
            return unexpected(
                    makePluginError(pluginName + " does not support hot unload", CommonErrorCode::Unsupported));
        }
        if (mixed && !mixed->isUnloadable() && currentState != Plugin::PluginState::Failed) {
            return unexpected(
                    makePluginError(pluginName + " does not support hot unload", CommonErrorCode::Unsupported));
        }
        if (!native && !js && !mixed) {
            return unexpected(
                    makePluginError(pluginName + " does not support hot unload", CommonErrorCode::Unsupported));
        }
        plugin = pluginIt->second;
    }

    const bool touchesView = Resolver::pluginTouchesView(*plugin);
    auto       result      = teardownPlugin(plugin, TeardownMode::HotUnload);
    if (!Host::isHeadless() && touchesView && getPlugin(pluginName) == nullptr &&
        Platform::NodeEnvironment::isRunnable() && mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }
    return result;
}

auto PluginRuntime::reloadPlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    auto guard                        = LifecycleGuard::acquire(
            *this, LifecycleOperation::Unloading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
    }

    if (externalLoader) {
        std::shared_ptr<Plugin::Plugin> external;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoadedPlugins.find(pluginName);
            if (it == mLoadedPlugins.end()) {
                return unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
            }
            if (pluginName == CorePluginName || it->second->isBuiltin()) {
                return unexpected(makePluginError("CloverCore cannot be reloaded", CommonErrorCode::Unsupported));
            }
            if (it->second->state() != Plugin::PluginState::Loaded) {
                return unexpected(
                        makePluginError(pluginName + " is not in Loaded state", CommonErrorCode::InvalidState));
            }
            for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
                if (otherName != pluginName && Resolver::manifestDependsOn(otherPlugin->manifest(), pluginName)) {
                    return unexpected(makePluginError(
                            std::format("{} cannot be reloaded because {} depends on it", pluginName, otherName),
                            CommonErrorCode::InvalidState));
                }
            }
            external = it->second;
            external->setState(Plugin::PluginState::Loading);
        }
        if (auto result = externalLoader->reload(pluginName); !result) {
            {
                std::lock_guard lock(mMutex);
                external->setState(Plugin::PluginState::Loaded);
            }
            return unexpected(makePluginError(pluginName + " reload failed: " + result.error().message,
                                              CommonErrorCode::CallbackFailed));
        }
        {
            std::lock_guard lock(mMutex);
            external->setState(Plugin::PluginState::Loaded);
        }
        logInfo(pluginName + " reloaded");
        return {};
    }

    std::shared_ptr<Plugin::JsPlugin>     js;
    std::shared_ptr<Plugin::NativePlugin> native;
    std::shared_ptr<Plugin::MixedPlugin>  mixed;
    {
        std::lock_guard lock(mMutex);
        const auto      pluginIt = mLoadedPlugins.find(pluginName);
        if (pluginIt == mLoadedPlugins.end()) {
            return unexpected(makePluginError("plugin is not loaded: " + pluginName, CommonErrorCode::NotFound));
        }
        if (pluginName == CorePluginName || pluginIt->second->isBuiltin()) {
            return unexpected(makePluginError("CloverCore cannot be reloaded", CommonErrorCode::Unsupported));
        }
        js     = std::dynamic_pointer_cast<Plugin::JsPlugin>(pluginIt->second);
        native = std::dynamic_pointer_cast<Plugin::NativePlugin>(pluginIt->second);
        mixed  = std::dynamic_pointer_cast<Plugin::MixedPlugin>(pluginIt->second);
        if (!js && !native && !mixed) {
            return unexpected(makePluginError(pluginName + " only JS, native, and mixed plugins support reload",
                                              CommonErrorCode::Unsupported));
        }
        if (pluginIt->second->state() != Plugin::PluginState::Loaded) {
            return unexpected(makePluginError(pluginName + " is not in Loaded state", CommonErrorCode::InvalidState));
        }
        for (auto const& [otherName, otherPlugin]: mLoadedPlugins) {
            if (otherName != pluginName && Resolver::manifestDependsOn(otherPlugin->manifest(), pluginName)) {
                return unexpected(makePluginError(
                        std::format("{} cannot be reloaded because {} depends on it", pluginName, otherName),
                        CommonErrorCode::InvalidState));
            }
        }
        if (native && !native->hasUnloadHandler()) {
            return unexpected(
                    makePluginError(pluginName + " does not support hot reload because it defines no unload()",
                                    CommonErrorCode::Unsupported));
        }
        if (mixed && !mixed->isUnloadable()) {
            return unexpected(makePluginError(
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

auto PluginRuntime::reloadJsPlugin(std::shared_ptr<Plugin::JsPlugin> const& plugin) -> Expected<void> {
    const std::string name(plugin->name());
    const auto        directory = plugin->directory();

    if (!Platform::NodeEnvironment::isRunnable() || !mJs->isReady()) {
        return unexpected(
                makePluginError(name + " cannot reload while JS runtime is not ready", CommonErrorCode::Inactive));
    }

    auto parsed = Resolver::loadParsedManifest(directory);
    if (!parsed) {
        return unexpected(
                makePluginError(name + " manifest error: " + parsed.error().message, CommonErrorCode::ParseFailed));
    }
    if (parsed->manifest.type != "js") {
        return unexpected(makePluginError(name + " is no longer a JS plugin; unload it and load it again",
                                          CommonErrorCode::Unsupported));
    }
    if (parsed->manifest.name != name) {
        return unexpected(makePluginError(std::format("{} manifest name changed to '{}'; unload it and load it again",
                                                      name,
                                                      parsed->manifest.name),
                                          CommonErrorCode::Unsupported));
    }
    {
        std::lock_guard lock(mMutex);
        if (auto valid = validateHotManifest(parsed->manifest, mLoadedPlugins, name); !valid) {
            return unexpected(valid.error());
        }
    }

    auto built = makeJsPlugin(std::move(parsed->manifest), directory);
    if (!built) {
        return unexpected(makePluginError(name + ": " + built.error().message, CommonErrorCode::NotFound));
    }
    auto refreshed = std::move(built.value());
    refreshed->setState(Plugin::PluginState::Loading);

    if (auto scheduled = mJs->enqueue(refreshed); !scheduled) {
        return unexpected(makePluginError(name + " failed to schedule: " + scheduled.error().message));
    }

    if (auto result = mJs->reloadPlugin(name); !result) {
        {
            std::lock_guard lock(mMutex);
            plugin->setState(Plugin::PluginState::Failed);
            refreshed->setState(Plugin::PluginState::Failed);
            mLoadedPlugins.erase(name);
            std::erase(mLoadOrder, name);
        }
        mJs->forget(name);
        return unexpected(
                makePluginError(name + " reload failed: " + result.error().message, CommonErrorCode::CallbackFailed));
    }

    {
        std::lock_guard lock(mMutex);
        refreshed->setState(Plugin::PluginState::Loaded);
        mLoadedPlugins.insert_or_assign(name, refreshed);
        mManifests.insert_or_assign(name, ManifestEntry{refreshed->manifest(), directory, {}});
    }
    logInfo(name + " reloaded");
    return {};
}

auto PluginRuntime::reloadNativePlugin(std::shared_ptr<Plugin::NativePlugin> const& plugin) -> Expected<void> {
    const std::string name(plugin->name());
    const auto        directory = plugin->directory();

    auto manifest = Resolver::loadManifest(directory);
    if (!manifest) {
        return unexpected(
                makePluginError(name + " manifest error: " + manifest.error().message, CommonErrorCode::ParseFailed));
    }
    if (manifest->type != "native") {
        return unexpected(makePluginError(name + " is no longer a native plugin; unload it and load it again",
                                          CommonErrorCode::Unsupported));
    }
    {
        std::lock_guard lock(mMutex);
        if (auto valid = validateHotManifest(*manifest, mLoadedPlugins, name); !valid) {
            return unexpected(valid.error());
        }
    }

    if (auto torn = teardownPlugin(plugin, TeardownMode::HotUnload); !torn) {
        return unexpected(torn.error());
    }
    auto loaded = loadNativePlugin(std::move(manifest.value()), directory);
    if (!loaded) {
        return unexpected(
                makePluginError(name + " reload failed and the plugin stays unloaded: " + loaded.error().message,
                                CommonErrorCode::CallbackFailed));
    }
    commitNativePlugin(loaded.value());
    logInfo(name + " reloaded");
    return {};
}

auto PluginRuntime::loadMixedPlugin(const Plugin::Manifest&      manifest,
                                    std::vector<SubPluginSpec>   subPlugins,
                                    std::filesystem::path const& directory,
                                    const bool                   silentLog,
                                    bool* const                  outTouchesView) -> Expected<void> {
    const std::string name        = manifest.name;
    const auto        activeSpecs = activePlatformUnits(subPlugins);
    if (activeSpecs.empty()) {
        return unexpected(
                makePluginError(name + " has no sub-plugins supporting this platform", CommonErrorCode::Unsupported));
    }

    std::map<std::string, std::shared_ptr<Plugin::JsPlugin>, std::less<>>     preparedJsById;
    std::map<std::string, std::shared_ptr<Plugin::PluginLoader>, std::less<>> preparedLoadersById;
    bool                                                                      touchesView = false;

    for (auto const& spec: activeSpecs) {
        if (spec.type == "native") {
            if (auto validEntry = validateNativeEntry(spec.entry, directory); !validEntry) {
                return unexpected(
                        makePluginError(std::format("{} unit '{}': {}", name, spec.id, validEntry.error().message),
                                        CommonErrorCode::NotFound));
            }
        } else if (spec.type == "js") {
            if (!Platform::NodeEnvironment::isRunnable() || !mJs->isReady()) {
                return unexpected(makePluginError(name + " cannot load JS sub-plugin before JS runtime is ready",
                                                  CommonErrorCode::Inactive));
            }
            auto built = makeJsPlugin(makeUnitManifest(manifest, spec), directory);
            if (!built) {
                return unexpected(makePluginError(std::format("{} unit '{}': {}", name, spec.id, built.error().message),
                                                  CommonErrorCode::NotFound));
            }
            const auto ownerKey = Plugin::Detail::makeUnitOwnerKey(name, spec.id);
            Plugin::Detail::setOwnerKey(built.value().get(), ownerKey);
            touchesView = touchesView || built.value()->preloadEntry().has_value() ||
                          built.value()->rendererEntry().has_value();
            preparedJsById.emplace(spec.id, std::move(built.value()));
        } else {
            const auto                            category = categoryOf(spec.type);
            std::shared_ptr<Plugin::PluginLoader> loader;
            {
                std::lock_guard lock(mMutex);
                loader = findLoaderLocked(category);
            }
            if (!loader) {
                return unexpected(makePluginError(
                        std::format("{} unit '{}': no loader registered for type '{}'", name, spec.id, category),
                        CommonErrorCode::NotFound));
            }
            if (!loader->supportsSubPlugin()) {
                return unexpected(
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

    auto mixed = std::make_shared<Plugin::MixedPlugin>(manifest, directory, /*unloadable*/ true);
    mixed->setState(Plugin::PluginState::Loading);
    {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.emplace(name, mixed);
        mLoadOrder.emplace_back(name);
    }

    const auto rollback = [&](std::string const& reason, const CommonErrorCode code) -> Expected<void> {
        for (auto const& unit: std::views::reverse(mixed->mSubPlugins)) {
            if (unit && unit->state() == Plugin::PluginState::Loaded) {
                (void) teardownUnit(unit, Plugin::Detail::ownerKeyOf(*unit), TeardownMode::BulkUnload);
            }
        }
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.erase(name);
            std::erase(mLoadOrder, name);
            mixed->setState(Plugin::PluginState::Failed);
        }
        return unexpected(makePluginError(reason, code));
    };

    bool unloadable = true;
    for (auto const& spec: activeSpecs) {
        const auto ownerKey = Plugin::Detail::makeUnitOwnerKey(name, spec.id);
        if (spec.type == "native") {
            auto loaded = loadNativeUnit(makeUnitManifest(manifest, spec), directory, ownerKey);
            if (!loaded) {
                return rollback(std::format("{} unit '{}' load failed: {}", name, spec.id, loaded.error().message),
                                CommonErrorCode::CallbackFailed);
            }
            loaded.value()->setState(Plugin::PluginState::Loaded);
            unloadable = unloadable && loaded.value()->hasUnloadHandler();
            mixed->mSubPlugins.push_back(loaded.value());
        } else if (spec.type == "js") {
            auto jsUnit = preparedJsById.at(spec.id);
            jsUnit->setState(Plugin::PluginState::Loading);
            if (auto scheduled = mJs->enqueue(jsUnit); !scheduled) {
                return rollback(
                        std::format("{} unit '{}' failed to schedule: {}", name, spec.id, scheduled.error().message),
                        CommonErrorCode::OperationFailed);
            }
            if (auto loaded = mJs->loadPlugin(ownerKey); !loaded) {
                mJs->forget(ownerKey);
                jsUnit->setState(Plugin::PluginState::Failed);
                return rollback(std::format("{} unit '{}' load failed: {}", name, spec.id, loaded.error().message),
                                CommonErrorCode::CallbackFailed);
            }
            jsUnit->setState(Plugin::PluginState::Loaded);
            mixed->mSubPlugins.push_back(std::move(jsUnit));
        } else {
            auto        unitManifest = makeUnitManifest(manifest, spec);
            auto        desc         = makeUnitDescriptor(name, ownerKey, directory, unitManifest, spec);
            const auto& loader       = preparedLoadersById.at(spec.id);
            if (auto loaded = loader->loadUnit(desc); !loaded) {
                return rollback(std::format("{} unit '{}' load failed: {}", name, spec.id, loaded.error().message),
                                CommonErrorCode::CallbackFailed);
            }
            auto extUnit = std::make_shared<Plugin::Plugin>(std::move(unitManifest), /*unloadable*/ true);
            Plugin::Detail::setOwnerKey(extUnit.get(), ownerKey);
            extUnit->setState(Plugin::PluginState::Loaded);
            {
                std::lock_guard lock(mMutex);
                mExternalUnits.insert_or_assign(ownerKey, std::move(desc));
            }
            mixed->mSubPlugins.push_back(std::move(extUnit));
        }
    }

    {
        std::lock_guard lock(mMutex);
        mixed->setUnloadable(unloadable);
        mixed->setState(Plugin::PluginState::Loaded);
        mManifests.insert_or_assign(name, ManifestEntry{mixed->manifest(), directory, std::move(subPlugins)});
    }
    if (!silentLog) {
        logInfo("Loaded " + pluginLabel(name, mixed->manifest().version));
    }
    return {};
}

auto PluginRuntime::reloadMixedPlugin(std::shared_ptr<Plugin::MixedPlugin> const& plugin) -> Expected<void> {
    const std::string name(plugin->name());
    const auto        directory = plugin->directory();

    auto parsed = Resolver::loadParsedManifest(directory);
    if (!parsed) {
        return unexpected(
                makePluginError(name + " manifest error: " + parsed.error().message, CommonErrorCode::ParseFailed));
    }
    if (parsed->manifest.type != "mixed") {
        return unexpected(makePluginError(name + " is no longer a mixed plugin; unload it and load it again",
                                          CommonErrorCode::Unsupported));
    }
    if (parsed->manifest.name != name) {
        return unexpected(makePluginError(std::format("{} manifest name changed to '{}'; unload it and load it again",
                                                      name,
                                                      parsed->manifest.name),
                                          CommonErrorCode::Unsupported));
    }
    {
        std::lock_guard lock(mMutex);
        if (auto valid = validateHotManifest(parsed->manifest, mLoadedPlugins, name); !valid) {
            return unexpected(valid.error());
        }
    }

    const auto activeSpecs = activePlatformUnits(parsed->subPlugins);
    if (activeSpecs.empty()) {
        return unexpected(
                makePluginError(name + " has no sub-plugins supporting this platform", CommonErrorCode::Unsupported));
    }
    for (auto const& spec: activeSpecs) {
        if (spec.type == "native") {
            if (auto validEntry = validateNativeEntry(spec.entry, directory); !validEntry) {
                return unexpected(
                        makePluginError(std::format("{} unit '{}': {}", name, spec.id, validEntry.error().message),
                                        CommonErrorCode::NotFound));
            }
        } else if (spec.type == "js") {
            if (!Platform::NodeEnvironment::isRunnable() || !mJs->isReady()) {
                return unexpected(makePluginError(name + " cannot reload JS sub-plugin while JS runtime is not ready",
                                                  CommonErrorCode::Inactive));
            }
            if (auto built = makeJsPlugin(makeUnitManifest(parsed->manifest, spec), directory); !built) {
                return unexpected(makePluginError(std::format("{} unit '{}': {}", name, spec.id, built.error().message),
                                                  CommonErrorCode::NotFound));
            }
        } else {
            const auto                            category = categoryOf(spec.type);
            std::shared_ptr<Plugin::PluginLoader> loader;
            {
                std::lock_guard lock(mMutex);
                loader = findLoaderLocked(category);
            }
            if (!loader) {
                return unexpected(makePluginError(
                        std::format("{} unit '{}': no loader registered for type '{}'", name, spec.id, category),
                        CommonErrorCode::NotFound));
            }
            if (!loader->supportsSubPlugin()) {
                return unexpected(
                        makePluginError(std::format("{} unit '{}': loader '{}' does not support mixed sub-plugins",
                                                    name,
                                                    spec.id,
                                                    category),
                                        CommonErrorCode::Unsupported));
            }
        }
    }

    const bool oldTouchesView = Resolver::pluginTouchesView(*plugin);

    if (auto torn = teardownPlugin(plugin, TeardownMode::HotUnload); !torn) {
        return unexpected(torn.error());
    }

    bool newTouchesView = false;
    auto loaded = loadMixedPlugin(parsed->manifest, std::move(parsed->subPlugins), directory, true, &newTouchesView);
    if (!Host::isHeadless() && (oldTouchesView || (loaded && newTouchesView)) &&
        Platform::NodeEnvironment::isRunnable() && mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }
    if (!loaded) {
        return unexpected(
                makePluginError(name + " reload failed and the plugin stays unloaded: " + loaded.error().message,
                                CommonErrorCode::CallbackFailed));
    }
    logInfo(name + " reloaded");
    return {};
}

auto PluginRuntime::loadPlugin(std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    auto guard                        = LifecycleGuard::acquire(
            *this, LifecycleOperation::Loading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
    }

    if (externalLoader) {
        Plugin::Manifest manifest;
        {
            std::lock_guard lock(mMutex);
            if (mLoadedPlugins.contains(pluginName)) {
                return unexpected(makePluginError(pluginName + " is already loaded", CommonErrorCode::AlreadyExists));
            }
            const auto it = mManifests.find(pluginName);
            if (it == mManifests.end()) {
                return unexpected(makePluginError("unknown plugin: " + pluginName, CommonErrorCode::NotFound));
            }
            if (Resolver::isPluginDirectoryDisabled(it->second.directory)) {
                return unexpected(
                        makePluginError(pluginName + " is disabled (.disabled)", CommonErrorCode::InvalidState));
            }
            manifest = it->second.manifest;
            if (auto valid = validateHotManifest(manifest, mLoadedPlugins); !valid) {
                return unexpected(valid.error());
            }
        }
        if (auto result = externalLoader->load(pluginName); !result) {
            return unexpected(makePluginError(pluginName + " load failed: " + result.error().message,
                                              CommonErrorCode::CallbackFailed));
        }
        auto plugin = std::make_shared<Plugin::Plugin>(std::move(manifest), /*unloadable*/ true);
        plugin->setState(Plugin::PluginState::Loaded);
        std::string label = pluginLabel(plugin->name(), plugin->manifest().version);
        {
            std::lock_guard lock(mMutex);
            mLoadedPlugins.emplace(pluginName, plugin);
            mLoadOrder.emplace_back(pluginName);
        }
        logInfo("Loaded " + label);
        return {};
    }

    if (pluginName.empty() || pluginName == "." || pluginName == ".." || pluginName.find('/') != std::string::npos ||
        pluginName.find('\\') != std::string::npos || pluginName.find(':') != std::string::npos ||
        pluginName.find(Plugin::Detail::kSubUnitSeparator) != std::string::npos) {
        return unexpected(makePluginError("invalid plugin name: " + pluginName, CommonErrorCode::InvalidArgument));
    }

    std::filesystem::path                pluginsDirectory;
    std::optional<std::filesystem::path> knownDirectory;
    {
        std::lock_guard lock(mMutex);
        if (mLoadedPlugins.contains(pluginName)) {
            return unexpected(makePluginError(pluginName + " is already loaded", CommonErrorCode::AlreadyExists));
        }
        pluginsDirectory = mPluginsDirectory;
        if (const auto it = mManifests.find(pluginName); it != mManifests.end()) {
            knownDirectory = it->second.directory;
        }
    }

    std::error_code directoryEc;
    const auto      normalizedPluginsDir = std::filesystem::absolute(pluginsDirectory, directoryEc).lexically_normal();
    if (directoryEc) {
        return unexpected(makePluginError(pluginName + " invalid plugins directory: " + directoryEc.message(),
                                          CommonErrorCode::InvalidArgument));
    }
    const auto candidateDir    = knownDirectory ? *knownDirectory : (normalizedPluginsDir / pluginName);
    const auto pluginDirectory = std::filesystem::absolute(candidateDir, directoryEc).lexically_normal();
    if (directoryEc || !CloverNT::Utils::System::IsPathInside(pluginDirectory, normalizedPluginsDir) ||
        pluginDirectory == normalizedPluginsDir) {
        return unexpected(
                makePluginError(pluginName + " resolves outside plugins directory", CommonErrorCode::InvalidArgument));
    }
    if (Resolver::isPluginDirectoryDisabled(pluginDirectory)) {
        return unexpected(makePluginError(pluginName + " is disabled (.disabled)", CommonErrorCode::InvalidState));
    }
    auto parsedResult = Resolver::loadParsedManifest(pluginDirectory);
    if (!parsedResult) {
        return unexpected(makePluginError(pluginName + " manifest error: " + parsedResult.error().message,
                                          CommonErrorCode::ParseFailed));
    }
    auto manifest   = std::move(parsedResult->manifest);
    auto subPlugins = std::move(parsedResult->subPlugins);
    if (manifest.type != "js" && manifest.type != "native" && manifest.type != "mixed") {
        return unexpected(makePluginError(pluginName + " only JS, native, and mixed plugins support hot load",
                                          CommonErrorCode::Unsupported));
    }

    {
        std::lock_guard lock(mMutex);
        if (mLoadedPlugins.contains(manifest.name)) {
            return unexpected(makePluginError(manifest.name + " is already loaded", CommonErrorCode::AlreadyExists));
        }
        if (auto valid = validateHotManifest(manifest, mLoadedPlugins); !valid) {
            return unexpected(valid.error());
        }
    }

    if (manifest.type == "mixed") {
        bool touchesView = false;
        auto loaded      = loadMixedPlugin(manifest, std::move(subPlugins), pluginDirectory, false, &touchesView);
        if (loaded && !Host::isHeadless() && touchesView && Platform::NodeEnvironment::isRunnable() && mJs->isReady() &&
            !mJs->hasLifecycleHook()) {
            mJs->reloadWindows();
        }
        return loaded;
    }

    if (manifest.type == "native") {
        auto loaded = loadNativePlugin(std::move(manifest), pluginDirectory);
        if (!loaded) {
            return unexpected(makePluginError(pluginName + " load failed: " + loaded.error().message,
                                              CommonErrorCode::CallbackFailed));
        }
        commitNativePlugin(loaded.value());
        logInfo("Loaded " + pluginLabel(pluginName, loaded.value()->manifest().version));
        return {};
    }

    auto built = makeJsPlugin(std::move(manifest), pluginDirectory);
    if (!built) {
        return unexpected(makePluginError(pluginName + ": " + built.error().message, CommonErrorCode::NotFound));
    }
    auto plugin = built.value();
    plugin->setState(Plugin::PluginState::Loading);
    {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.emplace(pluginName, plugin);
        mLoadOrder.emplace_back(pluginName);
    }
    if (auto scheduled = mJs->enqueue(plugin); !scheduled) {
        std::lock_guard lock(mMutex);
        mLoadedPlugins.erase(pluginName);
        std::erase(mLoadOrder, pluginName);
        return unexpected(makePluginError(pluginName + " failed to schedule: " + scheduled.error().message));
    }

    auto result = mJs->loadPlugin(pluginName);
    {
        std::lock_guard lock(mMutex);
        if (result) {
            plugin->setState(Plugin::PluginState::Loaded);
            mManifests.insert_or_assign(pluginName, ManifestEntry{plugin->manifest(), pluginDirectory, {}});
        } else {
            plugin->setState(Plugin::PluginState::Failed);
            mLoadedPlugins.erase(pluginName);
            std::erase(mLoadOrder, pluginName);
        }
    }
    if (!result) {
        mJs->forget(pluginName);
        return unexpected(makePluginError(pluginName + " load failed: " + result.error().message,
                                          CommonErrorCode::CallbackFailed));
    }
    if (!Host::isHeadless() && Resolver::pluginTouchesView(*plugin) && Platform::NodeEnvironment::isRunnable() &&
        mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }
    logInfo("Loaded " + pluginLabel(plugin->name(), plugin->manifest().version));
    return {};
}

bool PluginRuntime::isPluginDisabled(const std::string_view name) const {
    auto [externalLoader, pluginName] = resolveRoute(name);
    (void) externalLoader;
    const auto dir = resolveManagedPluginDirectory(pluginName);
    return dir.has_value() && Resolver::isPluginDirectoryDisabled(*dir);
}

auto PluginRuntime::enablePlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    (void) externalLoader;
    auto dirRes = resolveManagedPluginDirectory(pluginName);
    if (!dirRes) {
        return unexpected(dirRes.error());
    }
    const auto      markerPath = *dirRes / Resolver::DisabledMarkerFile;
    std::error_code ec;
    if (std::filesystem::exists(markerPath, ec)) {
        std::filesystem::remove(markerPath, ec);
        if (ec) {
            return unexpected(
                    makePluginError("failed to remove .disabled marker for " + pluginName + ": " + ec.message(),
                                    CommonErrorCode::OperationFailed));
        }
    }
    if (const auto loadedPlugin = getPlugin(pluginName); loadedPlugin != nullptr) {
        logInfo(pluginName + " re-enabled (.disabled removed)");
        return {};
    }
    return loadPlugin(name);
}

auto PluginRuntime::disablePlugin(const std::string_view name) -> Expected<void> {
    auto [externalLoader, pluginName] = resolveRoute(name);
    (void) externalLoader;
    auto dirRes = resolveManagedPluginDirectory(pluginName);
    if (!dirRes) {
        return unexpected(dirRes.error());
    }
    const auto      markerPath = *dirRes / Resolver::DisabledMarkerFile;
    std::error_code ec;
    const bool      alreadyExisted = std::filesystem::exists(markerPath, ec) && !ec;
    if (!alreadyExisted) {
        std::ofstream marker(markerPath, std::ios::binary | std::ios::trunc);
        if (!marker) {
            return unexpected(makePluginError("failed to create .disabled marker for " + pluginName,
                                              CommonErrorCode::OperationFailed));
        }
    }
    if (const auto loadedPlugin = getPlugin(pluginName); loadedPlugin != nullptr) {
        const auto native       = std::dynamic_pointer_cast<Plugin::NativePlugin>(loadedPlugin);
        const bool canHotUnload = native ? native->hasUnloadHandler() : loadedPlugin->isUnloadable();
        if (!canHotUnload) {
            logInfo(pluginName + " disabled (.disabled created; takes effect on next launch)");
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
    logInfo(pluginName + " disabled");
    return {};
}

auto PluginRuntime::unloadAll() -> Expected<void> {
    return unloadLoadedPlugins();
}

auto PluginRuntime::unloadLoadedPlugins() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::Unloading, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
    }
    return unloadLoadedPluginsImpl(TeardownMode::BulkUnload);
}

auto PluginRuntime::unloadForProcessExit() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::ShuttingDown, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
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
        if (it == CorePluginName) {
            continue;
        }
        std::shared_ptr<Plugin::Plugin> plugin;
        {
            std::lock_guard lock(mMutex);
            const auto      pluginIt = mLoadedPlugins.find(it);
            if (pluginIt == mLoadedPlugins.end()) {
                continue;
            }
            plugin = pluginIt->second;
        }

        const bool touchesView = !finalShutdown && Resolver::pluginTouchesView(*plugin);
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

    if (!finalShutdown && anyUnloadedTouchesView && !Host::isHeadless() && Platform::NodeEnvironment::isRunnable() &&
        mJs->isReady() && !mJs->hasLifecycleHook()) {
        mJs->reloadWindows();
    }

    {
        std::lock_guard lock(mMutex);
        mConfiguredPluginsLoaded = false;
        mHasFailedUnload         = !finalShutdown && anyFailed;
    }

    if (!errors.empty()) {
        return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::OperationFailed, joinErrors(errors)));
    }
    return {};
}

auto PluginRuntime::clearState() -> Expected<void> {
    auto guard = LifecycleGuard::acquire(
            *this, LifecycleOperation::ShuttingDown, "Plugin runtime is already performing a lifecycle operation");
    if (!guard) {
        return unexpected(guard.error());
    }

    {
        std::lock_guard lock(mMutex);
        if (!mInitialized) {
            return {};
        }
    }

    const auto mode =
            Utils::System::isProcessShuttingDown() ? TeardownMode::ProcessExit : TeardownMode::RuntimeShutdown;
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
    Storage::PluginStorage::closeAll();
    Storage::PluginStorage::clearManifestDefaultBackends();
    return unloadResult;
}

} // namespace CloverNT::Core::Modules

namespace CloverNT::Plugin {
namespace {

    Expected<Core::Modules::ModuleRef<Core::Modules::PluginRuntime>> pluginRuntimeModule() {
        return Core::Modules::Manager::getInstance().requireModule<Core::Modules::PluginRuntime>();
    }

} // namespace

PluginManager::PluginManager() = default;

PluginManager::~PluginManager() = default;

PluginManager& PluginManager::getInstance() {
    static PluginManager instance;
    return instance;
}

std::shared_ptr<Plugin> PluginManager::getPlugin(const std::string_view name) {
    const auto runtime = pluginRuntimeModule();
    return runtime ? runtime->get().getPlugin(name) : nullptr;
}

std::shared_ptr<Plugin> PluginManager::currentPlugin() {
    const auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return nullptr;
    }
    if (auto scoped = Core::Modules::PluginRuntime::currentPlugin()) {
        return scoped;
    }
    return runtime->get().getPlugin(CorePluginName);
}

std::vector<std::shared_ptr<Plugin>> PluginManager::plugins() {
    const auto runtime = pluginRuntimeModule();
    return runtime ? runtime->get().plugins() : std::vector<std::shared_ptr<Plugin>>{};
}

std::vector<PluginListing> PluginManager::scan() {
    const auto runtime = pluginRuntimeModule();
    return runtime ? runtime->get().scan() : std::vector<PluginListing>{};
}

auto PluginManager::unloadPlugin(const std::string_view name) -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().unloadPlugin(name);
}

auto PluginManager::loadPlugin(const std::string_view name) -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().loadPlugin(name);
}

auto PluginManager::reloadPlugin(const std::string_view name) -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().reloadPlugin(name);
}

auto PluginManager::enablePlugin(const std::string_view name) -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().enablePlugin(name);
}

auto PluginManager::disablePlugin(const std::string_view name) -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().disablePlugin(name);
}

bool PluginManager::isPluginDisabled(const std::string_view name) {
    const auto runtime = pluginRuntimeModule();
    return runtime ? runtime->get().isPluginDisabled(name) : false;
}

auto PluginManager::unloadAllPlugins() -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().unloadAll();
}

auto PluginManager::rescan() -> Expected<std::size_t> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().rescan();
}

auto PluginManager::registerLoader(std::shared_ptr<PluginLoader> loader) -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().registerLoader(std::move(loader));
}

auto PluginManager::unregisterLoader(const std::string_view id) -> Expected<void> {
    auto runtime = pluginRuntimeModule();
    if (!runtime) {
        return unexpected(runtime.error());
    }
    return runtime->get().unregisterLoader(id);
}

} // namespace CloverNT::Plugin
