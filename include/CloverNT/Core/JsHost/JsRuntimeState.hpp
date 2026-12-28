#pragma once

#include <CloverNT/API/Events/Subscription.hpp>
#include <CloverNT/API/LibraryEntrypoint.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/Manifest.hpp>
#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/Core/JsHost/JsRuntime.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <Alka/Runtime/Dispatcher.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace CloverNT::Plugin {
class JsPlugin;
} // namespace CloverNT::Plugin

namespace CloverNT::Core::Bindings {
struct PluginLoaderConfigDto;
} // namespace CloverNT::Core::Bindings

namespace CloverNT::Core::JsHost {

struct EsmModuleGraph;
class EsmLoader;
class IHostPlatform;

struct LoggerHandle {
    std::shared_ptr<Logger> logger;
};

struct AsyncHotLoadWaiter {
    bool        done{false};
    bool        ok{false};
    std::string error;
};

struct JsRuntimeState {
    enum class LifecycleOp { Load, Unload, Reload };

    struct ManagedExternalNode;

    struct DeferredCleanup {
        v8::Isolate*                                                                   isolate{};
        uv_async_t*                                                                    lifecycleAsync{};
        uv_async_t*                                                                    alkaAsync{};
        std::unique_ptr<EsmLoader>                                                     esmLoader;
        std::unordered_map<ManagedExternalNode*, std::unique_ptr<ManagedExternalNode>> managedExternals;
    };

    struct SelfCell {
        std::atomic<JsRuntimeState*>     state{};
        std::mutex                       deferredMutex;
        std::unique_ptr<DeferredCleanup> deferred;
    };

    struct SessionEntry {
        SelfCell*              stateCell{};
        v8::Global<v8::Object> weakSession;
    };

    struct ManagedExternalNode {
        SelfCell*                stateCell{};
        std::shared_ptr<void>    payload;
        v8::Global<v8::External> weakRef;
    };

    explicit JsRuntimeState(JsRuntime::Callbacks callbacks);
    ~JsRuntimeState();

    JsRuntimeState(JsRuntimeState const&)            = delete;
    JsRuntimeState& operator=(JsRuntimeState const&) = delete;

    [[nodiscard]] auto selfCell() const noexcept -> SelfCell* {
        return mSelfCell;
    }

    [[nodiscard]] auto hostPlatform() const noexcept -> IHostPlatform& {
        return *mHostPlatform;
    }

    [[nodiscard]] bool isAttached() const;
    [[nodiscard]] bool isElectronReady() const noexcept;
    [[nodiscard]] bool isOnMainThread() const noexcept;
    void               attach(node::Environment*     env,
                              v8::Isolate*           isolate,
                              v8::Local<v8::Context> context,
                              v8::Local<v8::Value>   require,
                              std::filesystem::path  coreDir);
    void               detach();

    [[nodiscard]] auto enqueue(std::shared_ptr<Plugin::JsPlugin> plugin) -> Expected<void>;
    void               forget(std::string_view name);
    void               onPluginUnloaded(std::string_view logicalPluginName);
    void               evictNativeModule(ModuleHandle module);
    void               evictLoggerScope(std::string_view scope) noexcept;
    void               driveQueuedPlugins();
    [[nodiscard]] auto loadPlugin(std::string_view name) -> Expected<void>;
    [[nodiscard]] auto unloadPlugin(std::string_view name) -> Expected<void>;
    [[nodiscard]] auto reloadPlugin(std::string_view name) -> Expected<void>;
    void               requestReloadWindows();

    void               detachState();
    [[nodiscard]] auto callHandler(const v8::Global<v8::Function>& handler, std::string_view name) const
            -> Expected<void>;
    [[nodiscard]] auto callUnitHandler(const v8::Global<v8::Function>&     handler,
                                       Plugin::PluginUnitDescriptor const& unit) const -> Expected<void>;
    [[nodiscard]] auto dispatchLifecycle(LifecycleOp op, std::string_view name) -> Expected<void>;
    [[nodiscard]] auto runLifecycle(LifecycleOp op, std::string_view name) -> Expected<void>;
    [[nodiscard]] auto runOnMainThread(std::function<Expected<void>()> action) const -> Expected<void>;
    static void        onLifecycleAsync(uv_async_t* handle);
    void               drainLifecycleQueue(const Expected<void>& reason);

    static void onNodeEnvironmentCleanup(void* arg);
    static void onAlkaAsync(uv_async_t* handle);
    void        syncAlkaLoopRef() noexcept;
    void        trackJsSubscription(Event::SubscriptionId id);
    void        untrackJsSubscription(Event::SubscriptionId id) noexcept;
    void        clearAllJsSubscriptions() noexcept;

    [[nodiscard]] bool registerLoaderCallbacks(std::string id, const Bindings::PluginLoaderConfigDto& config);
    void               unregisterLoaderCallbacks(std::string_view id);
    [[nodiscard]] bool loaderSupportsSubPlugin(std::string_view id) const noexcept;
    [[nodiscard]] auto loaderLifecycle(std::string_view id, LifecycleOp op, std::string_view name) const
            -> Expected<void>;
    [[nodiscard]] auto loaderUnitLifecycle(std::string_view                    id,
                                           LifecycleOp                         op,
                                           Plugin::PluginUnitDescriptor const& unit) const -> Expected<void>;

    template <class T>
    [[nodiscard]] auto trackManagedExternal(v8::Isolate* isolate, std::shared_ptr<T> payload)
            -> v8::Local<v8::External> {
        auto* rawPtr = payload.get();
        return trackManagedExternalRaw(isolate, rawPtr, std::static_pointer_cast<void>(std::move(payload)));
    }

    [[nodiscard]] auto trackManagedExternalRaw(v8::Isolate* isolate, void* rawPtr, std::shared_ptr<void> payload)
            -> v8::Local<v8::External>;
    void clearManagedExternals() noexcept;

    struct JsPluginRecord;

    struct ModuleLoadOutcome {
        bool                   isAsync{false};
        v8::Local<v8::Value>   exports;
        v8::Local<v8::Promise> promise;
    };

    class ActiveOwnerScope {
    public:
        ActiveOwnerScope(JsRuntimeState& state, std::string owner);
        ~ActiveOwnerScope();

        ActiveOwnerScope(ActiveOwnerScope const&)            = delete;
        ActiveOwnerScope& operator=(ActiveOwnerScope const&) = delete;

    private:
        JsRuntimeState& mState;
    };

    [[nodiscard]] int  runEventLoopOnce() const;
    [[nodiscard]] auto requireModule(v8::Local<v8::Context> context, const std::string& path) const
            -> v8::MaybeLocal<v8::Value>;
    [[nodiscard]] auto loadEntryModule(v8::Local<v8::Context>       context,
                                       const std::filesystem::path& entryPath,
                                       JsPluginRecord&              record) -> Expected<ModuleLoadOutcome>;
    void               drivePendingPlugins();
    void onBootAsyncPluginSettled(std::string_view key, bool ok, std::string_view error, bool touchesView);
    void maybeFinishBootDrive();
    [[nodiscard]] auto awaitHotAsyncLoad(const std::shared_ptr<AsyncHotLoadWaiter>& waiter) -> Expected<void>;
    [[nodiscard]] auto resolveCallerOwner(v8::Isolate* isolate) const -> std::string;
    [[nodiscard]] auto bumpReloadEpoch(std::string_view key) -> std::uint64_t;
    [[nodiscard]] auto currentReloadEpoch(std::string_view key) const -> std::uint64_t;
    [[nodiscard]] auto scopedEventsForOwner(v8::Local<v8::Context> context, const std::string& owner)
            -> v8::Local<v8::Value>;
    [[nodiscard]] auto scopedBridgeForOwner(v8::Local<v8::Context> context, const std::string& owner)
            -> v8::Local<v8::Value>;
    [[nodiscard]] auto scopedCommandsForOwner(v8::Local<v8::Context> context, const std::string& owner)
            -> v8::Local<v8::Value>;
    [[nodiscard]] auto scopedJsHookForOwner(v8::Local<v8::Context> context, const std::string& owner)
            -> v8::Local<v8::Value>;
    void               notifyLifecycleHook(std::string_view type, const JsPluginRecord& record) const;
    static auto        logger() -> Logger&;
    [[nodiscard]] auto loggerHandle(const std::string& scope) -> LoggerHandle&;
    [[nodiscard]] auto resolveLogger(const std::string& scope) -> std::shared_ptr<Logger>;
    [[nodiscard]] auto resolveRendererLogger(const std::string& scope) -> std::shared_ptr<Logger>;

    struct ActiveUnitSnapshot {
        std::string                          key;
        std::string                          name;
        std::filesystem::path                directory;
        std::optional<std::string>           format;
        std::uint64_t                        epoch{};
        std::string                          preloadId;
        std::optional<std::filesystem::path> preloadPath;
        std::optional<std::filesystem::path> rendererPath;
    };

    [[nodiscard]] auto orderedActiveUnits() const -> std::vector<ActiveUnitSnapshot>;
    [[nodiscard]] auto buildPluginInfoArray(v8::Local<v8::Context> context) const -> v8::Local<v8::Value>;
    void               tickCallback();
    static void        registerPreloadOn(v8::Local<v8::Context> context,
                                         v8::Local<v8::Object>  session,
                                         const std::string&     id,
                                         const std::string&     filePath);
    static void
         unregisterPreloadOn(v8::Local<v8::Context> context, v8::Local<v8::Object> session, const std::string& id);
    void reloadAllWindows() const;

    SelfCell*                                      mSelfCell{};
    std::unique_ptr<IHostPlatform>                 mHostPlatform;
    JsRuntime::Callbacks                           mCallbacks;
    mutable std::mutex                             mMutex;
    node::Environment*                             mEnv{};
    v8::Isolate*                                   mIsolate{};
    v8::Global<v8::Context>                        mContext;
    v8::Global<v8::Function>                       mRequire;
    std::filesystem::path                          mCoreDir;
    std::vector<std::shared_ptr<Plugin::JsPlugin>> mQueue;
    bool                                           mAttached{};
    bool                                           mDetaching{};
    bool                                           mNodeCleanupHookRegistered{};
    mutable bool                                   mShutdownHookRegistered{};
    bool                                           mShutdownUnloadDone{};

    bool        mBootDriveInProgress{};
    std::size_t mBootPendingAsyncCount{};
    bool        mBootAnyLoadedTouchesView{};

    v8::Global<v8::Object>                     mElectron;
    v8::Global<v8::Object>                     mApp;
    v8::Global<v8::Object>                     mIpcMain;
    v8::Global<v8::Object>                     mModuleBuiltin;
    v8::Global<v8::Object>                     mModuleCache;
    v8::Global<v8::Function>                   mOriginalModuleLoad;
    v8::Global<v8::Function>                   mPatchedModuleLoad;
    bool                                       mModuleLoadPatched{};
    v8::Global<v8::Function>                   mOriginalResolveFilename;
    v8::Global<v8::Function>                   mPatchedResolveFilename;
    bool                                       mResolveFilenamePatched{};
    v8::Global<v8::Object>                     mProcessObj;
    v8::Global<v8::Function>                   mOriginalProcessDlopen;
    v8::Global<v8::Function>                   mPatchedProcessDlopen;
    bool                                       mProcessDlopenPatched{};
    v8::Global<v8::Function>                   mLifecycleNotifyHook;
    v8::Global<v8::Function>                   mContextDecoratorHook;
    v8::Global<v8::Function>                   mHeadlessDebugShutdown;
    LogConsumerId                              mLogSinkConsumerId{};
    v8::Global<v8::Function>                   mRendererLogListener;
    v8::Global<v8::Function>                   mSessionCreatedListener;
    v8::Global<v8::Function>                   mAppQuitListener;
    bool                                       mRendererEntriesHandled{};
    v8::Global<v8::Function>                   mProcessTickCallback;
    bool                                       mElectronReady{};
    bool                                       mHeadlessReady{};
    std::vector<std::unique_ptr<SessionEntry>> mSessions;

    bool addSession(v8::Isolate* isolate, v8::Local<v8::Object> session);

    struct WebRequestHeadersEntry {
        std::uint64_t            id{};
        v8::Global<v8::Function> listener;
    };
    struct WebRequestHeadersMux {
        SelfCell*                           stateCell{};
        v8::Global<v8::Object>              webRequest;
        std::vector<WebRequestHeadersEntry> entries;
    };
    std::uint64_t                                      mNextHeadersHandlerId{1};
    std::vector<std::unique_ptr<WebRequestHeadersMux>> mHeadersMuxes;
    std::uint64_t                                      mNextTimerToken{1};
    std::uint64_t                                      mNextDisposerId{1};

    struct Disposer {
        enum class Kind { RemoveListener, RemoveHandler, RemoveHeadersReceived, ClearTimer, CallFn, NativeAction };
        std::uint64_t            id{};
        Kind                     kind{};
        v8::Global<v8::Object>   target;
        std::string              key;
        v8::Global<v8::Function> listener;
        v8::Global<v8::Value>    timerId;
        std::uint64_t            timerToken{};
        std::uint64_t            headersHandlerId{};
        bool                     interval{};
        v8::Global<v8::Function> fn;
        std::function<void()>    nativeAction;
    };
    struct PluginBinding {
        std::atomic<JsRuntimeState*> state{};
        std::atomic<JsPluginRecord*> record{};
        std::atomic<bool>            alive{true};
    };

    struct JsPluginRecord {
        JsPluginRecord();
        ~JsPluginRecord();

        std::string                          key;
        std::string                          name;
        std::filesystem::path                directory;
        std::optional<std::string>           format;
        Plugin::Manifest                     manifest;
        std::uint64_t                        loadSeq{0};
        std::uint64_t                        epoch{0};
        std::uint64_t                        asyncLoadToken{0};
        bool                                 loadingAsync{false};
        bool                                 reportBootResult{false};
        std::shared_ptr<AsyncHotLoadWaiter>  hotWaiter;
        std::optional<std::filesystem::path> mainPath;
        std::optional<std::filesystem::path> preloadPath;
        std::optional<std::filesystem::path> rendererPath;
        std::string                          preloadId;
        std::vector<std::string>             cacheKeys;
        std::unique_ptr<EsmModuleGraph>      esmGraph;
        std::shared_ptr<PluginBinding>       binding;
        std::vector<Disposer>                disposers;
        v8::Global<v8::Function>             onUnload;
        v8::Global<v8::Value>                onUnloadThis;
        v8::Global<v8::Object>               scopedEvents;
        v8::Global<v8::Object>               scopedBridge;
        v8::Global<v8::Object>               scopedCommands;
        v8::Global<v8::Object>               scopedJsHook;
    };
    std::unique_ptr<EsmLoader>                                          mEsmLoader;
    JsPluginRecord*                                                     mLoadingRecord{};
    std::map<std::string, std::unique_ptr<JsPluginRecord>, std::less<>> mRecords;
    std::uint64_t                                                       mNextLoadSeq{0};
    std::unordered_map<std::string, std::uint64_t>                      mReloadEpochs;
    std::vector<std::string>                                            mActiveOwnerStack;

    [[nodiscard]] auto allocatePluginBinding(JsPluginRecord* record) -> std::shared_ptr<PluginBinding>;
    std::vector<std::weak_ptr<PluginBinding>> mBindings;

    std::mutex                                                                     mManagedExternalsMutex;
    std::unordered_map<ManagedExternalNode*, std::unique_ptr<ManagedExternalNode>> mManagedExternals;

    struct LoaderCallbacks {
        v8::Global<v8::Function> load;
        v8::Global<v8::Function> unload;
        v8::Global<v8::Function> reload;
        v8::Global<v8::Function> loadUnit;
        v8::Global<v8::Function> unloadUnit;
        v8::Global<v8::Function> reloadUnit;
        bool                     supportsSubPlugin{false};
    };
    std::map<std::string, std::shared_ptr<LoaderCallbacks>, std::less<>> mLoaders;

    uv_thread_t mMainThread{};
    uv_async_t* mLifecycleAsync{};
    bool        mAsyncInited{};

    struct PendingOp {
        std::function<Expected<void>()> action;
        std::promise<Expected<void>>    promise;
    };
    mutable std::mutex             mLifecycleQueueMutex;
    mutable std::vector<PendingOp> mLifecycleQueue;

    uv_async_t*                               mAlkaAsync{};
    bool                                      mAlkaAsyncInited{};
    Alka::Dispatcher                          mAlkaDispatcher;
    bool                                      mAlkaReferenced{};
    std::mutex                                mJsSubMutex;
    std::unordered_set<Event::SubscriptionId> mJsEventSubIds;

    std::mutex                                    mLoggerMutex;
    std::unordered_map<std::string, LoggerHandle> mLoggers;
    std::unordered_set<std::string>               mRendererScopes;

private:
    static void onManagedExternalCollected(const v8::WeakCallbackInfo<ManagedExternalNode>& data);
    static void onSessionCollected(const v8::WeakCallbackInfo<SessionEntry>& data);
};

} // namespace CloverNT::Core::JsHost
