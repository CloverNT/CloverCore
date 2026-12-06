#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Modules/BridgeRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/Core/Modules/PluginRuntime/Bridge/Electron.hpp>
#endif
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Lifecycle.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ModuleResolver.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Core/PluginOwner.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Alka/Convert/Records.hpp>
#include <Alka/Runtime/Install.hpp>

namespace CloverNT::Core::Modules {

namespace {

    struct SelfCellPool {
        std::mutex                             mutex;
        std::deque<JsRuntime::State::SelfCell> items;
    };

    struct PluginBindingPool {
        std::mutex                                  mutex;
        std::deque<JsRuntime::State::PluginBinding> items;
    };

    auto selfCellPool() -> SelfCellPool& {
        static SelfCellPool pool;
        return pool;
    }

    auto pluginBindingPool() -> PluginBindingPool& {
        static PluginBindingPool pool;
        return pool;
    }

    auto allocateImmortalSelfCell(JsRuntime::State* owner) -> JsRuntime::State::SelfCell* {
        auto&           pool = selfCellPool();
        std::lock_guard lock(pool.mutex);
        auto&           cell = pool.items.emplace_back();
        cell.state.store(owner, std::memory_order_release);
        return &cell;
    }

    auto allocateImmortalPluginBinding(JsRuntime::State* owner, JsRuntime::State::JsPluginRecord* record)
            -> JsRuntime::State::PluginBinding* {
        auto&           pool = pluginBindingPool();
        std::lock_guard lock(pool.mutex);
        auto&           binding = pool.items.emplace_back();
        binding.state.store(owner, std::memory_order_release);
        binding.record.store(record, std::memory_order_release);
        binding.alive.store(true, std::memory_order_release);
        return &binding;
    }

    struct AbandonedV8Handles {
        v8::Global<v8::Context>                                                                context;
        v8::Global<v8::Function>                                                               require;
        v8::Global<v8::Object>                                                                 electron;
        v8::Global<v8::Object>                                                                 app;
        v8::Global<v8::Object>                                                                 ipcMain;
        v8::Global<v8::Object>                                                                 moduleBuiltin;
        v8::Global<v8::Object>                                                                 moduleCache;
        v8::Global<v8::Function>                                                               originalModuleLoad;
        v8::Global<v8::Function>                                                               patchedModuleLoad;
        v8::Global<v8::Function>                                                               originalResolveFilename;
        v8::Global<v8::Function>                                                               patchedResolveFilename;
        v8::Global<v8::Object>                                                                 processObj;
        v8::Global<v8::Function>                                                               originalProcessDlopen;
        v8::Global<v8::Function>                                                               patchedProcessDlopen;
        v8::Global<v8::Function>                                                               lifecycleNotifyHook;
        v8::Global<v8::Function>                                                               rendererLogListener;
        v8::Global<v8::Function>                                                               sessionCreatedListener;
        v8::Global<v8::Function>                                                               appQuitListener;
        v8::Global<v8::Function>                                                               processTickCallback;
        std::vector<v8::Global<v8::Object>>                                                    sessions;
        std::vector<std::unique_ptr<JsRuntime::State::WebRequestHeadersMux>>                   headersMuxes;
        std::map<std::string, std::unique_ptr<JsRuntime::State::JsPluginRecord>, std::less<>>  records;
        std::map<std::string, std::shared_ptr<JsRuntime::State::LoaderCallbacks>, std::less<>> loaders;
        Alka::Dispatcher                                                                       alkaDispatcher;
    };

} // namespace

JsRuntime::State::State(Callbacks callbacks)
    : mSelfCell(allocateImmortalSelfCell(this)), mCallbacks(std::move(callbacks)) {}

JsRuntime::State::~State() {
    detach();
    if (mSelfCell != nullptr) {
        mSelfCell->state.store(nullptr, std::memory_order_release);
    }
    bool needAbandon = false;
    {
        std::lock_guard lock(mMutex);
        needAbandon = mIsolate != nullptr && (!isOnMainThread() || Utils::System::isProcessShuttingDown());
    }
    if (needAbandon) {
        abandonHandlesOffThread();
    }
}

auto JsRuntime::State::allocatePluginBinding(JsPluginRecord* record) -> PluginBinding* {
    auto*           binding = allocateImmortalPluginBinding(this, record);
    std::lock_guard lock(mMutex);
    mBindings.push_back(binding);
    return binding;
}

bool JsRuntime::State::isAttached() const {
    std::lock_guard lock(mMutex);
    return mIsolate != nullptr && !mDetaching;
}

bool JsRuntime::State::isElectronReady() const noexcept {
    std::lock_guard lock(mMutex);
    return mAttached && mIsolate != nullptr && !mDetaching && (mElectronReady || mHeadlessReady);
}

bool JsRuntime::State::isOnMainThread() const noexcept {
    const uv_thread_t self = uv_thread_self();
    return uv_thread_equal(&self, &mMainThread) != 0;
}

void JsRuntime::State::attach(node::Environment*           env,
                              v8::Isolate*                 isolate,
                              const v8::Local<v8::Context> context,
                              const v8::Local<v8::Value>   require,
                              std::filesystem::path        coreDir) {
    if (isolate == nullptr) {
        return;
    }
    {
        std::lock_guard lock(mMutex);
        if (mAttached) {
            return;
        }
        if (mSelfCell != nullptr) {
            mSelfCell->state.store(this, std::memory_order_release);
        }
        mDetaching = false;
        mEnv       = env;
        mIsolate   = isolate;
        mContext.Reset(isolate, context);
        if (!require.IsEmpty() && require->IsFunction()) {
            mRequire.Reset(isolate, require.As<v8::Function>());
        }
        mCoreDir    = std::move(coreDir);
        mMainThread = uv_thread_self();
        mAttached   = true;
    }

    {
        std::lock_guard lock(mMutex);
        if (mRequire.IsEmpty()) {
            const v8::TryCatch tryCatch(isolate);
            if (const auto procVal = getProp(context, context->Global(), "process");
                !procVal.IsEmpty() && procVal->IsObject()) {
                if (const auto getBuiltin = getProp(context, procVal.As<v8::Object>(), "getBuiltinModule");
                    !getBuiltin.IsEmpty() && getBuiltin->IsFunction()) {
                    v8::Local<v8::Value> modArg = v8::String::NewFromUtf8Literal(isolate, "module");
                    v8::Local<v8::Value> modVal;
                    if (getBuiltin.As<v8::Function>()->Call(context, procVal, 1, &modArg).ToLocal(&modVal) &&
                        modVal->IsObject()) {
                        mModuleBuiltin.Reset(isolate, modVal.As<v8::Object>());
                        if (const auto createReq = getProp(context, modVal.As<v8::Object>(), "createRequire");
                            !createReq.IsEmpty() && createReq->IsFunction()) {
                            const auto anchor =
                                    (mCoreDir.empty() ? std::filesystem::current_path() : mCoreDir) / "clover.json";
                            v8::Local<v8::Value> anchorArg = v8Str(isolate, anchor.string());
                            v8::Local<v8::Value> reqFn;
                            if (createReq.As<v8::Function>()->Call(context, modVal, 1, &anchorArg).ToLocal(&reqFn) &&
                                reqFn->IsFunction()) {
                                mRequire.Reset(isolate, reqFn.As<v8::Function>());
                            }
                        }
                    }
                }
            }
        }
    }

    if (auto* loop = node::GetCurrentEventLoop(isolate); loop != nullptr) {
        if (!mAsyncInited) {
            auto* handle = new uv_async_t{};
            handle->data = this;
            if (uv_async_init(loop, handle, &State::onLifecycleAsync) == 0) {
                if (Host::isHeadless()) {
                    uv_unref(reinterpret_cast<uv_handle_t*>(handle));
                }
                std::lock_guard lock(mMutex);
                mLifecycleAsync = handle;
                mAsyncInited    = true;
            } else {
                delete handle;
                logger().error("JsRuntime::attach: uv_async_init failed; lifecycle dispatch is disabled");
            }
        }

        if (!mAlkaAsyncInited) {
            auto* alkaHandle = new uv_async_t{};
            alkaHandle->data = this;
            if (uv_async_init(loop, alkaHandle, &State::onAlkaAsync) == 0) {
                uv_unref(reinterpret_cast<uv_handle_t*>(alkaHandle));
                {
                    std::lock_guard lock(mMutex);
                    mAlkaAsync       = alkaHandle;
                    mAlkaAsyncInited = true;
                    mAlkaReferenced  = false;
                    mAlkaDispatcher  = Alka::Dispatcher(isolate);
                }
                auto* const selfCell = mSelfCell;
                mAlkaDispatcher.setWakeup([alkaHandle]() noexcept { (void) uv_async_send(alkaHandle); });
                mAlkaDispatcher.setActivityHook([selfCell, alkaHandle]() noexcept {
                    auto* live = selfCell != nullptr ? selfCell->state.load(std::memory_order_acquire) : nullptr;
                    if (live == nullptr) {
                        return;
                    }
                    if (live->isOnMainThread()) {
                        live->syncAlkaLoopRef();
                    } else {
                        (void) uv_async_send(alkaHandle);
                    }
                });
            } else {
                delete alkaHandle;
                logger().error("JsRuntime::attach: uv_async_init failed for AlkaLoopBridge");
            }
        }
    }

    bridge::installReflectBufferAllocator(isolate);
    bridge::ensureAlkaClasses(isolate);

    if (auto br = Manager::getInstance().getModule<BridgeRuntime>()) {
        auto* const      selfCell = mSelfCell;
        Alka::Dispatcher disp     = mAlkaDispatcher;
        br->setJsThreadDispatcher(
                [disp](std::function<void()> task) mutable -> bool { return disp.post(std::move(task)); },
                [selfCell]() noexcept -> bool {
                    const auto* live = selfCell != nullptr ? selfCell->state.load(std::memory_order_acquire) : nullptr;
                    return live != nullptr && live->isOnMainThread();
                });
    }

    if (env != nullptr) {
        node::AddLinkedBinding(env, "clovernt", &bridge::LinkedBinding::registerBinding, mSelfCell);
    }

    bridge::Clovernt::install(*this);
    bridge::CloverContext::setShuttingDown(false);
    bridge::ModuleResolver::install(*this);
    {
        std::lock_guard lock(mMutex);
        mHeadlessReady = Host::isHeadless();
    }
}

void JsRuntime::State::driveQueuedPlugins() {
    drivePendingPlugins();
}

void JsRuntime::State::drivePendingPlugins() {
    std::vector<std::shared_ptr<Plugin::JsPlugin>> snapshot;
    {
        std::lock_guard lock(mMutex);
        if (!mAttached || mIsolate == nullptr || mDetaching) {
            return;
        }
        snapshot = mQueue;
    }
    if (!snapshot.empty() && mCallbacks.onLoadStarting) {
        mCallbacks.onLoadStarting();
    }
    for (const auto& plugin: snapshot) {
        if (!plugin) {
            continue;
        }
        const std::string key = Plugin::Detail::ownerKeyOf(*plugin);
        bool              alreadyLoaded;
        {
            std::lock_guard lock(mMutex);
            alreadyLoaded = mRecords.contains(key);
        }
        if (alreadyLoaded) {
            continue;
        }
        const auto res =
                isOnMainThread()
                        ? bridge::PluginLifecycle::load(*this, *plugin)
                        : runOnMainThread([this, plugin] { return bridge::PluginLifecycle::load(*this, *plugin); });
        if (!Host::isHeadless() && res.has_value() && plugin->preloadEntry()) {
            reloadAllWindows();
        }
        if (mCallbacks.onPluginResult) {
            mCallbacks.onPluginResult(
                    key, res.has_value(), res ? std::string_view{} : std::string_view{res.error().message});
        }
    }
    if (mCallbacks.onPluginsDone) {
        mCallbacks.onPluginsDone();
    }
}

JsRuntime::State::ActiveOwnerScope::ActiveOwnerScope(State& state, std::string owner) : mState(state) {
    std::lock_guard lock(mState.mMutex);
    mState.mActiveOwnerStack.push_back(std::move(owner));
}

JsRuntime::State::ActiveOwnerScope::~ActiveOwnerScope() {
    std::lock_guard lock(mState.mMutex);
    if (!mState.mActiveOwnerStack.empty()) {
        mState.mActiveOwnerStack.pop_back();
    }
}

auto JsRuntime::State::bumpReloadEpoch(const std::string_view key) -> std::uint64_t {
    std::lock_guard lock(mMutex);
    return ++mReloadEpochs[std::string{key}];
}

auto JsRuntime::State::currentReloadEpoch(const std::string_view key) const -> std::uint64_t {
    std::lock_guard lock(mMutex);
    if (const auto it = mReloadEpochs.find(std::string{key}); it != mReloadEpochs.end()) {
        return it->second;
    }
    return 0;
}

auto JsRuntime::State::resolveEpochForPath(const std::filesystem::path& filePath,
                                           std::optional<std::string>*  outFormat) const -> std::uint64_t {
    if (filePath.empty()) {
        return 0;
    }
    std::lock_guard lock(mMutex);
    if (!mCoreDir.empty() && CloverNT::Utils::System::IsPathInside(filePath, mCoreDir)) {
        return 0;
    }
    if (!mActiveOwnerStack.empty()) {
        const auto& activeKey = mActiveOwnerStack.back();
        for (const auto& plugin: mQueue) {
            if (plugin && Plugin::Detail::ownerKeyOf(*plugin) == activeKey &&
                CloverNT::Utils::System::IsPathInside(filePath, plugin->directory())) {
                if (outFormat != nullptr) {
                    *outFormat = plugin->manifest().format;
                }
                if (const auto it = mReloadEpochs.find(activeKey); it != mReloadEpochs.end()) {
                    return it->second;
                }
                return 0;
            }
        }
    }
    for (const auto& plugin: mQueue) {
        if (!plugin || !CloverNT::Utils::System::IsPathInside(filePath, plugin->directory())) {
            continue;
        }
        const std::string key = Plugin::Detail::ownerKeyOf(*plugin);
        if (outFormat != nullptr) {
            *outFormat = plugin->manifest().format;
        }
        if (const auto it = mReloadEpochs.find(key); it != mReloadEpochs.end()) {
            return it->second;
        }
        return 0;
    }
    return 0;
}

auto JsRuntime::State::resolveCallerOwner(v8::Isolate* isolate) const -> std::string {
    if (isolate != nullptr) {
        if (const auto trace = v8::StackTrace::CurrentStackTrace(isolate, 16, v8::StackTrace::kScriptNameOrSourceURL);
            !trace.IsEmpty()) {
            const int count = trace->GetFrameCount();
            for (int i = 0; i < count; ++i) {
                const auto frame = trace->GetFrame(isolate, static_cast<std::uint32_t>(i));
                if (frame.IsEmpty()) {
                    continue;
                }
                const auto scriptName = frame->GetScriptNameOrSourceURL();
                if (scriptName.IsEmpty()) {
                    continue;
                }
                const std::string raw = toUtf8(isolate, scriptName);
                if (raw.empty() || raw.starts_with("node:")) {
                    continue;
                }
                const auto fsPath = bridge::ModuleResolver::fileUrlOrPathToPath(raw);
                if (fsPath.empty()) {
                    continue;
                }
                std::lock_guard lock(mMutex);
                if (!mCoreDir.empty() && CloverNT::Utils::System::IsPathInside(fsPath, mCoreDir)) {
                    continue;
                }
                if (!mActiveOwnerStack.empty()) {
                    const auto& activeKey = mActiveOwnerStack.back();
                    for (const auto& plugin: mQueue) {
                        if (plugin && Plugin::Detail::ownerKeyOf(*plugin) == activeKey &&
                            CloverNT::Utils::System::IsPathInside(fsPath, plugin->directory())) {
                            return activeKey;
                        }
                    }
                }
                for (const auto& plugin: mQueue) {
                    if (plugin && plugin->mainEntry() && *plugin->mainEntry() == fsPath) {
                        return Plugin::Detail::ownerKeyOf(*plugin);
                    }
                }
                for (const auto& plugin: mQueue) {
                    if (plugin && CloverNT::Utils::System::IsPathInside(fsPath, plugin->directory())) {
                        return Plugin::Detail::ownerKeyOf(*plugin);
                    }
                }
            }
        }
    }
    std::lock_guard lock(mMutex);
    if (!mActiveOwnerStack.empty()) {
        return mActiveOwnerStack.back();
    }
    return "CloverCore";
}

auto JsRuntime::State::scopedEventsForOwner(const v8::Local<v8::Context> context, const std::string& owner)
        -> v8::Local<v8::Value> {
    v8::Isolate* const isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    std::lock_guard    lock(mMutex);
    if (const auto it = mRecords.find(owner); it != mRecords.end() && it->second) {
        if (it->second->scopedEvents.IsEmpty()) {
            if (const auto val = bridge::mintEvents(context, *this, owner); !val.IsEmpty() && val->IsObject()) {
                it->second->scopedEvents.Reset(isolate, val.As<v8::Object>());
            }
        }
        if (!it->second->scopedEvents.IsEmpty()) {
            return it->second->scopedEvents.Get(isolate);
        }
    }
    return bridge::mintEvents(context, *this, owner);
}

auto JsRuntime::State::scopedBridgeForOwner(const v8::Local<v8::Context> context, const std::string& owner)
        -> v8::Local<v8::Value> {
    v8::Isolate* const isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    std::lock_guard    lock(mMutex);
    if (const auto it = mRecords.find(owner); it != mRecords.end() && it->second) {
        if (it->second->scopedBridge.IsEmpty()) {
            if (const auto val = bridge::mintBridge(context, *this, owner); !val.IsEmpty() && val->IsObject()) {
                it->second->scopedBridge.Reset(isolate, val.As<v8::Object>());
            }
        }
        if (!it->second->scopedBridge.IsEmpty()) {
            return it->second->scopedBridge.Get(isolate);
        }
    }
    return bridge::mintBridge(context, *this, owner);
}

void JsRuntime::State::notifyLifecycleHook(const std::string_view type, const JsPluginRecord& record) const {
    v8::Isolate*            isolate;
    v8::Local<v8::Function> hookFn;
    v8::Local<v8::Context>  context;
    {
        std::lock_guard lock(mMutex);
        if (mIsolate == nullptr || mDetaching || mContext.IsEmpty() || mLifecycleNotifyHook.IsEmpty()) {
            return;
        }
        isolate = mIsolate;
    }
    const v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope          handleScope(isolate);
    {
        std::lock_guard lock(mMutex);
        if (mContext.IsEmpty() || mLifecycleNotifyHook.IsEmpty()) {
            return;
        }
        context = mContext.Get(isolate);
        hookFn  = mLifecycleNotifyHook.Get(isolate);
    }
    v8::Context::Scope contextScope(context);
    const v8::TryCatch tryCatch(isolate);
    const auto         ev = v8::Object::New(isolate);
    setProp(context, ev, "type", v8Str(isolate, type));
    setProp(context, ev, "key", v8Str(isolate, record.key));
    setProp(context, ev, "name", v8Str(isolate, record.name));
    setProp(context, ev, "epoch", v8::Number::New(isolate, static_cast<double>(record.epoch)));
    setProp(context, ev, "hasPreload", v8::Boolean::New(isolate, record.preloadPath.has_value()));
    setProp(context, ev, "hasRenderer", v8::Boolean::New(isolate, record.rendererPath.has_value()));
    v8::Local<v8::Value> argv[1] = {ev};
    (void) hookFn->Call(context, context->Global(), 1, argv);
}

void JsRuntime::State::onAlkaAsync(uv_async_t* handle) {
    auto* self = static_cast<State*>(handle != nullptr ? handle->data : nullptr);
    if (self == nullptr) {
        return;
    }
    v8::Isolate*     isolate;
    Alka::Dispatcher dispatcher;
    {
        std::lock_guard lock(self->mMutex);
        if (self->mIsolate == nullptr || self->mDetaching || self->mContext.IsEmpty()) {
            return;
        }
        isolate    = self->mIsolate;
        dispatcher = self->mAlkaDispatcher;
    }
    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = self->mContext.Get(isolate);
    const v8::Context::Scope contextScope(context);

    (void) dispatcher.drain();
    self->tickCallback();
    self->syncAlkaLoopRef();
}

void JsRuntime::State::syncAlkaLoopRef() noexcept {
    std::lock_guard lock(mMutex);
    if (!mAlkaAsyncInited || mAlkaAsync == nullptr || mDetaching) {
        return;
    }
    const bool wantRef = mAlkaDispatcher.busy();
    if (wantRef == mAlkaReferenced) {
        return;
    }
    mAlkaReferenced = wantRef;
    auto* raw       = reinterpret_cast<uv_handle_t*>(mAlkaAsync);
    if (wantRef) {
        uv_ref(raw);
    } else {
        uv_unref(raw);
    }
}

void JsRuntime::State::trackJsSubscription(const CloverNT::Event::SubscriptionId id) {
    if (id == CloverNT::Event::kInvalidSubscriptionId) {
        return;
    }
    std::lock_guard lock(mJsSubMutex);
    mJsEventSubIds.insert(id);
}

void JsRuntime::State::untrackJsSubscription(const CloverNT::Event::SubscriptionId id) noexcept {
    std::lock_guard lock(mJsSubMutex);
    mJsEventSubIds.erase(id);
}

void JsRuntime::State::clearAllJsSubscriptions() noexcept {
    std::vector<CloverNT::Event::SubscriptionId> ids;
    {
        std::lock_guard lock(mJsSubMutex);
        ids.assign(mJsEventSubIds.begin(), mJsEventSubIds.end());
        mJsEventSubIds.clear();
    }
    for (const auto id: ids) {
        (void) CloverNT::Event::EventBus::off(id);
    }
}

void JsRuntime::State::abandonHandlesOffThread() noexcept {
    std::vector<std::string> loaderIds;
    std::vector<std::string> pluginNames;
    {
        std::lock_guard lock(mMutex);
        if (mAlkaDispatcher) {
            mAlkaDispatcher.setActivityHook({});
            mAlkaDispatcher.setWakeup({});
        }
        if (mLifecycleAsync != nullptr) {
            mLifecycleAsync->data = nullptr;
            mLifecycleAsync       = nullptr;
            mAsyncInited          = false;
        }
        if (mAlkaAsync != nullptr) {
            mAlkaAsync->data = nullptr;
            mAlkaAsync       = nullptr;
            mAlkaAsyncInited = false;
            mAlkaReferenced  = false;
        }
        for (auto* binding: mBindings) {
            if (binding != nullptr) {
                binding->alive.store(false, std::memory_order_release);
                binding->record.store(nullptr, std::memory_order_release);
                binding->state.store(nullptr, std::memory_order_release);
            }
        }
        mBindings.clear();
        for (const auto& name: mRecords | std::views::keys) {
            pluginNames.push_back(name);
        }
        for (const auto& id: mLoaders | std::views::keys) {
            loaderIds.push_back(id);
        }

        auto* leaked                    = new AbandonedV8Handles{};
        leaked->context                 = std::move(mContext);
        leaked->require                 = std::move(mRequire);
        leaked->electron                = std::move(mElectron);
        leaked->app                     = std::move(mApp);
        leaked->ipcMain                 = std::move(mIpcMain);
        leaked->moduleBuiltin           = std::move(mModuleBuiltin);
        leaked->moduleCache             = std::move(mModuleCache);
        leaked->originalModuleLoad      = std::move(mOriginalModuleLoad);
        leaked->patchedModuleLoad       = std::move(mPatchedModuleLoad);
        leaked->originalResolveFilename = std::move(mOriginalResolveFilename);
        leaked->patchedResolveFilename  = std::move(mPatchedResolveFilename);
        leaked->processObj              = std::move(mProcessObj);
        leaked->originalProcessDlopen   = std::move(mOriginalProcessDlopen);
        leaked->patchedProcessDlopen    = std::move(mPatchedProcessDlopen);
        leaked->lifecycleNotifyHook     = std::move(mLifecycleNotifyHook);
        leaked->rendererLogListener     = std::move(mRendererLogListener);
        leaked->sessionCreatedListener  = std::move(mSessionCreatedListener);
        leaked->appQuitListener         = std::move(mAppQuitListener);
        leaked->processTickCallback     = std::move(mProcessTickCallback);
        leaked->sessions                = std::move(mSessions);
        leaked->headersMuxes            = std::move(mHeadersMuxes);
        leaked->records                 = std::move(mRecords);
        leaked->loaders                 = std::move(mLoaders);
        leaked->alkaDispatcher          = std::move(mAlkaDispatcher);

        mEnv      = nullptr;
        mIsolate  = nullptr;
        mAttached = false;
    }

    if (auto br = Manager::getInstance().getModule<BridgeRuntime>()) {
        br->clearRendererStreamSink();
        br->clearJsThreadDispatcher();
    }
    clearAllJsSubscriptions();
    for (const auto& name: pluginNames) {
        (void) Bridge::Bridge::clearPlugin(name);
        (void) CloverNT::Event::EventBus::clearPlugin(name);
    }
    for (const auto& id: loaderIds) {
        (void) Plugin::PluginManager::unregisterLoader(id);
    }
    bridge::clearBindings(*this);
}

void JsRuntime::State::detach() {
    {
        std::lock_guard lock(mMutex);
        if (!mAttached && mIsolate == nullptr) {
            return; // already detached / never attached
        }
        mDetaching = true;
    }

    if (!isOnMainThread() || Utils::System::isProcessShuttingDown()) {
        if (mSelfCell != nullptr) {
            mSelfCell->state.store(nullptr, std::memory_order_release);
        }
        {
            std::lock_guard lock(mMutex);
            if (mAlkaDispatcher) {
                mAlkaDispatcher.setActivityHook({});
                mAlkaDispatcher.setWakeup({});
            }
            if (mLifecycleAsync != nullptr) {
                mLifecycleAsync->data = nullptr;
            }
            if (mAlkaAsync != nullptr) {
                mAlkaAsync->data = nullptr;
            }
            for (auto* binding: mBindings) {
                if (binding != nullptr) {
                    binding->alive.store(false, std::memory_order_release);
                    binding->record.store(nullptr, std::memory_order_release);
                    binding->state.store(nullptr, std::memory_order_release);
                }
            }
        }
        clearAllJsSubscriptions();
        if (!Utils::System::isProcessShuttingDown()) {
            logger().error(
                    "JsRuntime::detach called off the JS main thread; neutralized callbacks and deferred V8 teardown");
        }
        drainLifecycleQueue(jsError("JS runtime detached", CommonErrorCode::Inactive));
        return;
    }

    drainLifecycleQueue(jsError("JS runtime detached", CommonErrorCode::Inactive));

    {
        std::lock_guard lock(mMutex);
        if (mAsyncInited && mLifecycleAsync != nullptr) {
            mLifecycleAsync->data = nullptr;
            uv_close(reinterpret_cast<uv_handle_t*>(mLifecycleAsync),
                     [](uv_handle_t* handle) { delete reinterpret_cast<uv_async_t*>(handle); });
            mLifecycleAsync = nullptr;
            mAsyncInited    = false;
        }
    }
    detachState();
}

auto JsRuntime::State::enqueue(std::shared_ptr<Plugin::JsPlugin> plugin) -> Expected<void> {
    if (!plugin) {
        return jsError("JS plugin is null", CommonErrorCode::InvalidArgument);
    }
    const auto      key = Plugin::Detail::ownerKeyOf(*plugin);
    std::lock_guard lock(mMutex);
    if (mDetaching) {
        return jsError("JS runtime is detaching", CommonErrorCode::Inactive);
    }
    for (auto& existing: mQueue) {
        if (existing && Plugin::Detail::ownerKeyOf(*existing) == key) {
            existing = std::move(plugin);
            return {};
        }
    }
    mQueue.push_back(std::move(plugin));
    return {};
}

void JsRuntime::State::forget(const std::string_view name) {
    std::lock_guard lock(mMutex);
    std::erase_if(mQueue, [&](auto const& plugin) { return plugin && Plugin::Detail::ownerKeyOf(*plugin) == name; });
}

auto JsRuntime::State::loadPlugin(const std::string_view name) -> Expected<void> {
    return runLifecycle(LifecycleOp::Load, name);
}
auto JsRuntime::State::unloadPlugin(const std::string_view name) -> Expected<void> {
    return runLifecycle(LifecycleOp::Unload, name);
}
auto JsRuntime::State::reloadPlugin(const std::string_view name) -> Expected<void> {
    return runLifecycle(LifecycleOp::Reload, name);
}
void JsRuntime::State::requestReloadWindows() {
    (void) runOnMainThread([this]() -> Expected<void> {
        reloadAllWindows();
        return {};
    });
}

void JsRuntime::State::detachState() {
    std::vector<std::string> remainingPlugins;
    std::vector<std::string> loaderIds;
    {
        std::lock_guard lock(mMutex);
        for (const auto& name: mRecords | std::views::keys) {
            remainingPlugins.push_back(name);
        }
        for (const auto& id: mLoaders | std::views::keys) {
            loaderIds.push_back(id);
        }
    }

    for (const auto& name: std::views::reverse(remainingPlugins)) {
        if (auto unloaded = bridge::PluginLifecycle::unload(*this, name); !unloaded) {
            logger().warn("Failed to unload JS plugin '{}' during runtime detach: {}", name, unloaded.error().message);
        }
    }
    for (const auto& id: loaderIds) {
        if (auto unregistered = Plugin::PluginManager::unregisterLoader(id); !unregistered) {
            logger().warn("Failed to unregister JS plugin loader '{}' during runtime detach: {}",
                          id,
                          unregistered.error().message);
        }
    }

    std::lock_guard lock(mMutex);

    if (mSelfCell != nullptr) {
        mSelfCell->state.store(nullptr, std::memory_order_release);
    }

    if (mAlkaDispatcher) {
        mAlkaDispatcher.setActivityHook({});
        mAlkaDispatcher.setWakeup({});
    }
    if (auto br = Manager::getInstance().getModule<BridgeRuntime>()) {
        br->clearRendererStreamSink();
        br->clearJsThreadDispatcher();
    }
    clearAllJsSubscriptions();

    if (mIsolate != nullptr && !mContext.IsEmpty()) {
        const v8::Isolate::Scope isolateScope(mIsolate);
        const v8::HandleScope    handleScope(mIsolate);
        const auto               context = mContext.Get(mIsolate);
        const v8::Context::Scope contextScope(context);
        const v8::TryCatch       tryCatch(mIsolate);

        if (mModuleLoadPatched && !mModuleBuiltin.IsEmpty() && !mOriginalModuleLoad.IsEmpty()) {
            const auto mod = mModuleBuiltin.Get(mIsolate);
            if (const auto curLoad = getProp(context, mod, "_load");
                !curLoad.IsEmpty() && !mPatchedModuleLoad.IsEmpty() &&
                curLoad->StrictEquals(mPatchedModuleLoad.Get(mIsolate))) {
                (void) mod->Set(context, v8Str(mIsolate, "_load"), mOriginalModuleLoad.Get(mIsolate));
            }
        }
        if (mResolveFilenamePatched && !mModuleBuiltin.IsEmpty() && !mOriginalResolveFilename.IsEmpty()) {
            const auto mod = mModuleBuiltin.Get(mIsolate);
            if (const auto curResolve = getProp(context, mod, "_resolveFilename");
                !curResolve.IsEmpty() && !mPatchedResolveFilename.IsEmpty() &&
                curResolve->StrictEquals(mPatchedResolveFilename.Get(mIsolate))) {
                (void) mod->Set(context, v8Str(mIsolate, "_resolveFilename"), mOriginalResolveFilename.Get(mIsolate));
            }
        }
        if (mProcessDlopenPatched && !mProcessObj.IsEmpty() && !mOriginalProcessDlopen.IsEmpty()) {
            const auto proc = mProcessObj.Get(mIsolate);
            if (const auto curDlopen = getProp(context, proc, "dlopen");
                !curDlopen.IsEmpty() && !mPatchedProcessDlopen.IsEmpty() &&
                curDlopen->StrictEquals(mPatchedProcessDlopen.Get(mIsolate))) {
                (void) proc->Set(context, v8Str(mIsolate, "dlopen"), mOriginalProcessDlopen.Get(mIsolate));
            }
        }

        if (!bridge::CloverContext::isShuttingDown()) {
            if (!mIpcMain.IsEmpty()) {
                const auto ipc = mIpcMain.Get(mIsolate);
                if (!mRendererLogListener.IsEmpty()) {
                    invokeMethod(context,
                                 ipc,
                                 "removeListener",
                                 {v8Str(mIsolate, "clovernt:log"), mRendererLogListener.Get(mIsolate)});
                }
                if (mRendererEntriesHandled) {
                    invokeMethod(context, ipc, "removeHandler", {v8Str(mIsolate, "clovernt:renderer-entries")});
                }
            }
            if (!mApp.IsEmpty()) {
                const auto app = mApp.Get(mIsolate);
                if (!mSessionCreatedListener.IsEmpty()) {
                    invokeMethod(context,
                                 app,
                                 "removeListener",
                                 {v8Str(mIsolate, "session-created"), mSessionCreatedListener.Get(mIsolate)});
                }
                if (!mAppQuitListener.IsEmpty()) {
                    invokeMethod(
                            context, app, "removeListener", {v8Str(mIsolate, "quit"), mAppQuitListener.Get(mIsolate)});
                }
            }
            for (auto& session: mSessions) {
                if (!session.IsEmpty()) {
                    unregisterPreloadOn(context, session.Get(mIsolate), "clovernt-framework");
                }
            }
            for (auto& mux: mHeadersMuxes) {
                if (mux && !mux->webRequest.IsEmpty()) {
                    invokeMethod(context, mux->webRequest.Get(mIsolate), "onHeadersReceived", {v8::Null(mIsolate)});
                }
            }
        }

        (void) context->Global()->Delete(context, v8Str(mIsolate, "clovernt"));
    }

    if (mIsolate != nullptr) {
        bridge::disposeReflectIsolate(mIsolate);
        Alka::disposeIsolate(mIsolate);
    }
    mAlkaDispatcher = Alka::Dispatcher{};

    if (mAlkaAsyncInited && mAlkaAsync != nullptr) {
        mAlkaAsync->data = nullptr;
        uv_close(reinterpret_cast<uv_handle_t*>(mAlkaAsync),
                 [](uv_handle_t* handle) { delete reinterpret_cast<uv_async_t*>(handle); });
        mAlkaAsync       = nullptr;
        mAlkaAsyncInited = false;
        mAlkaReferenced  = false;
    }

    bridge::clearBindings(*this);
    mEnv     = nullptr;
    mIsolate = nullptr;
    mContext.Reset();
    mRequire.Reset();
    for (auto& cb: mLoaders | std::views::values) {
        if (cb) {
            cb->load.Reset();
            cb->unload.Reset();
            cb->reload.Reset();
            cb->loadUnit.Reset();
            cb->unloadUnit.Reset();
            cb->reloadUnit.Reset();
            cb->supportsSubPlugin = false;
        }
    }
    mLoaders.clear();

    for (auto* binding: mBindings) {
        if (binding != nullptr) {
            binding->alive.store(false, std::memory_order_release);
            binding->record.store(nullptr, std::memory_order_release);
            binding->state.store(nullptr, std::memory_order_release);
        }
    }
    mBindings.clear();
    mHeadersMuxes.clear();
    mRecords.clear();
    for (auto& session: mSessions) {
        session.Reset();
    }
    mSessions.clear();
    mElectron.Reset();
    mApp.Reset();
    mIpcMain.Reset();
    mModuleBuiltin.Reset();
    mModuleCache.Reset();
    mOriginalModuleLoad.Reset();
    mPatchedModuleLoad.Reset();
    mModuleLoadPatched = false;
    mOriginalResolveFilename.Reset();
    mPatchedResolveFilename.Reset();
    mResolveFilenamePatched = false;
    mProcessObj.Reset();
    mOriginalProcessDlopen.Reset();
    mPatchedProcessDlopen.Reset();
    mProcessDlopenPatched = false;
    mLifecycleNotifyHook.Reset();
    mReloadEpochs.clear();
    mActiveOwnerStack.clear();
    mRendererLogListener.Reset();
    mSessionCreatedListener.Reset();
    mAppQuitListener.Reset();
    mRendererEntriesHandled = false;
    mProcessTickCallback.Reset();
    mElectronReady = false;
    mHeadlessReady = false;

    mShutdownHookRegistered = false;
    mShutdownUnloadDone     = false;

    mAttached = false;
}

auto JsRuntime::State::callHandler(const v8::Global<v8::Function>& handler, const std::string_view name) const
        -> Expected<void> {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr || handler.IsEmpty()) {
        return jsError("JS lifecycle handler is not available", CommonErrorCode::Inactive);
    }
    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = mContext.Get(isolate);
    const v8::Context::Scope contextScope(context);
    const v8::TryCatch       tryCatch(isolate);

    v8::Local<v8::String> nameValue;
    if (!v8::String::NewFromUtf8(isolate, name.data(), v8::NewStringType::kNormal, static_cast<int>(name.size()))
                 .ToLocal(&nameValue)) {
        return jsError("failed to build plugin name argument");
    }
    v8::Local<v8::Value> args[] = {nameValue};
    v8::Local<v8::Value> resultValue;
    if (!handler.Get(isolate)->Call(context, context->Global(), 1, args).ToLocal(&resultValue)) {
        if (tryCatch.HasCaught()) {
            logger().error(
                    "Plugin '{}' lifecycle handler threw: {}", name, describeException(isolate, context, tryCatch));
        }
        return jsError(extractExceptionMessage(isolate, context, tryCatch), CommonErrorCode::CallbackFailed);
    }
    if (!resultValue->IsObject()) {
        return {};
    }
    const auto           resultObject = resultValue.As<v8::Object>();
    v8::Local<v8::Value> okValue;
    const bool ok = resultObject->Get(context, v8::String::NewFromUtf8Literal(isolate, "ok")).ToLocal(&okValue) &&
                    okValue->BooleanValue(isolate);
    if (ok) {
        return {};
    }
    std::string          message;
    v8::Local<v8::Value> errorValue;
    if (resultObject->Get(context, v8::String::NewFromUtf8Literal(isolate, "error")).ToLocal(&errorValue) &&
        !errorValue->IsUndefined() && !errorValue->IsNull()) {
        message = extractValueErrorMessage(isolate, context, errorValue);
    }
    return jsError(message.empty() ? "lifecycle handler failed" : message, CommonErrorCode::CallbackFailed);
}

auto JsRuntime::State::callUnitHandler(const v8::Global<v8::Function>&     handler,
                                       Plugin::PluginUnitDescriptor const& unit) const -> Expected<void> {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr || handler.IsEmpty()) {
        return jsError("JS unit lifecycle handler is not available", CommonErrorCode::Inactive);
    }
    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = mContext.Get(isolate);
    const v8::Context::Scope contextScope(context);
    const v8::TryCatch       tryCatch(isolate);

    Alka::ConvertCtx     cx{isolate, context};
    v8::Local<v8::Value> args[] = {Alka::toJs(cx, bridge::PluginUnitDescriptorDto::fromNative(unit))};
    v8::Local<v8::Value> resultValue;
    if (!handler.Get(isolate)->Call(context, context->Global(), 1, args).ToLocal(&resultValue)) {
        if (tryCatch.HasCaught()) {
            logger().error("Sub-plugin '{}' lifecycle handler threw: {}",
                           unit.ownerKey,
                           describeException(isolate, context, tryCatch));
        }
        return jsError(extractExceptionMessage(isolate, context, tryCatch), CommonErrorCode::CallbackFailed);
    }
    if (!resultValue->IsObject()) {
        return {};
    }
    const auto           resultObject = resultValue.As<v8::Object>();
    v8::Local<v8::Value> okValue;
    const bool ok = resultObject->Get(context, v8::String::NewFromUtf8Literal(isolate, "ok")).ToLocal(&okValue) &&
                    okValue->BooleanValue(isolate);
    if (ok) {
        return {};
    }
    std::string          message;
    v8::Local<v8::Value> errorValue;
    if (resultObject->Get(context, v8::String::NewFromUtf8Literal(isolate, "error")).ToLocal(&errorValue) &&
        !errorValue->IsUndefined() && !errorValue->IsNull()) {
        message = extractValueErrorMessage(isolate, context, errorValue);
    }
    return jsError(message.empty() ? "unit lifecycle handler failed" : message, CommonErrorCode::CallbackFailed);
}

auto JsRuntime::State::dispatchLifecycle(const LifecycleOp op, const std::string_view name) -> Expected<void> {
    switch (op) {
    case LifecycleOp::Load: {
        std::shared_ptr<Plugin::JsPlugin> plugin;
        {
            std::lock_guard lock(mMutex);
            for (auto const& queued: mQueue) {
                if (queued && Plugin::Detail::ownerKeyOf(*queued) == name) {
                    plugin = queued;
                    break;
                }
            }
        }
        if (!plugin) {
            return jsError("JS plugin is not queued: " + std::string(name), CommonErrorCode::NotFound);
        }
        return bridge::PluginLifecycle::load(*this, *plugin);
    }
    case LifecycleOp::Unload:
        return bridge::PluginLifecycle::unload(*this, name);
    case LifecycleOp::Reload:
        return bridge::PluginLifecycle::reload(*this, name);
    }
    return jsError("unknown lifecycle operation");
}

auto JsRuntime::State::runOnMainThread(std::function<Expected<void>()> action) const -> Expected<void> {
    v8::Isolate* isolate;
    {
        std::lock_guard lock(mMutex);
        if (mIsolate == nullptr || !mAsyncInited || mDetaching) {
            return jsError("JS runtime is not attached", CommonErrorCode::Inactive);
        }
        isolate = mIsolate;
    }
    if (isOnMainThread()) {
        const v8::Isolate::Scope isolateScope(isolate);
        return action();
    }

    PendingOp pending{.action = std::move(action), .promise = {}};
    auto      future = pending.promise.get_future();
    {
        std::lock_guard lock(mMutex);
        if (mIsolate == nullptr || !mAsyncInited || mDetaching) {
            return jsError("JS runtime detached", CommonErrorCode::Inactive);
        }
        {
            std::lock_guard queueLock(mLifecycleQueueMutex);
            mLifecycleQueue.push_back(std::move(pending));
        }
        if (const int rc = uv_async_send(mLifecycleAsync); rc != 0) {
            std::lock_guard queueLock(mLifecycleQueueMutex);
            if (!mLifecycleQueue.empty()) {
                mLifecycleQueue.pop_back();
            }
            return jsError(std::string("failed to signal JS thread: ") + uv_strerror(rc),
                           CommonErrorCode::OperationFailed);
        }
    }
    return future.get();
}

auto JsRuntime::State::runLifecycle(const LifecycleOp op, const std::string_view name) -> Expected<void> {
    return runOnMainThread([this, op, key = std::string(name)] { return dispatchLifecycle(op, key); });
}

void JsRuntime::State::onLifecycleAsync(uv_async_t* handle) {
    auto* self = static_cast<State*>(handle->data);
    if (self == nullptr) {
        return;
    }
    std::vector<PendingOp> ops;
    {
        std::lock_guard lock(self->mLifecycleQueueMutex);
        ops.swap(self->mLifecycleQueue);
    }

    v8::Isolate* isolate = self->mIsolate;
    if (isolate == nullptr) {
        for (auto& op: ops) {
            op.promise.set_value(jsError("JS runtime detached", CommonErrorCode::Inactive));
        }
        return;
    }

    v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope    handleScope(isolate);

    for (auto& [action, promise]: ops) {
        Expected<void> outcome;
        try {
            outcome = action ? action() : jsError("empty lifecycle action");
        } catch (const std::exception& exception) {
            logger().error("JsRuntime lifecycle dispatch faulted: {}", exception.what());
            outcome = jsError(std::string("lifecycle dispatch faulted: ") + exception.what(),
                              CommonErrorCode::OperationFailed);
        } catch (...) {
            logger().error("JsRuntime lifecycle dispatch faulted with an unknown exception");
            outcome = jsError("lifecycle dispatch faulted", CommonErrorCode::OperationFailed);
        }
        promise.set_value(std::move(outcome));
    }
}

void JsRuntime::State::drainLifecycleQueue(const Expected<void>& reason) {
    std::vector<PendingOp> ops;
    {
        std::lock_guard lock(mLifecycleQueueMutex);
        ops.swap(mLifecycleQueue);
    }
    for (auto& op: ops) {
        op.promise.set_value(reason);
    }
}

bool JsRuntime::State::registerLoaderCallbacks(std::string id, const bridge::PluginLoaderConfigDto& config) {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr) {
        return false;
    }
    auto       callbacks = std::make_shared<LoaderCallbacks>();
    const auto store     = [&](const auto& fn, v8::Global<v8::Function>& slot) {
        if (fn.valid() && fn.belongsTo(isolate)) {
            const auto local = fn.local(isolate);
            if (!local.IsEmpty() && local->IsFunction()) {
                slot.Reset(isolate, local.template As<v8::Function>());
            }
        }
    };
    store(config.load, callbacks->load);
    store(config.unload, callbacks->unload);
    store(config.reload, callbacks->reload);
    if (config.loadUnit) {
        store(*config.loadUnit, callbacks->loadUnit);
    }
    if (config.unloadUnit) {
        store(*config.unloadUnit, callbacks->unloadUnit);
    }
    if (config.reloadUnit) {
        store(*config.reloadUnit, callbacks->reloadUnit);
    }
    callbacks->supportsSubPlugin = !callbacks->loadUnit.IsEmpty() && !callbacks->unloadUnit.IsEmpty();

    std::lock_guard lock(mMutex);
    if (mLoaders.contains(id)) {
        return false;
    }
    mLoaders.emplace(std::move(id), std::move(callbacks));
    return true;
}

void JsRuntime::State::unregisterLoaderCallbacks(const std::string_view id) {
    {
        std::lock_guard lock(mMutex);
        if (const auto it = mLoaders.find(id); it != mLoaders.end()) {
            std::shared_ptr<LoaderCallbacks> removed = std::move(it->second);
            mLoaders.erase(it);
        }
    }
}

bool JsRuntime::State::loaderSupportsSubPlugin(const std::string_view id) const noexcept {
    std::lock_guard lock(mMutex);
    const auto      it = mLoaders.find(id);
    return it != mLoaders.end() && it->second != nullptr && it->second->supportsSubPlugin;
}

auto JsRuntime::State::loaderLifecycle(const std::string_view id,
                                       const LifecycleOp      op,
                                       const std::string_view name) const -> Expected<void> {
    return runOnMainThread([this, loaderId = std::string(id), op, pluginName = std::string(name)]() -> Expected<void> {
        std::shared_ptr<LoaderCallbacks> cb;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoaders.find(loaderId);
            if (it == mLoaders.end() || !it->second) {
                return jsError("loader not registered: " + loaderId, CommonErrorCode::NotFound);
            }
            cb = it->second;
        }
        const v8::Global<v8::Function>& handler = op == LifecycleOp::Load     ? cb->load
                                                  : op == LifecycleOp::Unload ? cb->unload
                                                                              : cb->reload;
        return callHandler(handler, pluginName);
    });
}

auto JsRuntime::State::loaderUnitLifecycle(const std::string_view              id,
                                           const LifecycleOp                   op,
                                           Plugin::PluginUnitDescriptor const& unit) const -> Expected<void> {
    return runOnMainThread([this, loaderId = std::string(id), op, desc = unit]() -> Expected<void> {
        std::shared_ptr<LoaderCallbacks> cb;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoaders.find(loaderId);
            if (it == mLoaders.end() || !it->second) {
                return jsError("loader not registered: " + loaderId, CommonErrorCode::NotFound);
            }
            if (!it->second->supportsSubPlugin) {
                return jsError("loader '" + loaderId + "' does not support mixed sub-plugins",
                               CommonErrorCode::Unsupported);
            }
            cb = it->second;
        }
        if (op == LifecycleOp::Load) {
            return callUnitHandler(cb->loadUnit, desc);
        }
        if (op == LifecycleOp::Unload) {
            return callUnitHandler(cb->unloadUnit, desc);
        }
        if (!cb->reloadUnit.IsEmpty()) {
            return callUnitHandler(cb->reloadUnit, desc);
        }
        if (auto unloaded = callUnitHandler(cb->unloadUnit, desc); !unloaded) {
            return unloaded;
        }
        return callUnitHandler(cb->loadUnit, desc);
    });
}

int JsRuntime::State::runEventLoopOnce() const {
    v8::Isolate* isolate;
    {
        std::lock_guard lock(mMutex);
        isolate = mIsolate;
    }
    if (isolate == nullptr || !isOnMainThread()) {
        return 0;
    }
    if (auto* loop = node::GetCurrentEventLoop(isolate); loop != nullptr) {
        return uv_run(loop, UV_RUN_ONCE);
    }
    return 0;
}

auto JsRuntime::State::requireModule(const v8::Local<v8::Context> context, const std::string& path) const
        -> v8::MaybeLocal<v8::Value> {
    v8::Isolate*          isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    v8::Local<v8::Object> moduleObj;
    if (!mModuleBuiltin.IsEmpty()) {
        moduleObj = mModuleBuiltin.Get(isolate);
    } else if (!mRequire.IsEmpty()) {
        v8::Local<v8::Value> moduleArgs[] = {v8::String::NewFromUtf8Literal(isolate, "module")};
        v8::Local<v8::Value> moduleValue;
        if (mRequire.Get(isolate)->Call(context, context->Global(), 1, moduleArgs).ToLocal(&moduleValue) &&
            moduleValue->IsObject()) {
            moduleObj = moduleValue.As<v8::Object>();
        }
    }
    if (moduleObj.IsEmpty()) {
        return {};
    }
    const auto createRequireValue = getProp(context, moduleObj, "createRequire");
    if (createRequireValue.IsEmpty() || !createRequireValue->IsFunction()) {
        return {};
    }
    const v8::Local<v8::Value> pathValue        = v8Str(isolate, path);
    v8::Local<v8::Value>       createReqArgs[1] = {pathValue};
    v8::Local<v8::Value>       userRequireValue;
    if (!createRequireValue.As<v8::Function>()->Call(context, moduleObj, 1, createReqArgs).ToLocal(&userRequireValue) ||
        !userRequireValue->IsFunction()) {
        return {};
    }
    v8::Local<v8::Value> entryArgs[1] = {pathValue};
    return userRequireValue.As<v8::Function>()->Call(context, context->Global(), 1, entryArgs);
}

auto JsRuntime::State::loadEntryModule(const v8::Local<v8::Context>      context,
                                       const std::filesystem::path&      entryPath,
                                       const std::uint64_t               epoch,
                                       const std::optional<std::string>& format) const -> Expected<ModuleLoadOutcome> {
    v8::Isolate* const isolate  = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    const std::string  pathStr  = entryPath.string();
    const auto         ext      = entryPath.extension().string();
    const bool         forceCjs = (ext == ".cjs") || (format && *format == "cjs" && ext != ".mjs");
    const bool         forceEsm = (ext == ".mjs") || (format && *format == "esm" && ext != ".cjs");

    if (forceCjs || (epoch == 0 && !forceEsm)) {
        const v8::TryCatch   reqCatch(isolate);
        v8::Local<v8::Value> syncExports;
        if (requireModule(context, pathStr).ToLocal(&syncExports)) {
            return ModuleLoadOutcome{.isAsync = false, .exports = syncExports};
        }
        std::string errCode;
        if (reqCatch.HasCaught() && !reqCatch.Exception().IsEmpty() && reqCatch.Exception()->IsObject()) {
            if (const auto codeVal = getProp(context, reqCatch.Exception().As<v8::Object>(), "code");
                !codeVal.IsEmpty() && codeVal->IsString()) {
                errCode = toUtf8(isolate, codeVal);
            }
        }
        if (forceCjs || (errCode != "ERR_REQUIRE_ESM" && errCode != "ERR_REQUIRE_ASYNC_MODULE" &&
                         errCode != "ERR_INTERNAL_ASSERTION")) {
            if (reqCatch.HasCaught()) {
                logger().error(
                        "Module '{}' failed to load: {}", pathStr, describeException(isolate, context, reqCatch));
            }
            return jsError(reqCatch.HasCaught() ? extractExceptionMessage(isolate, context, reqCatch)
                                                : "module require failed",
                           CommonErrorCode::CallbackFailed);
        }
    } else if (epoch == 0 && forceEsm && ext == ".mjs") {
        const v8::TryCatch   reqCatch(isolate);
        v8::Local<v8::Value> syncExports;
        if (requireModule(context, pathStr).ToLocal(&syncExports)) {
            return ModuleLoadOutcome{.isAsync = false, .exports = syncExports};
        }
        std::string errCode;
        if (reqCatch.HasCaught() && !reqCatch.Exception().IsEmpty() && reqCatch.Exception()->IsObject()) {
            if (const auto codeVal = getProp(context, reqCatch.Exception().As<v8::Object>(), "code");
                !codeVal.IsEmpty() && codeVal->IsString()) {
                errCode = toUtf8(isolate, codeVal);
            }
        }
        if (errCode != "ERR_REQUIRE_ESM" && errCode != "ERR_REQUIRE_ASYNC_MODULE" &&
            errCode != "ERR_INTERNAL_ASSERTION") {
            if (reqCatch.HasCaught()) {
                logger().error(
                        "Module '{}' failed to load: {}", pathStr, describeException(isolate, context, reqCatch));
            }
            return jsError(reqCatch.HasCaught() ? extractExceptionMessage(isolate, context, reqCatch)
                                                : "ESM require failed",
                           CommonErrorCode::CallbackFailed);
        }
    }

    static constexpr std::string_view kImportSrc =
            "(function(p, epoch) {\n"
            "  const { pathToFileURL } = process.getBuiltinModule('node:url');\n"
            "  const Module = process.getBuiltinModule('node:module');\n"
            "  if (typeof Module.__cloverntImport !== 'function') {\n"
            "    const helper = new Module('clovernt:esm-importer');\n"
            "    helper._compile('module.exports = (href) => import(href);', 'clovernt-esm-importer.cjs');\n"
            "    Module.__cloverntImport = helper.exports;\n"
            "  }\n"
            "  const u = pathToFileURL(p);\n"
            "  if (epoch > 0) u.searchParams.set('v', String(epoch));\n"
            "  return Module.__cloverntImport(u.href);\n"
            "})";
    const v8::TryCatch    impCatch(isolate);
    v8::Local<v8::Script> script;
    if (!v8::Script::Compile(context, v8Str(isolate, kImportSrc)).ToLocal(&script)) {
        return jsError(extractExceptionMessage(isolate, context, impCatch), CommonErrorCode::CallbackFailed);
    }
    v8::Local<v8::Value> fnVal;
    if (!script->Run(context).ToLocal(&fnVal) || !fnVal->IsFunction()) {
        return jsError("failed to compile dynamic import bootstrap", CommonErrorCode::CallbackFailed);
    }
    v8::Local<v8::Value> argv[2] = {v8Str(isolate, pathStr), v8::Number::New(isolate, static_cast<double>(epoch))};
    v8::Local<v8::Value> retVal;
    if (!fnVal.As<v8::Function>()->Call(context, context->Global(), 2, argv).ToLocal(&retVal) || !retVal->IsPromise()) {
        if (impCatch.HasCaught()) {
            logger().error("Module '{}' import() threw: {}", pathStr, describeException(isolate, context, impCatch));
        }
        return jsError(impCatch.HasCaught() ? extractExceptionMessage(isolate, context, impCatch)
                                            : "dynamic import() did not return a Promise",
                       CommonErrorCode::CallbackFailed);
    }

    const auto promise = retVal.As<v8::Promise>();
    isolate->PerformMicrotaskCheckpoint();
    if (promise->State() == v8::Promise::kFulfilled) {
        return ModuleLoadOutcome{.isAsync = false, .exports = promise->Result()};
    }
    if (promise->State() == v8::Promise::kRejected) {
        const auto errVal = promise->Result();
        const auto msg    = extractValueErrorMessage(isolate, context, errVal);
        logger().error("Module '{}' ESM evaluation failed: {}", pathStr, msg);
        return jsError(msg.empty() ? "ESM evaluation rejected" : msg, CommonErrorCode::CallbackFailed);
    }
    return ModuleLoadOutcome{.isAsync = true, .promise = promise};
}

v8::Local<v8::Value> JsRuntime::State::buildPluginInfoArray(const v8::Local<v8::Context> context) const {
    v8::Isolate* isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();

    std::vector<std::shared_ptr<Plugin::JsPlugin>> snapshot;
    {
        std::lock_guard lock(mMutex);
        snapshot = mQueue;
    }

    std::vector<bridge::PluginListDto> dtos;
    dtos.reserve(snapshot.size());
    for (auto const& plugin: snapshot) {
        if (!plugin) {
            continue;
        }
        bridge::PluginListDto dto;
        dto.name = std::string(plugin->name());
        if (plugin->mainEntry()) {
            dto.main = plugin->mainEntry()->string();
        }
        if (plugin->preloadEntry()) {
            dto.preload = plugin->preloadEntry()->string();
        }
        if (plugin->rendererEntry()) {
            dto.renderer = plugin->rendererEntry()->string();
        }
        dtos.push_back(std::move(dto));
    }

    Alka::ConvertCtx cx{isolate, context};
    return Alka::toJs(cx, dtos);
}

void JsRuntime::State::tickCallback() {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr) {
        return;
    }
    const auto context = mContext.Get(isolate);
    if (mProcessTickCallback.IsEmpty()) {
        if (const auto processVal = getProp(context, context->Global(), "process");
            !processVal.IsEmpty() && processVal->IsObject()) {
            if (const auto tickVal = getProp(context, processVal.As<v8::Object>(), "_tickCallback");
                !tickVal.IsEmpty() && tickVal->IsFunction()) {
                mProcessTickCallback.Reset(isolate, tickVal.As<v8::Function>());
            }
        }
    }
    if (!mProcessTickCallback.IsEmpty()) {
        const v8::TryCatch tryCatch(isolate);
        (void) mProcessTickCallback.Get(isolate)->Call(context, context->Global(), 0, nullptr);
        if (tryCatch.HasCaught()) {
            logger().warn("process._tickCallback failed: {}", describeException(isolate, context, tryCatch));
        }
    }
}

void JsRuntime::State::registerPreloadOn(const v8::Local<v8::Context> context,
                                         const v8::Local<v8::Object>  session,
                                         const std::string&           id,
                                         const std::string&           filePath) {
    v8::Isolate*       isolate = v8::Isolate::GetCurrent();
    const v8::TryCatch tryCatch(isolate);
    const auto         options = v8::Object::New(isolate);
    setProp(context, options, "type", v8Str(isolate, "frame"));
    setProp(context, options, "id", v8Str(isolate, id));
    setProp(context, options, "filePath", v8Str(isolate, filePath));
    invokeMethod(context, session, "registerPreloadScript", {options});
    if (tryCatch.HasCaught()) {
        logger().error("registerPreloadScript({}) failed: {}", id, describeException(isolate, context, tryCatch));
    }
}

void JsRuntime::State::unregisterPreloadOn(const v8::Local<v8::Context> context,
                                           const v8::Local<v8::Object>  session,
                                           const std::string&           id) {
    v8::Isolate*       isolate = v8::Isolate::GetCurrent();
    const v8::TryCatch tryCatch(isolate);
    invokeMethod(context, session, "unregisterPreloadScript", {v8Str(isolate, id)});
    if (tryCatch.HasCaught()) {
        logger().warn("unregisterPreloadScript({}) failed: {}", id, describeException(isolate, context, tryCatch));
    }
}

void JsRuntime::State::reloadAllWindows() const {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr || mElectron.IsEmpty()) {
        return;
    }
    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = mContext.Get(isolate);
    const v8::Context::Scope contextScope(context);
    const v8::TryCatch       tryCatch(isolate);
    const auto               webContentsVal = getProp(context, mElectron.Get(isolate), "webContents");
    if (webContentsVal.IsEmpty() || !webContentsVal->IsObject()) {
        return;
    }
    const auto           webContents = webContentsVal.As<v8::Object>();
    const auto           getAllVal   = getProp(context, webContents, "getAllWebContents");
    v8::Local<v8::Value> allVal;
    if (getAllVal.IsEmpty() || !getAllVal->IsFunction() ||
        !getAllVal.As<v8::Function>()->Call(context, webContents, 0, nullptr).ToLocal(&allVal) || !allVal->IsArray()) {
        return;
    }
    const auto all = allVal.As<v8::Array>();
    for (std::uint32_t i = 0; i < all->Length(); ++i) {
        v8::Local<v8::Value> wcVal;
        if (!all->Get(context, i).ToLocal(&wcVal) || !wcVal->IsObject()) {
            continue;
        }
        const auto           wc         = wcVal.As<v8::Object>();
        const auto           getTypeVal = getProp(context, wc, "getType");
        v8::Local<v8::Value> typeVal;
        if (getTypeVal.IsEmpty() || !getTypeVal->IsFunction() ||
            !getTypeVal.As<v8::Function>()->Call(context, wc, 0, nullptr).ToLocal(&typeVal)) {
            continue;
        }
        if (toUtf8(isolate, typeVal) == "window") {
            invokeMethod(context, wc, "reload", {});
        }
    }
}

Logger& JsRuntime::State::logger() {
    return Core::coreLogger();
}

void JsRuntime::ensureStaticPools() {
    (void) selfCellPool();
    (void) pluginBindingPool();
}

LoggerHandle& JsRuntime::State::loggerHandle(const std::string& scope) {
    std::lock_guard lock(mLoggerMutex);
    if (const auto it = mLoggers.find(scope); it != mLoggers.end()) {
        return it->second;
    }
    return mLoggers.emplace(scope, LoggerHandle{LoggerRegistry::getInstance().getOrCreate(scope)}).first->second;
}

std::shared_ptr<Logger> JsRuntime::State::resolveLogger(const std::string& scope) {
    return loggerHandle(scope).logger;
}

std::shared_ptr<Logger> JsRuntime::State::resolveRendererLogger(const std::string& scope) {
    std::string resolved = scope;
    {
        std::lock_guard lock(mLoggerMutex);
        if (!mRendererScopes.contains(scope)) {
            if (constexpr std::size_t maxScopes = 256; mRendererScopes.size() < maxScopes) {
                mRendererScopes.insert(scope);
            } else {
                resolved = "renderer";
            }
        }
    }
    return resolveLogger(resolved);
}

JsRuntime::JsRuntime(Callbacks callbacks) : mState(std::make_unique<State>(std::move(callbacks))) {}

JsRuntime::~JsRuntime() = default;

void JsRuntime::attach(const Platform::EnvironmentContext& environment) const {
    mState->attach(environment.env, environment.isolate, environment.context, environment.require, environment.coreDir);
}

void JsRuntime::detach() const {
    mState->detach();
}

void JsRuntime::driveQueuedPlugins() const {
    mState->driveQueuedPlugins();
}

auto JsRuntime::enqueue(std::shared_ptr<Plugin::JsPlugin> plugin) const -> Expected<void> {
    return mState->enqueue(std::move(plugin));
}

void JsRuntime::forget(const std::string_view name) const {
    mState->forget(name);
}

bool JsRuntime::isReady() const noexcept {
    return mState->isElectronReady();
}

void JsRuntime::reloadWindows() const {
    mState->requestReloadWindows();
}

auto JsRuntime::loadPlugin(const std::string_view name) const -> Expected<void> {
    return mState->loadPlugin(name);
}

auto JsRuntime::unloadPlugin(const std::string_view name) const -> Expected<void> {
    return mState->unloadPlugin(name);
}

auto JsRuntime::reloadPlugin(const std::string_view name) const -> Expected<void> {
    return mState->reloadPlugin(name);
}

} // namespace CloverNT::Core::Modules
