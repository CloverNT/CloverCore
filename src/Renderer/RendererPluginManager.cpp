#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Renderer/RendererEvents.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Renderer/RendererPluginManager.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>
#include <CloverNT/Core/Subsystems/KernelPublishAccess.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Plugin {

auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return Core::Renderer::RendererPluginManager::CurrentPluginTls().lock();
}

} // namespace CloverNT::Plugin

namespace CloverNT::Core::Renderer {

namespace ApiRenderer = CloverNT::Renderer;

namespace {

    constexpr std::size_t kMaxV8Depth = 64;

    [[nodiscard]] auto GetRendererLogger() -> Logger& {
        static auto logger = [] {
            auto l = LoggerRegistry::getInstance().getOrCreate("CloverRenderer");
            if (l) {
                l->setOutputConsole(false);
            }
            return l;
        }();
        return *logger;
    }

    class CurrentRendererPluginScope final {
    public:
        explicit CurrentRendererPluginScope(const ApiRenderer::RendererPluginPtr& plugin)
            : mPrevious(RendererPluginManager::CurrentPluginTls()) {
            RendererPluginManager::CurrentPluginTls() = plugin;
        }

        CurrentRendererPluginScope(const CurrentRendererPluginScope&)            = delete;
        CurrentRendererPluginScope& operator=(const CurrentRendererPluginScope&) = delete;

        ~CurrentRendererPluginScope() {
            RendererPluginManager::CurrentPluginTls() = mPrevious;
        }

    private:
        std::weak_ptr<ApiRenderer::RendererPlugin> mPrevious;
    };

    [[nodiscard]] auto ToV8String(v8::Isolate* isolate, const std::string_view sv) -> v8::Local<v8::String> {
        if (sv.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return v8::String::Empty(isolate);
        }
        return v8::String::NewFromUtf8(isolate, sv.data(), v8::NewStringType::kNormal, static_cast<int>(sv.size()))
                .FromMaybe(v8::String::Empty(isolate));
    }

    [[nodiscard]] auto ToStdString(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
        if (val.IsEmpty() || val->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, val);
        return *utf8 ? std::string(*utf8, utf8.length()) : std::string{};
    }

    void ThrowV8Error(v8::Isolate* isolate, const std::string_view message) {
        if (isolate != nullptr && !isolate->HasPendingException()) {
            isolate->ThrowException(v8::Exception::Error(ToV8String(isolate, message)));
        }
    }

    [[nodiscard]] bool RunsInModule(const void* const address) {
        auto* const mod = Utils::System::GetModuleHandleOf(address);
        if (mod == nullptr) {
            return false;
        }
        const auto trace = StackTrace::capture(0, 128);
        return std::ranges::any_of(trace.addresses(),
                                   [&](const void* frame) { return Utils::System::GetModuleHandleOf(frame) == mod; });
    }

    struct ReflectedCallbackSlot {
        std::string                                       ownerKey;
        std::string                                       pluginName;
        std::string                                       memberName;
        std::atomic<bool>                                 alive{true};
        std::mutex                                        mutex;
        ApiRenderer::RendererV8Facade::ReflectedFn        fn;
        std::shared_ptr<Plugin::PluginActivity> activity;
        std::weak_ptr<ApiRenderer::RendererPlugin>        plugin;
    };

    struct RawV8CallbackSlot {
        std::string                                       ownerKey;
        std::string                                       pluginName;
        std::string                                       memberName;
        std::atomic<bool>                                 alive{true};
        std::mutex                                        mutex;
        ApiRenderer::RendererV8Facade::V8Callback         callback;
        std::shared_ptr<Plugin::PluginActivity> activity;
        std::weak_ptr<ApiRenderer::RendererPlugin>        plugin;
    };

    template <class SlotT>
    struct WeakSlotBox {
        std::shared_ptr<SlotT>   slot;
        v8::Global<v8::External> weakHandle;

        static void OnWeakCollect(const v8::WeakCallbackInfo<WeakSlotBox>& info) {
            auto* box = info.GetParameter();
            box->weakHandle.Reset();
            delete box;
        }
    };

    template <class SlotT>
    [[nodiscard]] auto WrapSlotInExternal(v8::Isolate* isolate, std::shared_ptr<SlotT> slot)
            -> v8::Local<v8::External> {
        auto* box = new WeakSlotBox<SlotT>{.slot = std::move(slot)};
        auto  ext = v8::External::New(isolate, box);
        box->weakHandle.Reset(isolate, ext);
        box->weakHandle.SetWeak(box, &WeakSlotBox<SlotT>::OnWeakCollect, v8::WeakCallbackType::kParameter);
        return ext;
    }

    void ReflectedV8Thunk(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const iso = info.GetIsolate();
        if (iso == nullptr) {
            return;
        }
        const auto data = info.Data();
        if (data.IsEmpty() || !data->IsExternal()) {
            ThrowV8Error(iso, "Invalid native renderer binding slot");
            return;
        }
        auto* const box = static_cast<WeakSlotBox<ReflectedCallbackSlot>*>(data.As<v8::External>()->Value());
        if (box == nullptr || !box->slot) {
            ThrowV8Error(iso, "Native renderer binding has been released");
            return;
        }
        const auto& slot = box->slot;
        if (!slot->alive.load(std::memory_order_acquire)) {
            ThrowV8Error(iso, std::format("Native renderer plugin '{}' has been unloaded", slot->pluginName));
            return;
        }
        const auto guard = slot->activity ? slot->activity->tryEnter() : CloverNT::Plugin::PluginActivity::Guard{};
        if (slot->activity && !guard) {
            ThrowV8Error(iso, std::format("Native renderer plugin '{}' is unloading", slot->pluginName));
            return;
        }

        ApiRenderer::RendererV8Facade::ReflectedFn fnCopy;
        {
            std::lock_guard lock(slot->mutex);
            if (!slot->alive.load(std::memory_order_acquire) || !slot->fn) {
                ThrowV8Error(iso, std::format("Native renderer plugin '{}' has been unloaded", slot->pluginName));
                return;
            }
            fnCopy = slot->fn;
        }

        const auto                        ctx = iso->GetCurrentContext();
        std::vector<Reflect::BridgeValue> args;
        args.reserve(static_cast<std::size_t>(info.Length()));
        for (int i = 0; i < info.Length(); ++i) {
            args.push_back(RendererPluginManager::V8ToBridgeValue(iso, ctx, info[i]));
        }

        const auto                                           pluginRef = slot->plugin.lock();
        const CurrentRendererPluginScope                     pluginScope(pluginRef);
        const CloverNT::Plugin::ScopedOwnerPlugin            ownerScope(slot->ownerKey);
        const CloverNT::Plugin::Detail::ScopedDispatchPlugin dispatchScope(slot->ownerKey);

        try {
            auto result = GuardHardwareFault([&] { return fnCopy(args); });
            if (!result) {
                ThrowV8Error(iso, result.error().message);
                return;
            }
            info.GetReturnValue().Set(RendererPluginManager::BridgeValueToV8(iso, ctx, *result));
        } catch (const std::exception& e) {
            ThrowV8Error(iso, e.what());
        } catch (...) {
            ThrowV8Error(iso, "Native renderer function threw an unknown exception");
        }
    }

    void RawV8Thunk(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const iso = info.GetIsolate();
        if (iso == nullptr) {
            return;
        }
        const auto data = info.Data();
        if (data.IsEmpty() || !data->IsExternal()) {
            ThrowV8Error(iso, "Invalid native renderer V8 callback slot");
            return;
        }
        auto* const box = static_cast<WeakSlotBox<RawV8CallbackSlot>*>(data.As<v8::External>()->Value());
        if (box == nullptr || !box->slot) {
            ThrowV8Error(iso, "Native renderer V8 callback has been released");
            return;
        }
        const auto& slot = box->slot;
        if (!slot->alive.load(std::memory_order_acquire)) {
            ThrowV8Error(iso, std::format("Native renderer plugin '{}' has been unloaded", slot->pluginName));
            return;
        }
        const auto guard = slot->activity ? slot->activity->tryEnter() : CloverNT::Plugin::PluginActivity::Guard{};
        if (slot->activity && !guard) {
            ThrowV8Error(iso, std::format("Native renderer plugin '{}' is unloading", slot->pluginName));
            return;
        }

        ApiRenderer::RendererV8Facade::V8Callback cb;
        {
            std::lock_guard lock(slot->mutex);
            if (!slot->alive.load(std::memory_order_acquire) || !slot->callback) {
                ThrowV8Error(iso, std::format("Native renderer plugin '{}' has been unloaded", slot->pluginName));
                return;
            }
            cb = slot->callback;
        }

        const auto                                           pluginRef = slot->plugin.lock();
        const CurrentRendererPluginScope                     pluginScope(pluginRef);
        const CloverNT::Plugin::ScopedOwnerPlugin            ownerScope(slot->ownerKey);
        const CloverNT::Plugin::Detail::ScopedDispatchPlugin dispatchScope(slot->ownerKey);

        try {
            GuardHardwareFault([&] { cb(info); });
        } catch (const std::exception& e) {
            ThrowV8Error(iso, e.what());
        } catch (...) {
            ThrowV8Error(iso, "Native renderer V8 callback threw an unknown exception");
        }
    }

} // namespace

struct RendererPluginManager::V8BindingEntry {
    enum class Kind : std::uint8_t { ReflectedFn, Value, RawFn, ObjectBuilder };

    Kind                                           kind{Kind::Value};
    std::shared_ptr<ReflectedCallbackSlot>         reflectedSlot;
    Reflect::BridgeValue                           value;
    std::shared_ptr<RawV8CallbackSlot>             rawSlot;
    ApiRenderer::RendererV8Facade::ObjectBuilderFn objectBuilder;
};

struct RendererPluginManager::PluginV8Namespace {
    std::string                                        ownerKey;
    std::string                                        pluginName;
    std::map<std::string, V8BindingEntry, std::less<>> members;

    void revokeAll() noexcept {
        for (auto& entry: members | std::views::values) {
            if (entry.reflectedSlot) {
                entry.reflectedSlot->alive.store(false, std::memory_order_release);
                std::lock_guard lock(entry.reflectedSlot->mutex);
                entry.reflectedSlot->fn = {};
            }
            if (entry.rawSlot) {
                entry.rawSlot->alive.store(false, std::memory_order_release);
                std::lock_guard lock(entry.rawSlot->mutex);
                entry.rawSlot->callback = {};
            }
            entry.objectBuilder = {};
        }
        members.clear();
    }
};

struct RendererPluginManager::LoadedEntry {
    ApiRenderer::RendererPluginPtr             plugin;
    ::CloverNT::Utils::DynamicLibrary          library;
    ApiRenderer::RendererPlugin::EntryCallback entryFn{nullptr};
    std::string                                ownerKey;
    std::uint64_t                              generation{0};
    RendererLoadStage                          loadStage{RendererLoadStage::Ready};
    std::uint32_t                              flags{kRendererPluginFlagBindShim};
};

struct RendererPluginManager::ActiveContext {
    std::shared_ptr<ApiRenderer::Detail::ContextViewState>                 viewState;
    std::map<std::string, std::vector<std::function<void()>>, std::less<>> cleanupsByOwner;
};

RendererPluginManager::RendererPluginManager()  = default;
RendererPluginManager::~RendererPluginManager() = default;

auto RendererPluginManager::Instance() -> RendererPluginManager& {
    static RendererPluginManager instance;
    return instance;
}

auto RendererPluginManager::CurrentPluginTls() noexcept -> std::weak_ptr<ApiRenderer::RendererPlugin>& {
    thread_local std::weak_ptr<ApiRenderer::RendererPlugin> tCurrent;
    return tCurrent;
}

void RendererPluginManager::bindRuntime(BridgeIpc::NativeBridgeClient* const bridgeClient,
                                        V8TaskPoster                         v8Poster,
                                        IsOnV8Fn                             isOnV8Thread) {
    std::lock_guard lock(mRuntimeMutex);
    mBridgeClient = bridgeClient;
    mV8Poster     = std::move(v8Poster);
    mIsOnV8Thread = std::move(isOnV8Thread);
}

void RendererPluginManager::unbindRuntime() noexcept {
    std::lock_guard lock(mRuntimeMutex);
    mBridgeClient = nullptr;
    mV8Poster     = {};
    mIsOnV8Thread = {};
}

void RendererPluginManager::resetForForkChild() noexcept {
    std::lock_guard lock(mMutex);
    mMaxStageReached = RendererLoadStage::Early;
    mContexts.clear();
}

auto RendererPluginManager::bridgeClient() const noexcept -> BridgeIpc::NativeBridgeClient* {
    std::lock_guard lock(mRuntimeMutex);
    return mBridgeClient;
}

bool RendererPluginManager::isOnV8Thread() const noexcept {
    IsOnV8Fn fn;
    {
        std::lock_guard lock(mRuntimeMutex);
        fn = mIsOnV8Thread;
    }
    return fn ? fn() : false;
}

bool RendererPluginManager::postToV8Thread(const std::string_view ownerKey, std::function<void()> task) const {
    if (!task) {
        return false;
    }
    V8TaskPoster poster;
    {
        std::lock_guard lock(mRuntimeMutex);
        poster = mV8Poster;
    }
    if (!poster) {
        return false;
    }

    const std::string key      = ownerKey.empty() ? std::string{"CloverRenderer"} : std::string(ownerKey);
    auto              activity = Plugin::AcquirePluginActivity(key);
    auto              pluginW  = std::weak_ptr(getPlugin(key));

    return poster([key, activity = std::move(activity), pluginW = std::move(pluginW), fn = std::move(task)]() mutable {
        const auto guard = activity ? activity->tryEnter() : Plugin::PluginActivity::Guard{};
        if (activity && !guard) {
            return;
        }
        const auto                                           pluginRef = pluginW.lock();
        const CurrentRendererPluginScope                     pluginScope(pluginRef);
        const Plugin::ScopedOwnerPlugin            ownerScope(key);
        const Plugin::Detail::ScopedDispatchPlugin dispatchScope(key);
        try {
            fn();
        } catch (const std::exception& e) {
            GetRendererLogger().error("Posted V8 task for '{}' threw: {}", key, e.what());
        } catch (...) {
            GetRendererLogger().error("Posted V8 task for '{}' threw an unknown exception", key);
        }
    });
}

auto RendererPluginManager::loadPluginRecord(const RendererPluginRecord& record, const RendererHostSnapshot& host)
        -> Expected<ApiRenderer::RendererPluginPtr> {
    const std::string ownerKey = !record.ownerKey.empty() ? record.ownerKey : record.name;
    if (ownerKey.empty()) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "empty renderer plugin key"));
    }

    {
        std::lock_guard lock(mMutex);
        if (const auto it = mLoaded.find(ownerKey); it != mLoaded.end() && it->second.generation == record.generation) {
            return it->second.plugin;
        }
    }

    const auto& loadPath = !record.stagedPath.empty() ? record.stagedPath : record.entryPath;
    if (loadPath.empty()) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "empty renderer entry path"));
    }

    ::CloverNT::Utils::DynamicLibrary lib;
    if (auto opened = lib.load(loadPath, record.pluginDir); !opened) {
        return Unexpected(MakeError(
                ErrorCategory::Plugin,
                CommonErrorCode::OperationFailed,
                std::format("failed to load renderer library '{}': {}", loadPath.string(), opened.error().message)));
    }

    if ((record.flags & kRendererPluginFlagBindShim) != 0u) {
        if (auto bound = Shim::BindModule(lib.handle(),
                                          Shim::BindOptions{
                                                  .moduleLabel     = ownerKey,
                                                  .installTripwire = true,
                                                  .strict          = false,
                                          });
            !bound) {
            (void) lib.close();
            return Unexpected(
                    MakeError(ErrorCategory::Plugin,
                              CommonErrorCode::Unsupported,
                              std::format("failed to bind Shim for '{}': {}", ownerKey, bound.error().message)));
        }
    }

    auto entrySym = lib.getSymbol<ApiRenderer::RendererPlugin::EntryCallback>("clovernt_renderer_plugin_load");
    if (!entrySym) {
        (void) lib.close();
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::NotFound,
                                    std::format("'{}' does not export clovernt_renderer_plugin_load: {}",
                                                ownerKey,
                                                entrySym.error().message)));
    }

    Plugin::Manifest manifest{};
    manifest.name          = record.name.empty() ? ownerKey : record.name;
    manifest.type          = "native";
    manifest.rendererEntry = record.entryPath.string();
    if (!record.version.empty()) {
        if (auto parsed = Plugin::Version::parse(record.version); parsed) {
            manifest.version = *parsed;
        }
    }

    ApiRenderer::RendererRuntimeInfo info{
            .mainPid     = host.mainPid != 0 ? host.mainPid : bridgeClient()  ? bridgeClient()->mainPid()
                                             : 0u,
            .rendererPid = BridgeIpc::CurrentProcessId(),
            .mode        = host.mode.empty() ? "desktop" : host.mode,
            .platform    = host.platform.empty() ? std::string(CloverNT::Utils::System::GetCurrentPlatformName())
                                                 : host.platform,
            .arch        = host.arch,
            .qqVersion   = host.qqVersion,
            .buildId     = host.buildId,
            .appId       = host.appId,
            .qua         = host.qua,
            .coreDir     = host.coreDir,
            .pluginsDir  = host.pluginsDir,
            .configDir   = host.configDir,
            .dataDir     = host.dataDir,
            .logsDir     = host.logsDir,
            .appDir      = host.appDir,
    };

    auto plugin = std::make_shared<ApiRenderer::RendererPlugin>(std::move(manifest),
                                                                record.pluginDir,
                                                                record.entryPath,
                                                                loadPath,
                                                                std::move(info),
                                                                record.generation,
                                                                lib.handle());
    if (ownerKey != plugin->name()) {
        plugin->setOwnerKey(ownerKey);
    }

    std::string failure;
    try {
        const CurrentRendererPluginScope                     pluginScope(plugin);
        const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
        const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
        if (!GuardHardwareFault([&] { return (*entrySym)(*plugin, ApiRenderer::kRendererAbiVersion); })) {
            failure = "clovernt_renderer_plugin_load returned false (ABI mismatch or load failed)";
        }
    } catch (const std::exception& e) {
        failure = std::string("clovernt_renderer_plugin_load threw: ") + e.what();
    } catch (...) {
        failure = "clovernt_renderer_plugin_load threw an unknown exception";
    }

    if (!failure.empty()) {
        {
            const CurrentRendererPluginScope                     pluginScope(plugin);
            const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
            const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
            ApiRenderer::Detail::RendererPluginAccess::runDeferredCleanups(*plugin);
            ApiRenderer::Detail::RendererPluginAccess::clearCallbacks(*plugin);
        }
        detachAndCleanupPluginResources(ownerKey, /*shuttingDown=*/false);
        const bool idle = CloverNT::Plugin::Detail::WaitPluginActivityIdleAndRevoke(ownerKey, 5000);
        if (idle) {
            (void) lib.close();
        }
        GetRendererLogger().error("Failed to load renderer plugin '{}': {}", ownerKey, failure);
        return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::CallbackFailed, std::move(failure)));
    }

    const std::string pluginName(plugin->name());
    {
        std::lock_guard lock(mMutex);
        mLoaded.insert_or_assign(ownerKey,
                                 LoadedEntry{
                                         .plugin     = plugin,
                                         .library    = std::move(lib),
                                         .entryFn    = *entrySym,
                                         .ownerKey   = ownerKey,
                                         .generation = record.generation,
                                         .loadStage  = record.loadStage,
                                         .flags      = record.flags,
                                 });
        if (!std::ranges::contains(mLoadOrder, ownerKey)) {
            mLoadOrder.push_back(ownerKey);
        }
    }

    refreshLiveContextsForPlugin(pluginName);

    std::vector<std::uint64_t> activeCtxIds;
    {
        std::lock_guard lock(mMutex);
        for (const auto& ctxId: mContexts | std::views::keys) {
            activeCtxIds.push_back(ctxId);
        }
    }
    if (!activeCtxIds.empty()) {
        auto dispatchReady = [this, plugin, ownerKey, activeCtxIds]() {
            const CurrentRendererPluginScope                     pluginScope(plugin);
            const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
            const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
            for (const auto ctxId: activeCtxIds) {
                std::shared_ptr<ApiRenderer::Detail::ContextViewState> viewState;
                {
                    std::lock_guard lock(mMutex);
                    if (const auto it = mContexts.find(ctxId); it != mContexts.end() && it->second) {
                        viewState = it->second->viewState;
                    }
                }
                if (!viewState || viewState->isolate == nullptr || viewState->context.IsEmpty()) {
                    continue;
                }
                const v8::HandleScope hs(viewState->isolate);
                const auto            ctx = viewState->context.Get(viewState->isolate);
                if (ctx.IsEmpty()) {
                    continue;
                }
                const v8::Context::Scope cs(ctx);
                auto                     perPluginView = std::make_shared<ApiRenderer::Detail::ContextViewState>();
                perPluginView->id                      = viewState->id;
                perPluginView->origin                  = viewState->origin;
                perPluginView->url                     = viewState->url;
                perPluginView->isMainWorld             = viewState->isMainWorld;
                perPluginView->isolate                 = viewState->isolate;
                perPluginView->context.Reset(viewState->isolate, ctx);
                perPluginView->activeOwnerKey = ownerKey;
                ApiRenderer::ContextView view(std::move(perPluginView));
                try {
                    ApiRenderer::Detail::RendererPluginAccess::invokeContextReady(*plugin, view);
                } catch (...) {}
            }
        };
        if (isOnV8Thread()) {
            dispatchReady();
        } else {
            (void) postToV8Thread(ownerKey, std::move(dispatchReady));
        }
    }

    GetRendererLogger().info("Loaded renderer native plugin '{}'", ownerKey);
    return plugin;
}

void RendererPluginManager::loadFromManifest(const RendererNativeManifest& manifest, const RendererLoadStage maxStage) {
    {
        std::lock_guard lock(mMutex);
        if (static_cast<std::uint8_t>(maxStage) > static_cast<std::uint8_t>(mMaxStageReached)) {
            mMaxStageReached = maxStage;
        }
    }

    for (const auto& rec: manifest.plugins) {
        if (static_cast<std::uint8_t>(rec.loadStage) > static_cast<std::uint8_t>(maxStage)) {
            continue;
        }
        const std::string key = !rec.ownerKey.empty() ? rec.ownerKey : rec.name;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mLoaded.find(key); it != mLoaded.end() && it->second.generation == rec.generation) {
                continue;
            }
        }
        (void) loadPluginRecord(rec, manifest.host);
    }
}

void RendererPluginManager::syncFromManifest(const RendererNativeManifest& manifest) {
    RendererLoadStage                                 currentMaxStage = RendererLoadStage::Early;
    std::map<std::string, std::uint64_t, std::less<>> desiredByKey;
    for (const auto& rec: manifest.plugins) {
        const std::string key = !rec.ownerKey.empty() ? rec.ownerKey : rec.name;
        if (!key.empty()) {
            desiredByKey.insert_or_assign(key, rec.generation);
        }
    }

    std::vector<std::string> toUnload;
    {
        std::lock_guard lock(mMutex);
        currentMaxStage = mMaxStageReached;
        for (const auto& key: std::views::reverse(mLoadOrder)) {
            const auto loadedIt = mLoaded.find(key);
            if (loadedIt == mLoaded.end()) {
                continue;
            }
            const auto desiredIt = desiredByKey.find(key);
            if (desiredIt == desiredByKey.end() || desiredIt->second != loadedIt->second.generation) {
                toUnload.push_back(key);
            }
        }
    }

    for (const auto& key: toUnload) {
        (void) unloadPlugin(key, UnloadReason::DynamicUnload);
    }

    for (const auto& rec: manifest.plugins) {
        if (static_cast<std::uint8_t>(rec.loadStage) > static_cast<std::uint8_t>(currentMaxStage)) {
            continue;
        }
        const std::string key           = !rec.ownerKey.empty() ? rec.ownerKey : rec.name;
        bool              alreadyLoaded = false;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mLoaded.find(key); it != mLoaded.end() && it->second.generation == rec.generation) {
                alreadyLoaded = true;
            }
        }
        if (!alreadyLoaded) {
            (void) loadPluginRecord(rec, manifest.host);
        }
    }
}

void RendererPluginManager::syncFromSharedMemory(const std::uint32_t mainPidOverride) {
    const std::uint32_t pid =
            mainPidOverride != 0 ? mainPidOverride : (bridgeClient() ? bridgeClient()->mainPid() : 0u);
    if (const auto manifest = ReadRendererNativeManifest(pid)) {
        syncFromManifest(*manifest);
    }
}

void RendererPluginManager::detachAndCleanupPluginResources(const std::string& ownerKey, const bool shuttingDown) {
    std::vector<std::function<void()>> ctxCleanups;
    std::shared_ptr<PluginV8Namespace> detachedV8;
    std::vector<std::uint64_t>         subIds;
    {
        std::lock_guard lock(mMutex);
        for (auto& ctx: mContexts | std::views::values) {
            if (!ctx) {
                continue;
            }
            if (const auto it = ctx->cleanupsByOwner.find(ownerKey); it != ctx->cleanupsByOwner.end()) {
                for (auto& fn: std::views::reverse(it->second)) {
                    ctxCleanups.push_back(std::move(fn));
                }
                ctx->cleanupsByOwner.erase(it);
            }
        }
        if (const auto nsIt = mV8NamespacesByOwner.find(ownerKey); nsIt != mV8NamespacesByOwner.end()) {
            detachedV8 = std::move(nsIt->second);
            mV8NamespacesByOwner.erase(nsIt);
        }
        if (const auto subIt = mBridgeSubsByOwner.find(ownerKey); subIt != mBridgeSubsByOwner.end()) {
            subIds.swap(subIt->second);
            mBridgeSubsByOwner.erase(subIt);
        }
    }

    if (detachedV8) {
        detachedV8->revokeAll();
    }

    for (auto& fn: ctxCleanups) {
        if (fn) {
            try {
                fn();
            } catch (...) {}
        }
    }

    if (auto* client = bridgeClient(); client != nullptr && client->isConnected()) {
        for (const auto subId: subIds) {
            client->unsubscribeStreamAsync(subId);
        }
    }

    if (!shuttingDown) {
        if (const auto hookRt = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::HookRuntime>()) {
            (void) hookRt->clearPluginResources(ownerKey);
        }
        if (auto* const jsHookRt = Subsystems::JsHookRuntime::Current(); jsHookRt != nullptr) {
            jsHookRt->clearPluginResources(ownerKey);
        }
        (void) Event::EventBus::clearPlugin(ownerKey);
    }
}

auto RendererPluginManager::unloadPlugin(const std::string_view ownerKey, const UnloadReason reason) -> Expected<void> {
    const std::string key(ownerKey);
    const bool        fastExit = reason == UnloadReason::ProcessTerminating || reason == UnloadReason::ProcessExit ||
                                 Utils::System::IsProcessShuttingDown();

    ApiRenderer::RendererPluginPtr             plugin;
    CloverNT::Utils::DynamicLibrary          library;
    ApiRenderer::RendererPlugin::EntryCallback entryFn = nullptr;
    std::string                                pluginName;
    {
        std::lock_guard lock(mMutex);
        const auto      it = mLoaded.find(key);
        if (it == mLoaded.end()) {
            return Unexpected(
                    MakeError(ErrorCategory::Plugin, CommonErrorCode::NotFound, "renderer plugin not loaded"));
        }
        plugin     = it->second.plugin;
        library    = std::move(it->second.library);
        entryFn    = it->second.entryFn;
        pluginName = plugin ? std::string(plugin->name()) : key;
        mLoaded.erase(it);
        std::erase(mLoadOrder, key);
    }

    bool unloadOk = true;
    if (plugin) {
        const CurrentRendererPluginScope                     pluginScope(plugin);
        const Plugin::ScopedOwnerPlugin            ownerScope(key);
        const Plugin::Detail::ScopedDispatchPlugin dispatchScope(key);
        try {
            unloadOk = GuardHardwareFault(
                    [&] { return ApiRenderer::Detail::RendererPluginAccess::invokeUnload(*plugin, reason); });
        } catch (const std::exception& e) {
            unloadOk = false;
            GetRendererLogger().error("Renderer plugin '{}' unload threw: {}", key, e.what());
        } catch (...) {
            unloadOk = false;
            GetRendererLogger().error("Renderer plugin '{}' unload threw an unknown exception", key);
        }

        ApiRenderer::Detail::RendererPluginAccess::runDeferredCleanups(*plugin);
        ApiRenderer::Detail::RendererPluginAccess::clearCallbacks(*plugin);
    }

    detachAndCleanupPluginResources(key, fastExit);

    if (!fastExit) {
        refreshLiveContextsForPlugin(pluginName);

        const bool idle       = Plugin::Detail::WaitPluginActivityIdleAndRevoke(key, 5000);
        const bool onOwnStack = Plugin::Detail::IsPluginActivelyDispatchingOnThisThread(key) ||
                                (entryFn != nullptr && RunsInModule(reinterpret_cast<const void*>(entryFn)));
        if (idle && !onOwnStack && library.isLoaded()) {
            if (auto closed = library.close(); !closed) {
                GetRendererLogger().warn("Failed to close renderer plugin '{}': {}", key, closed.error().message);
            }
        } else if (library.isLoaded()) {
            GetRendererLogger().warn(
                    "Skipping library close for renderer plugin '{}' (idle={}, onOwnStack={})", key, idle, onOwnStack);
        }
        GetRendererLogger().info("Unloaded renderer native plugin '{}'", key);
    }

    if (!unloadOk) {
        return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::CallbackFailed, "unload callback failed"));
    }
    return {};
}

void RendererPluginManager::unloadAll(const UnloadReason reason) noexcept {
    try {
        std::vector<std::string> order;
        {
            std::lock_guard lock(mMutex);
            order = mLoadOrder;
        }
        for (const auto& key: std::views::reverse(order)) {
            (void) unloadPlugin(key, reason);
        }
        clearAllContexts();
    } catch (...) {}
}

auto RendererPluginManager::getPlugin(const std::string_view ownerKey) const -> ApiRenderer::RendererPluginPtr {
    std::lock_guard lock(mMutex);
    const auto      it = mLoaded.find(ownerKey);
    return it == mLoaded.end() ? nullptr : it->second.plugin;
}

auto RendererPluginManager::loadedPlugins() const -> std::vector<ApiRenderer::RendererPluginPtr> {
    std::lock_guard                             lock(mMutex);
    std::vector<ApiRenderer::RendererPluginPtr> out;
    out.reserve(mLoadOrder.size());
    for (const auto& key: mLoadOrder) {
        if (const auto it = mLoaded.find(key); it != mLoaded.end() && it->second.plugin) {
            out.push_back(it->second.plugin);
        }
    }
    return out;
}

auto RendererPluginManager::registerContext(v8::Isolate* const           isolate,
                                            const v8::Local<v8::Context> context,
                                            std::string                  origin,
                                            std::string                  url,
                                            const bool                   isMainWorld) -> std::uint64_t {
    const auto id   = mNextContextId.fetch_add(1, std::memory_order_relaxed);
    auto       vs   = std::make_shared<ApiRenderer::Detail::ContextViewState>();
    vs->id          = id;
    vs->origin      = std::move(origin);
    vs->url         = std::move(url);
    vs->isMainWorld = isMainWorld;
    vs->isolate     = isolate;
    if (isolate != nullptr && !context.IsEmpty()) {
        vs->context.Reset(isolate, context);
        vs->context.SetWeak();
    }

    auto record       = std::make_shared<ActiveContext>();
    record->viewState = std::move(vs);

    std::lock_guard lock(mMutex);
    mContexts.emplace(id, std::move(record));
    return id;
}

void RendererPluginManager::notifyContextReady(const std::uint64_t contextId) {
    std::shared_ptr<ApiRenderer::Detail::ContextViewState> viewState;
    std::vector<ApiRenderer::RendererPluginPtr>            plugins;
    {
        std::lock_guard lock(mMutex);
        const auto      it = mContexts.find(contextId);
        if (it == mContexts.end() || !it->second) {
            return;
        }
        viewState = it->second->viewState;
        for (const auto& key: mLoadOrder) {
            if (const auto pIt = mLoaded.find(key); pIt != mLoaded.end() && pIt->second.plugin) {
                plugins.push_back(pIt->second.plugin);
            }
        }
    }
    if (!viewState) {
        return;
    }

    for (const auto& plugin: plugins) {
        const auto ownerKey     = plugin->ownerKey();
        auto       perView      = std::make_shared<ApiRenderer::Detail::ContextViewState>();
        perView->id             = viewState->id;
        perView->origin         = viewState->origin;
        perView->url            = viewState->url;
        perView->isMainWorld    = viewState->isMainWorld;
        perView->isolate        = viewState->isolate;
        perView->activeOwnerKey = ownerKey;
        if (viewState->isolate != nullptr && !viewState->context.IsEmpty()) {
            perView->context.Reset(viewState->isolate, viewState->context.Get(viewState->isolate));
        }

        ApiRenderer::ContextView                             view(std::move(perView));
        const CurrentRendererPluginScope                     pluginScope(plugin);
        const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
        const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
        try {
            GuardHardwareFault([&] { ApiRenderer::Detail::RendererPluginAccess::invokeContextReady(*plugin, view); });
        } catch (const std::exception& e) {
            GetRendererLogger().error("onContextReady for '{}' threw: {}", ownerKey, e.what());
        } catch (...) {
            GetRendererLogger().error("onContextReady for '{}' threw an unknown exception", ownerKey);
        }
    }

    const ApiRenderer::ContextReadyEvent ev{
            .contextId   = viewState->id,
            .origin      = viewState->origin,
            .url         = viewState->url,
            .isMainWorld = viewState->isMainWorld,
    };
    (void) Event::EventBus::emit<ApiRenderer::Events::ContextReady>(ev, Event::Detail::KernelPublishAccess::token());
}

void RendererPluginManager::notifyContextUnload(const std::uint64_t contextId) {
    std::shared_ptr<ActiveContext>              removedCtx;
    std::vector<ApiRenderer::RendererPluginPtr> plugins;
    {
        std::lock_guard lock(mMutex);
        const auto      it = mContexts.find(contextId);
        if (it == mContexts.end()) {
            return;
        }
        removedCtx = std::move(it->second);
        mContexts.erase(it);
        for (const auto& key: std::views::reverse(mLoadOrder)) {
            if (const auto pIt = mLoaded.find(key); pIt != mLoaded.end() && pIt->second.plugin) {
                plugins.push_back(pIt->second.plugin);
            }
        }
    }
    if (!removedCtx || !removedCtx->viewState) {
        return;
    }
    const auto& viewState = removedCtx->viewState;

    const ApiRenderer::ContextUnloadEvent ev{
            .contextId = viewState->id,
            .origin    = viewState->origin,
            .url       = viewState->url,
    };
    (void) Event::EventBus::emit<ApiRenderer::Events::ContextUnload>(ev, Event::Detail::KernelPublishAccess::token());

    for (const auto& plugin: plugins) {
        const auto ownerKey     = plugin->ownerKey();
        auto       perView      = std::make_shared<ApiRenderer::Detail::ContextViewState>();
        perView->id             = viewState->id;
        perView->origin         = viewState->origin;
        perView->url            = viewState->url;
        perView->isMainWorld    = viewState->isMainWorld;
        perView->isolate        = viewState->isolate;
        perView->activeOwnerKey = ownerKey;
        if (viewState->isolate != nullptr && !viewState->context.IsEmpty()) {
            perView->context.Reset(viewState->isolate, viewState->context.Get(viewState->isolate));
        }
        ApiRenderer::ContextView                             view(std::move(perView));
        const CurrentRendererPluginScope                     pluginScope(plugin);
        const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
        const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
        try {
            GuardHardwareFault([&] { ApiRenderer::Detail::RendererPluginAccess::invokeContextUnload(*plugin, view); });
        } catch (...) {}

        if (const auto cIt = removedCtx->cleanupsByOwner.find(ownerKey); cIt != removedCtx->cleanupsByOwner.end()) {
            for (auto& fn: std::views::reverse(cIt->second)) {
                if (fn) {
                    try {
                        fn();
                    } catch (...) {}
                }
            }
            removedCtx->cleanupsByOwner.erase(cIt);
        }
    }

    for (auto& [_, list]: removedCtx->cleanupsByOwner) {
        for (auto& fn: std::views::reverse(list)) {
            if (fn) {
                try {
                    fn();
                } catch (...) {}
            }
        }
    }
    removedCtx->cleanupsByOwner.clear();
    viewState->context.Reset();
}

void RendererPluginManager::clearAllContexts() noexcept {
    std::vector<std::uint64_t> ids;
    {
        std::lock_guard lock(mMutex);
        for (const auto& id: mContexts | std::views::keys) {
            ids.push_back(id);
        }
    }
    for (const auto id: std::views::reverse(ids)) {
        try {
            notifyContextUnload(id);
        } catch (...) {}
    }
}

void RendererPluginManager::addContextCleanup(const std::uint64_t    contextId,
                                              const std::string_view ownerKey,
                                              std::function<void()>  cleanup) {
    if (!cleanup) {
        return;
    }
    std::lock_guard lock(mMutex);
    const auto      it = mContexts.find(contextId);
    if (it == mContexts.end() || !it->second) {
        cleanup();
        return;
    }
    it->second->cleanupsByOwner[std::string(ownerKey)].push_back(std::move(cleanup));
}

void RendererPluginManager::trackBridgeSubscription(const std::string_view ownerKey, const std::uint64_t subId) {
    if (ownerKey.empty() || subId == 0) {
        return;
    }
    std::lock_guard lock(mMutex);
    mBridgeSubsByOwner[std::string(ownerKey)].push_back(subId);
}

void RendererPluginManager::untrackBridgeSubscription(const std::string_view ownerKey,
                                                      const std::uint64_t    subId) noexcept {
    if (ownerKey.empty() || subId == 0) {
        return;
    }
    try {
        std::lock_guard lock(mMutex);
        if (const auto it = mBridgeSubsByOwner.find(ownerKey); it != mBridgeSubsByOwner.end()) {
            std::erase(it->second, subId);
            if (it->second.empty()) {
                mBridgeSubsByOwner.erase(it);
            }
        }
    } catch (...) {}
}

auto RendererPluginManager::exposeV8Reflected(const std::string_view                     ownerKey,
                                              const std::string_view                     pluginName,
                                              const std::string_view                     memberName,
                                              ApiRenderer::RendererV8Facade::ReflectedFn fn) -> Expected<void> {
    if (ownerKey.empty() || pluginName.empty() || memberName.empty() || !fn) {
        return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "invalid V8 expose args"));
    }
    auto slot        = std::make_shared<ReflectedCallbackSlot>();
    slot->ownerKey   = std::string(ownerKey);
    slot->pluginName = std::string(pluginName);
    slot->memberName = std::string(memberName);
    slot->fn         = std::move(fn);
    slot->activity   = Plugin::AcquirePluginActivity(ownerKey);
    slot->plugin     = getPlugin(ownerKey);

    {
        std::lock_guard lock(mMutex);
        auto&           ns = mV8NamespacesByOwner[std::string(ownerKey)];
        if (!ns) {
            ns             = std::make_shared<PluginV8Namespace>();
            ns->ownerKey   = std::string(ownerKey);
            ns->pluginName = std::string(pluginName);
        }
        ns->members.insert_or_assign(std::string(memberName),
                                     V8BindingEntry{
                                             .kind          = V8BindingEntry::Kind::ReflectedFn,
                                             .reflectedSlot = std::move(slot),
                                     });
    }
    refreshLiveContextsForPlugin(std::string(pluginName));
    return {};
}

auto RendererPluginManager::exposeV8Value(const std::string_view ownerKey,
                                          const std::string_view pluginName,
                                          const std::string_view memberName,
                                          Reflect::BridgeValue   value) -> Expected<void> {
    if (ownerKey.empty() || pluginName.empty() || memberName.empty()) {
        return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "invalid V8 value args"));
    }
    {
        std::lock_guard lock(mMutex);
        auto&           ns = mV8NamespacesByOwner[std::string(ownerKey)];
        if (!ns) {
            ns             = std::make_shared<PluginV8Namespace>();
            ns->ownerKey   = std::string(ownerKey);
            ns->pluginName = std::string(pluginName);
        }
        ns->members.insert_or_assign(std::string(memberName),
                                     V8BindingEntry{
                                             .kind  = V8BindingEntry::Kind::Value,
                                             .value = std::move(value),
                                     });
    }
    refreshLiveContextsForPlugin(std::string(pluginName));
    return {};
}

auto RendererPluginManager::exposeV8Function(const std::string_view                    ownerKey,
                                             const std::string_view                    pluginName,
                                             const std::string_view                    memberName,
                                             ApiRenderer::RendererV8Facade::V8Callback callback) -> Expected<void> {
    if (ownerKey.empty() || pluginName.empty() || memberName.empty() || !callback) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "invalid V8 function args"));
    }
    auto slot        = std::make_shared<RawV8CallbackSlot>();
    slot->ownerKey   = std::string(ownerKey);
    slot->pluginName = std::string(pluginName);
    slot->memberName = std::string(memberName);
    slot->callback   = std::move(callback);
    slot->activity   = Plugin::AcquirePluginActivity(ownerKey);
    slot->plugin     = getPlugin(ownerKey);

    {
        std::lock_guard lock(mMutex);
        auto&           ns = mV8NamespacesByOwner[std::string(ownerKey)];
        if (!ns) {
            ns             = std::make_shared<PluginV8Namespace>();
            ns->ownerKey   = std::string(ownerKey);
            ns->pluginName = std::string(pluginName);
        }
        ns->members.insert_or_assign(std::string(memberName),
                                     V8BindingEntry{
                                             .kind    = V8BindingEntry::Kind::RawFn,
                                             .rawSlot = std::move(slot),
                                     });
    }
    refreshLiveContextsForPlugin(std::string(pluginName));
    return {};
}

auto RendererPluginManager::exposeV8Object(const std::string_view                         ownerKey,
                                           const std::string_view                         pluginName,
                                           const std::string_view                         memberName,
                                           ApiRenderer::RendererV8Facade::ObjectBuilderFn builder) -> Expected<void> {
    if (ownerKey.empty() || pluginName.empty() || memberName.empty() || !builder) {
        return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "invalid V8 object args"));
    }
    {
        std::lock_guard lock(mMutex);
        auto&           ns = mV8NamespacesByOwner[std::string(ownerKey)];
        if (!ns) {
            ns             = std::make_shared<PluginV8Namespace>();
            ns->ownerKey   = std::string(ownerKey);
            ns->pluginName = std::string(pluginName);
        }
        ns->members.insert_or_assign(std::string(memberName),
                                     V8BindingEntry{
                                             .kind          = V8BindingEntry::Kind::ObjectBuilder,
                                             .objectBuilder = std::move(builder),
                                     });
    }
    refreshLiveContextsForPlugin(std::string(pluginName));
    return {};
}

bool RendererPluginManager::unexposeV8Member(const std::string_view ownerKey,
                                             const std::string_view memberName) noexcept {
    std::string pluginName;
    try {
        std::lock_guard lock(mMutex);
        const auto      it = mV8NamespacesByOwner.find(ownerKey);
        if (it == mV8NamespacesByOwner.end() || !it->second) {
            return false;
        }
        const auto mIt = it->second->members.find(memberName);
        if (mIt == it->second->members.end()) {
            return false;
        }
        if (mIt->second.reflectedSlot) {
            mIt->second.reflectedSlot->alive.store(false, std::memory_order_release);
            std::lock_guard sLock(mIt->second.reflectedSlot->mutex);
            mIt->second.reflectedSlot->fn = {};
        }
        if (mIt->second.rawSlot) {
            mIt->second.rawSlot->alive.store(false, std::memory_order_release);
            std::lock_guard sLock(mIt->second.rawSlot->mutex);
            mIt->second.rawSlot->callback = {};
        }
        pluginName = it->second->pluginName;
        it->second->members.erase(mIt);
    } catch (...) {
        return false;
    }
    if (!pluginName.empty()) {
        refreshLiveContextsForPlugin(pluginName);
    }
    return true;
}

void RendererPluginManager::clearV8Bindings(const std::string_view ownerKey) noexcept {
    std::string pluginName;
    try {
        std::lock_guard lock(mMutex);
        const auto      it = mV8NamespacesByOwner.find(ownerKey);
        if (it == mV8NamespacesByOwner.end()) {
            return;
        }
        if (it->second) {
            pluginName = it->second->pluginName;
            it->second->revokeAll();
        }
        mV8NamespacesByOwner.erase(it);
    } catch (...) {
        return;
    }
    if (!pluginName.empty()) {
        refreshLiveContextsForPlugin(pluginName);
    }
}

void RendererPluginManager::mountSinglePluginIntoContextLocked(v8::Isolate* const           isolate,
                                                               const v8::Local<v8::Context> context,
                                                               const v8::Local<v8::Object>  nativePluginsObj,
                                                               const std::string&           pluginName,
                                                               const PluginV8Namespace&     ns) {
    auto       targetKey = ToV8String(isolate, pluginName);
    const auto pluginObj = v8::Object::New(isolate);

    for (const auto& [memberName, entry]: ns.members) {
        const auto propKey = ToV8String(isolate, memberName);
        switch (entry.kind) {
        case V8BindingEntry::Kind::ReflectedFn: {
            if (entry.reflectedSlot && entry.reflectedSlot->alive.load(std::memory_order_acquire)) {
                const auto ext = WrapSlotInExternal(isolate, entry.reflectedSlot);
                if (v8::Local<v8::Function> fn; v8::Function::New(context, &ReflectedV8Thunk, ext).ToLocal(&fn)) {
                    fn->SetName(propKey);
                    (void) pluginObj->CreateDataProperty(context, propKey, fn);
                }
            }
            break;
        }
        case V8BindingEntry::Kind::Value: {
            (void) pluginObj->CreateDataProperty(context, propKey, BridgeValueToV8(isolate, context, entry.value));
            break;
        }
        case V8BindingEntry::Kind::RawFn: {
            if (entry.rawSlot && entry.rawSlot->alive.load(std::memory_order_acquire)) {
                const auto ext = WrapSlotInExternal(isolate, entry.rawSlot);
                if (v8::Local<v8::Function> fn; v8::Function::New(context, &RawV8Thunk, ext).ToLocal(&fn)) {
                    fn->SetName(propKey);
                    (void) pluginObj->CreateDataProperty(context, propKey, fn);
                }
            }
            break;
        }
        case V8BindingEntry::Kind::ObjectBuilder: {
            if (entry.objectBuilder) {
                try {
                    if (auto built = entry.objectBuilder(isolate, context); !built.IsEmpty()) {
                        (void) pluginObj->CreateDataProperty(context, propKey, built);
                    }
                } catch (...) {}
            }
            break;
        }
        }
    }

    (void) nativePluginsObj->CreateDataProperty(context, targetKey, pluginObj);
}

void RendererPluginManager::mountV8BindingsIntoContext(v8::Isolate* const           isolate,
                                                       const v8::Local<v8::Context> context,
                                                       const v8::Local<v8::Object>  global) {
    if (isolate == nullptr || context.IsEmpty() || global.IsEmpty()) {
        return;
    }
    const auto key =
            v8::String::NewFromUtf8Literal(isolate, "__cloverntNativePlugins__", v8::NewStringType::kInternalized);

    v8::Local<v8::Object> nativePluginsObj;
    v8::Local<v8::Value>  existing;
    if (global->Get(context, key).ToLocal(&existing) && existing->IsObject()) {
        nativePluginsObj = existing.As<v8::Object>();
    } else {
        nativePluginsObj = v8::Object::New(isolate);
        v8::PropertyDescriptor desc(nativePluginsObj, false);
        (void) global->DefineProperty(context, key, desc);
    }

    std::lock_guard lock(mMutex);
    for (const auto& ns: mV8NamespacesByOwner | std::views::values) {
        if (ns && !ns->members.empty()) {
            mountSinglePluginIntoContextLocked(isolate, context, nativePluginsObj, ns->pluginName, *ns);
        }
    }
}

void RendererPluginManager::refreshLiveContextsForPlugin(const std::string& pluginName) {
    if (pluginName.empty()) {
        return;
    }
    auto updateTask = [this, pluginName]() {
        std::vector<std::shared_ptr<ApiRenderer::Detail::ContextViewState>> liveStates;
        {
            std::lock_guard lock(mMutex);
            for (const auto& ctx: mContexts | std::views::values) {
                if (ctx && ctx->viewState) {
                    liveStates.push_back(ctx->viewState);
                }
            }
        }
        for (const auto& st: liveStates) {
            if (st->isolate == nullptr || st->context.IsEmpty()) {
                continue;
            }
            const v8::HandleScope hs(st->isolate);
            const auto            ctx = st->context.Get(st->isolate);
            if (ctx.IsEmpty()) {
                continue;
            }
            const v8::Context::Scope cs(ctx);
            const v8::TryCatch       tc(st->isolate);
            const auto               global = ctx->Global();
            if (global.IsEmpty()) {
                continue;
            }
            const auto rootKey = v8::String::NewFromUtf8Literal(
                    st->isolate, "__cloverntNativePlugins__", v8::NewStringType::kInternalized);
            v8::Local<v8::Value> existing;
            if (!global->Get(ctx, rootKey).ToLocal(&existing) || !existing->IsObject()) {
                mountV8BindingsIntoContext(st->isolate, ctx, global);
                continue;
            }
            auto nativePluginsObj = existing.As<v8::Object>();

            std::lock_guard lock(mMutex);
            bool            found = false;
            for (const auto& ns: mV8NamespacesByOwner | std::views::values) {
                if (ns && ns->pluginName == pluginName && !ns->members.empty()) {
                    mountSinglePluginIntoContextLocked(st->isolate, ctx, nativePluginsObj, pluginName, *ns);
                    found = true;
                    break;
                }
            }
            if (!found) {
                (void) nativePluginsObj->Delete(ctx, ToV8String(st->isolate, pluginName));
            }
        }
    };

    if (isOnV8Thread()) {
        updateTask();
    } else {
        (void) postToV8Thread("CloverRenderer", std::move(updateTask));
    }
}

auto RendererPluginManager::BridgeValueToV8(v8::Isolate* const           isolate,
                                            const v8::Local<v8::Context> context,
                                            const Reflect::BridgeValue&  value) -> v8::Local<v8::Value> {
    if (isolate == nullptr) {
        return {};
    }
    return std::visit(
            [&]<class Alt>(const Alt& alt) -> v8::Local<v8::Value> {
                if constexpr (std::same_as<Alt, bool>) {
                    return v8::Boolean::New(isolate, alt);
                } else if constexpr (std::same_as<Alt, std::int64_t>) {
                    if (alt >= -9007199254740991LL && alt <= 9007199254740991LL) {
                        return v8::Number::New(isolate, static_cast<double>(alt));
                    }
                    return v8::BigInt::New(isolate, alt);
                } else if constexpr (std::same_as<Alt, std::uint64_t>) {
                    if (alt <= 9007199254740991ULL) {
                        return v8::Number::New(isolate, static_cast<double>(alt));
                    }
                    return v8::BigInt::NewFromUnsigned(isolate, alt);
                } else if constexpr (std::same_as<Alt, double>) {
                    return v8::Number::New(isolate, alt);
                } else if constexpr (std::same_as<Alt, std::string>) {
                    return ToV8String(isolate, alt);
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                    const auto ab = v8::ArrayBuffer::New(
                            isolate, alt.size(), v8::BackingStoreInitializationMode::kUninitialized);
                    if (!alt.empty() && ab->Data() != nullptr) {
                        std::memcpy(ab->Data(), alt.data(), alt.size());
                    }
                    return v8::Uint8Array::New(ab, 0, alt.size());
                } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                    if (!alt.buffer.alive()) {
                        return v8::Null(isolate);
                    }
                    const auto sp = alt.buffer.span();
                    const auto ab = v8::ArrayBuffer::New(
                            isolate, sp.size(), v8::BackingStoreInitializationMode::kUninitialized);
                    if (!sp.empty() && ab->Data() != nullptr) {
                        std::memcpy(ab->Data(), sp.data(), sp.size());
                    }
                    if (alt.asArrayBuffer) {
                        return ab;
                    }
                    return v8::Uint8Array::New(ab, 0, sp.size());
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                    const auto arr = v8::Array::New(isolate, static_cast<int>(alt.size()));
                    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(alt.size()); ++i) {
                        (void) arr->CreateDataProperty(context, i, BridgeValueToV8(isolate, context, alt[i]));
                    }
                    return arr;
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                    const auto obj = v8::Object::New(isolate);
                    for (const auto& [k, v]: alt) {
                        (void) obj->CreateDataProperty(
                                context, ToV8String(isolate, k), BridgeValueToV8(isolate, context, v));
                    }
                    return obj;
                } else {
                    return v8::Null(isolate);
                }
            },
            value.data);
}

auto RendererPluginManager::V8ToBridgeValue(v8::Isolate* const           isolate,
                                            const v8::Local<v8::Context> context,
                                            const v8::Local<v8::Value>   value,
                                            const std::size_t            depth) -> Reflect::BridgeValue {
    if (isolate == nullptr || value.IsEmpty() || value->IsNullOrUndefined() || depth > kMaxV8Depth) {
        return Reflect::BridgeValue{nullptr};
    }
    if (value->IsBoolean()) {
        return Reflect::BridgeValue{value->BooleanValue(isolate)};
    }
    if (value->IsInt32()) {
        return Reflect::BridgeValue{static_cast<std::int64_t>(value->Int32Value(context).FromMaybe(0))};
    }
    if (value->IsUint32()) {
        return Reflect::BridgeValue{static_cast<std::uint64_t>(value->Uint32Value(context).FromMaybe(0u))};
    }
    if (value->IsNumber()) {
        const double d = value->NumberValue(context).FromMaybe(0.0);
        if (std::isfinite(d) && std::trunc(d) == d && d >= -9007199254740991.0 && d <= 9007199254740991.0) {
            return Reflect::BridgeValue{static_cast<std::int64_t>(d)};
        }
        return Reflect::BridgeValue{d};
    }
    if (value->IsBigInt()) {
        bool               lossless = false;
        const std::int64_t v        = value.As<v8::BigInt>()->Int64Value(&lossless);
        if (lossless) {
            return Reflect::BridgeValue{v};
        }
        return Reflect::BridgeValue{value.As<v8::BigInt>()->Uint64Value(&lossless)};
    }
    if (value->IsString()) {
        return Reflect::BridgeValue{ToStdString(isolate, value)};
    }
    if (value->IsArrayBuffer()) {
        const auto                  ab  = value.As<v8::ArrayBuffer>();
        const auto                  len = ab->ByteLength();
        Reflect::BridgeValue::Bytes bytes(len);
        if (len > 0 && ab->Data() != nullptr) {
            std::memcpy(bytes.data(), ab->Data(), len);
        }
        return Reflect::BridgeValue{std::move(bytes)};
    }
    if (value->IsArrayBufferView()) {
        const auto                  view = value.As<v8::ArrayBufferView>();
        const auto                  len  = view->ByteLength();
        Reflect::BridgeValue::Bytes bytes(len);
        if (len > 0) {
            (void) view->CopyContents(bytes.data(), len);
        }
        return Reflect::BridgeValue{std::move(bytes)};
    }
    if (value->IsArray()) {
        const auto                  arr = value.As<v8::Array>();
        const std::uint32_t         len = arr->Length();
        Reflect::BridgeValue::Array out;
        out.reserve(std::min<std::size_t>(len, 4096u));
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(context, i).ToLocal(&elem)) {
                out.push_back(V8ToBridgeValue(isolate, context, elem, depth + 1));
            } else {
                out.emplace_back(nullptr);
            }
        }
        return Reflect::BridgeValue{std::move(out)};
    }
    if (value->IsObject()) {
        const auto                   obj = value.As<v8::Object>();
        Reflect::BridgeValue::Object out;
        v8::Local<v8::Array>         keys;
        if (obj->GetOwnPropertyNames(context).ToLocal(&keys)) {
            const std::uint32_t len = keys->Length();
            out.reserve(std::min<std::size_t>(len, 4096u));
            for (std::uint32_t i = 0; i < len; ++i) {
                v8::Local<v8::Value> kVal;
                v8::Local<v8::Value> pVal;
                if (keys->Get(context, i).ToLocal(&kVal) && obj->Get(context, kVal).ToLocal(&pVal)) {
                    out.emplace_back(ToStdString(isolate, kVal), V8ToBridgeValue(isolate, context, pVal, depth + 1));
                }
            }
        }
        return Reflect::BridgeValue{std::move(out)};
    }
    return Reflect::BridgeValue{nullptr};
}

} // namespace CloverNT::Core::Renderer
