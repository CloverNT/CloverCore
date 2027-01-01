#pragma once

#include <CloverNT/API/Plugin/Manifest.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Subsystems/ISubsystem.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Plugin {
class JsPlugin;
class MixedPlugin;
class NativePlugin;
} // namespace CloverNT::Plugin

namespace CloverNT::Core::Platform {
struct EnvironmentContext;
} // namespace CloverNT::Core::Platform

namespace CloverNT::Core::JsHost {
class JsRuntime;
} // namespace CloverNT::Core::JsHost

namespace CloverNT::Core::Plugin {

class PluginRuntime final : public Subsystems::ISubsystem {
public:
    struct SubPluginSpec {
        std::string                                      id;
        std::string                                      type;
        std::string                                      entry;
        std::optional<std::string>                       preloadEntry;
        std::optional<std::string>                       rendererEntry;
        std::optional<CloverNT::Plugin::RendererOptions> rendererOptions;
        std::optional<std::string>                       format;
        std::optional<std::string>                       platform;
        std::vector<std::string>                         environments;
        std::map<std::string, std::string, std::less<>>  extraInfo;
    };

    struct ManifestEntry {
        CloverNT::Plugin::Manifest manifest;
        std::filesystem::path      directory;
        std::vector<SubPluginSpec> subPlugins;
    };

    PluginRuntime();
    ~PluginRuntime() override;

    PluginRuntime(PluginRuntime const&)            = delete;
    PluginRuntime& operator=(PluginRuntime const&) = delete;

    [[nodiscard]] auto onLoad() -> Expected<void> override;
    [[nodiscard]] auto onUnload() -> Expected<void> override;
    [[nodiscard]] auto onEnable() -> Expected<void> override;
    [[nodiscard]] auto onDisable() -> Expected<void> override;

    [[nodiscard]] auto        getPlugin(std::string_view name) const -> std::shared_ptr<CloverNT::Plugin::Plugin>;
    [[nodiscard]] static auto currentPlugin() -> std::shared_ptr<CloverNT::Plugin::Plugin>;
    [[nodiscard]] auto        plugins() const -> std::vector<std::shared_ptr<CloverNT::Plugin::Plugin>>;
    [[nodiscard]] auto        loadedPluginManifests() const -> std::vector<CloverNT::Plugin::Manifest>;
    [[nodiscard]] auto        scan() const -> std::vector<CloverNT::Plugin::PluginListing>;

    [[nodiscard]] auto unloadPlugin(std::string_view name) -> Expected<void>;
    [[nodiscard]] auto loadPlugin(std::string_view name) -> Expected<void>;
    [[nodiscard]] auto reloadPlugin(std::string_view name) -> Expected<void>;
    [[nodiscard]] auto enablePlugin(std::string_view name) -> Expected<void>;
    [[nodiscard]] auto disablePlugin(std::string_view name) -> Expected<void>;
    [[nodiscard]] bool isPluginDisabled(std::string_view name) const;
    [[nodiscard]] auto unloadAll() -> Expected<void>;
    [[nodiscard]] auto unloadForProcessExit() -> Expected<void>;

    [[nodiscard]] auto rescan() -> Expected<std::size_t>;

    [[nodiscard]] auto registerLoader(std::shared_ptr<CloverNT::Plugin::PluginLoader> loader) -> Expected<void>;
    [[nodiscard]] auto unregisterLoader(std::string_view id) -> Expected<void>;

    void               attachJsEnvironment(const Platform::EnvironmentContext& environment);
    void               detachJsEnvironment();
    void               driveQueuedJsPlugins();
    [[nodiscard]] auto jsRuntime() const noexcept -> JsHost::JsRuntime* {
        return mJs.get();
    }

private:
    enum class TeardownMode { HotUnload, BulkUnload, RuntimeShutdown, ProcessExit };

    void notifyPluginUnloaded(std::string_view logicalPluginName);

    [[nodiscard]] auto teardownUnit(std::shared_ptr<CloverNT::Plugin::Plugin> const& unit,
                                    std::string_view                                 ownerKey,
                                    TeardownMode                                     mode,
                                    bool* outCommitted = nullptr) -> Expected<void>;
    [[nodiscard]] auto teardownMixedPlugin(std::shared_ptr<CloverNT::Plugin::MixedPlugin> const& mixed,
                                           TeardownMode mode) -> Expected<void>;
    [[nodiscard]] auto teardownPlugin(std::shared_ptr<CloverNT::Plugin::Plugin> const& plugin, TeardownMode mode)
            -> Expected<void>;
    [[nodiscard]] auto loadNativeUnit(CloverNT::Plugin::Manifest   manifest,
                                      std::filesystem::path const& directory,
                                      std::string_view             ownerKey)
            -> Expected<std::shared_ptr<CloverNT::Plugin::NativePlugin>>;
    [[nodiscard]] auto loadNativePlugin(CloverNT::Plugin::Manifest manifest, std::filesystem::path const& directory)
            -> Expected<std::shared_ptr<CloverNT::Plugin::NativePlugin>>;
    [[nodiscard]] auto reloadNativePlugin(std::shared_ptr<CloverNT::Plugin::NativePlugin> const& plugin)
            -> Expected<void>;
    [[nodiscard]] auto reloadJsPlugin(std::shared_ptr<CloverNT::Plugin::JsPlugin> const& plugin) -> Expected<void>;
    void               commitNativePlugin(std::shared_ptr<CloverNT::Plugin::NativePlugin> const& plugin);
    [[nodiscard]] auto loadMixedPlugin(const CloverNT::Plugin::Manifest& manifest,
                                       std::vector<SubPluginSpec>        subPlugins,
                                       std::filesystem::path const&      directory,
                                       bool                              silentLog      = false,
                                       bool*                             outTouchesView = nullptr) -> Expected<void>;
    [[nodiscard]] auto reloadMixedPlugin(std::shared_ptr<CloverNT::Plugin::MixedPlugin> const& plugin)
            -> Expected<void>;
    void               settlePendingMixedBoot(std::string const& pluginName);
    void               syncRendererNativeLibsLocked() const;
    void               syncRendererNativeLibs() const;
    [[nodiscard]] auto initializeState() -> Expected<void>;
    [[nodiscard]] auto loadConfiguredPlugins() -> Expected<void>;
    [[nodiscard]] auto unloadLoadedPlugins() -> Expected<void>;
    [[nodiscard]] auto unloadLoadedPluginsImpl(TeardownMode mode) -> Expected<void>;
    [[nodiscard]] auto clearState() -> Expected<void>;

    void onJsPluginResult(std::string_view name, bool ok, std::string_view error);
    void onJsPluginsDone();

    [[nodiscard]] auto resolveRoute(std::string_view name) const
            -> std::pair<std::shared_ptr<CloverNT::Plugin::PluginLoader>, std::string>;
    [[nodiscard]] auto resolveManagedPluginDirectory(std::string_view pluginName) const
            -> Expected<std::filesystem::path>;
    [[nodiscard]] auto findLoaderLocked(std::string_view id) const -> std::shared_ptr<CloverNT::Plugin::PluginLoader>;
    void               drainPendingExternal();
    [[nodiscard]] static auto makePluginError(std::string     message,
                                              CommonErrorCode code = CommonErrorCode::OperationFailed) -> Error;

    enum class LifecycleOperation {
        None,
        Loading,
        Unloading,
        ShuttingDown,
    };

    class LifecycleGuard final {
    public:
        static auto acquire(PluginRuntime& runtime, LifecycleOperation operation, std::string_view busyMessage)
                -> Expected<LifecycleGuard>;

        LifecycleGuard(LifecycleGuard const&)            = delete;
        LifecycleGuard& operator=(LifecycleGuard const&) = delete;

        LifecycleGuard(LifecycleGuard&& other) noexcept;
        auto operator=(LifecycleGuard&& other) noexcept -> LifecycleGuard&;
        ~LifecycleGuard();

    private:
        explicit LifecycleGuard(PluginRuntime& runtime) noexcept : mRuntime(&runtime) {}
        void release() noexcept;

        PluginRuntime* mRuntime{};
    };

    [[nodiscard]] static auto lifecycleOperationName(LifecycleOperation operation) noexcept -> std::string_view;

    class LoadReporter {
    public:
        void reset();
        void ensureHeader();
        void recordLoaded(std::string_view label);
        void recordFailed(std::string_view name, std::string_view reason);
        void finish();

    private:
        std::mutex mMutex;
        int        mLoaded{};
        bool       mHeaderPrinted{};
        bool       mSummaryPrinted{};
    };

    std::unique_ptr<JsHost::JsRuntime>                                            mJs;
    mutable std::mutex                                                            mMutex;
    std::filesystem::path                                                         mCoreDirectory;
    std::filesystem::path                                                         mPluginsDirectory;
    std::map<std::string, std::shared_ptr<CloverNT::Plugin::Plugin>, std::less<>> mLoadedPlugins;
    std::map<std::string, ManifestEntry, std::less<>>                             mManifests;
    std::vector<std::string>                                                      mLoadOrder;
    LifecycleOperation mLifecycleOperation{LifecycleOperation::None};
    bool               mInitialized{};
    bool               mConfiguredPluginsLoaded{};
    bool               mHasFailedUnload{};
    int                mJsPending{};
    LoadReporter       mReporter;

    struct PendingExternal {
        std::string                                           name;
        std::string                                           loaderId;
        std::filesystem::path                                 directory;
        std::optional<CloverNT::Plugin::PluginUnitDescriptor> unit;
        std::shared_ptr<CloverNT::Plugin::Plugin>             unitPlugin;
    };
    struct PendingMixedBoot {
        std::shared_ptr<CloverNT::Plugin::MixedPlugin> mixed;
        std::size_t                                    remainingJsUnits{};
        std::size_t                                    remainingExternalUnits{};
        bool                                           unloadable{true};
        bool                                           failed{false};
        std::string                                    failureReason;
    };
    std::vector<PendingExternal>                                               mPendingExternal;
    std::map<std::string, PendingMixedBoot, std::less<>>                       mPendingMixed;
    std::map<std::string, std::string, std::less<>>                            mPendingMixedJsUnits;
    std::map<std::string, CloverNT::Plugin::PluginUnitDescriptor, std::less<>> mExternalUnits;
    std::vector<std::shared_ptr<CloverNT::Plugin::PluginLoader>>               mLoaders;
    std::atomic<std::uint64_t>                                                 mNextRendererGeneration{1};
    std::uint64_t                                                              mRendererConfigRpcId{0};
};

} // namespace CloverNT::Core::Plugin
