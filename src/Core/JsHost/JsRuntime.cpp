#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Bindings/RuntimeBinding.hpp>
#include <CloverNT/Core/JsHost/Binding.hpp>
#include <CloverNT/Core/JsHost/EsmLoader.hpp>
#include <CloverNT/Core/JsHost/EventDecoratorRegistry.hpp>
#include <CloverNT/Core/JsHost/HostPlatform.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>
#include <CloverNT/Core/JsHost/Lifecycle.hpp>
#include <CloverNT/Core/JsHost/ModuleResolver.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Plugin/PluginResolver.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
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

namespace CloverNT::Core::JsHost {

namespace {

    struct SelfCellPool {
        std::mutex                           mutex;
        std::deque<JsRuntimeState::SelfCell> items;
    };

    auto SelfCellPoolInstance() -> SelfCellPool& {
        static SelfCellPool pool;
        return pool;
    }

    auto AllocateSelfCell(JsRuntimeState* owner) -> JsRuntimeState::SelfCell* {
        auto& [mutex, items] = SelfCellPoolInstance();
        std::lock_guard lock(mutex);
        auto&           cell = items.emplace_back();
        cell.state.store(owner, std::memory_order_release);
        return &cell;
    }

    void RunDeferredMainThreadCleanup(std::unique_ptr<JsRuntimeState::DeferredCleanup> deferred) noexcept {
        if (!deferred) {
            return;
        }
        if (deferred->lifecycleAsync != nullptr) {
            deferred->lifecycleAsync->data = nullptr;
            uv_close(reinterpret_cast<uv_handle_t*>(deferred->lifecycleAsync),
                     [](uv_handle_t* handle) { delete reinterpret_cast<uv_async_t*>(handle); });
            deferred->lifecycleAsync = nullptr;
        }
        if (deferred->alkaAsync != nullptr) {
            deferred->alkaAsync->data = nullptr;
            uv_close(reinterpret_cast<uv_handle_t*>(deferred->alkaAsync),
                     [](uv_handle_t* handle) { delete reinterpret_cast<uv_async_t*>(handle); });
            deferred->alkaAsync = nullptr;
        }
        if (deferred->isolate != nullptr) {
            const v8::Isolate::Scope isolateScope(deferred->isolate);
            const v8::HandleScope    handleScope(deferred->isolate);
            if (deferred->esmLoader) {
                deferred->esmLoader->detach(deferred->isolate);
                deferred->esmLoader.reset();
            }
            for (auto& node: deferred->managedExternals | std::views::values) {
                if (node) {
                    node->weakRef.ClearWeak();
                    node->weakRef.Reset();
                }
            }
            deferred->managedExternals.clear();
            DisposeJsEventDecorators(deferred->isolate);
            DisposeReflectIsolate(deferred->isolate);
            Alka::disposeIsolate(deferred->isolate);
        }
    }

} // namespace

JsRuntimeState::JsPluginRecord::JsPluginRecord()  = default;
JsRuntimeState::JsPluginRecord::~JsPluginRecord() = default;

JsRuntimeState::JsRuntimeState(JsRuntime::Callbacks callbacks)
    : mSelfCell(AllocateSelfCell(this)), mHostPlatform(CreateHostPlatform()), mCallbacks(std::move(callbacks)) {}

JsRuntimeState::~JsRuntimeState() {
    detach();
    if (mSelfCell != nullptr) {
        mSelfCell->state.store(nullptr, std::memory_order_release);
    }
}

auto JsRuntimeState::allocatePluginBinding(JsPluginRecord* record) -> std::shared_ptr<PluginBinding> {
    auto binding = std::make_shared<PluginBinding>();
    binding->state.store(this, std::memory_order_release);
    binding->record.store(record, std::memory_order_release);
    binding->alive.store(true, std::memory_order_release);
    {
        std::lock_guard lock(mMutex);
        std::erase_if(mBindings, [](const std::weak_ptr<PluginBinding>& wp) { return wp.expired(); });
        mBindings.push_back(binding);
    }
    if (record != nullptr) {
        record->binding = binding;
    }
    return binding;
}

bool JsRuntimeState::addSession(v8::Isolate* isolate, const v8::Local<v8::Object> session) {
    if (isolate == nullptr || session.IsEmpty()) {
        return false;
    }
    std::erase_if(mSessions, [](const std::unique_ptr<SessionEntry>& e) { return !e || e->weakSession.IsEmpty(); });
    for (const auto& existing: mSessions) {
        if (existing && !existing->weakSession.IsEmpty() && existing->weakSession.Get(isolate)->StrictEquals(session)) {
            return false;
        }
    }
    auto entry       = std::make_unique<SessionEntry>();
    entry->stateCell = mSelfCell;
    auto* rawEntry   = entry.get();
    entry->weakSession.Reset(isolate, session);
    entry->weakSession.SetWeak(rawEntry, &JsRuntimeState::onSessionCollected, v8::WeakCallbackType::kParameter);
    mSessions.push_back(std::move(entry));
    return true;
}

void JsRuntimeState::onSessionCollected(const v8::WeakCallbackInfo<SessionEntry>& data) {
    auto* entry = data.GetParameter();
    if (entry == nullptr) {
        return;
    }
    auto* state = entry->stateCell != nullptr ? entry->stateCell->state.load(std::memory_order_acquire) : nullptr;
    if (state == nullptr) {
        return;
    }
    for (auto it = state->mSessions.begin(); it != state->mSessions.end(); ++it) {
        if (it->get() == entry) {
            auto owned = std::move(*it);
            state->mSessions.erase(it);
            if (owned) {
                owned->weakSession.Reset();
            }
            return;
        }
    }
}

auto JsRuntimeState::trackManagedExternalRaw(v8::Isolate* isolate, void* rawPtr, std::shared_ptr<void> payload)
        -> v8::Local<v8::External> {
    const auto ext  = v8::External::New(isolate, rawPtr);
    auto       node = std::make_unique<ManagedExternalNode>();
    node->stateCell = mSelfCell;
    node->payload   = std::move(payload);
    node->weakRef.Reset(isolate, ext);
    auto* rawNode = node.get();
    node->weakRef.SetWeak(rawNode, &JsRuntimeState::onManagedExternalCollected, v8::WeakCallbackType::kParameter);
    {
        std::lock_guard lock(mManagedExternalsMutex);
        mManagedExternals.emplace(rawNode, std::move(node));
    }
    return ext;
}

void JsRuntimeState::onManagedExternalCollected(const v8::WeakCallbackInfo<ManagedExternalNode>& data) {
    auto* node = data.GetParameter();
    if (node == nullptr) {
        return;
    }
    auto* state = node->stateCell != nullptr ? node->stateCell->state.load(std::memory_order_acquire) : nullptr;
    if (state == nullptr) {
        return;
    }
    std::unique_ptr<ManagedExternalNode> owned;
    {
        std::lock_guard lock(state->mManagedExternalsMutex);
        if (const auto it = state->mManagedExternals.find(node); it != state->mManagedExternals.end()) {
            owned = std::move(it->second);
            state->mManagedExternals.erase(it);
        }
    }
    if (owned) {
        owned->weakRef.Reset();
    }
}

void JsRuntimeState::clearManagedExternals() noexcept {
    std::unordered_map<ManagedExternalNode*, std::unique_ptr<ManagedExternalNode>> doomed;
    {
        std::lock_guard lock(mManagedExternalsMutex);
        doomed.swap(mManagedExternals);
    }
    for (auto& node: doomed | std::views::values) {
        if (node) {
            node->weakRef.ClearWeak();
            node->weakRef.Reset();
        }
    }
}

bool JsRuntimeState::isAttached() const {
    std::lock_guard lock(mMutex);
    return mIsolate != nullptr && !mDetaching;
}

bool JsRuntimeState::isElectronReady() const noexcept {
    std::lock_guard lock(mMutex);
    return mAttached && mIsolate != nullptr && !mDetaching && (mElectronReady || mHeadlessReady);
}

bool JsRuntimeState::isOnMainThread() const noexcept {
    const uv_thread_t self = uv_thread_self();
    return uv_thread_equal(&self, &mMainThread) != 0;
}

void JsRuntimeState::onNodeEnvironmentCleanup(void* arg) {
    auto* cell = static_cast<SelfCell*>(arg);
    if (cell == nullptr) {
        return;
    }
    if (auto* state = cell->state.load(std::memory_order_acquire); state != nullptr) {
        {
            std::lock_guard lock(state->mMutex);
            state->mNodeCleanupHookRegistered = false;
        }
        state->detach();
        return;
    }
    std::unique_ptr<DeferredCleanup> deferred;
    {
        std::lock_guard lock(cell->deferredMutex);
        deferred = std::move(cell->deferred);
    }
    RunDeferredMainThreadCleanup(std::move(deferred));
}

void JsRuntimeState::attach(node::Environment*           env,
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

    node::AddEnvironmentCleanupHook(isolate, &JsRuntimeState::onNodeEnvironmentCleanup, mSelfCell);
    {
        std::lock_guard lock(mMutex);
        mNodeCleanupHookRegistered = true;
    }

    {
        bool                  needRequire = false;
        std::filesystem::path coreDirCopy;
        {
            std::lock_guard lock(mMutex);
            needRequire = mRequire.IsEmpty();
            coreDirCopy = mCoreDir;
        }
        if (needRequire) {
            const v8::TryCatch      tryCatch(isolate);
            v8::Local<v8::Object>   moduleBuiltinLocal;
            v8::Local<v8::Function> requireLocal;
            if (const auto procVal = GetProperty(context, context->Global(), "process");
                !procVal.IsEmpty() && procVal->IsObject()) {
                if (const auto getBuiltin = GetProperty(context, procVal.As<v8::Object>(), "getBuiltinModule");
                    !getBuiltin.IsEmpty() && getBuiltin->IsFunction()) {
                    v8::Local<v8::Value> modArg = v8::String::NewFromUtf8Literal(isolate, "module");
                    v8::Local<v8::Value> modVal;
                    if (getBuiltin.As<v8::Function>()->Call(context, procVal, 1, &modArg).ToLocal(&modVal) &&
                        modVal->IsObject()) {
                        moduleBuiltinLocal = modVal.As<v8::Object>();
                        if (const auto createReq = GetProperty(context, moduleBuiltinLocal, "createRequire");
                            !createReq.IsEmpty() && createReq->IsFunction()) {
                            const auto anchor = (coreDirCopy.empty() ? std::filesystem::current_path() : coreDirCopy) /
                                                "clover.json";
                            v8::Local<v8::Value> anchorArg = V8Str(isolate, anchor.string());
                            v8::Local<v8::Value> reqFn;
                            if (createReq.As<v8::Function>()->Call(context, modVal, 1, &anchorArg).ToLocal(&reqFn) &&
                                reqFn->IsFunction()) {
                                requireLocal = reqFn.As<v8::Function>();
                            }
                        }
                    }
                }
            }
            if (!moduleBuiltinLocal.IsEmpty() || !requireLocal.IsEmpty()) {
                std::lock_guard lock(mMutex);
                if (!moduleBuiltinLocal.IsEmpty()) {
                    mModuleBuiltin.Reset(isolate, moduleBuiltinLocal);
                }
                if (!requireLocal.IsEmpty()) {
                    mRequire.Reset(isolate, requireLocal);
                }
            }
        }
    }

    if (auto* loop = node::GetCurrentEventLoop(isolate); loop != nullptr) {
        if (!mAsyncInited) {
            auto* handle = new uv_async_t{};
            handle->data = this;
            if (uv_async_init(loop, handle, &JsRuntimeState::onLifecycleAsync) == 0) {
                if (mHostPlatform->isHeadless()) {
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
            if (uv_async_init(loop, alkaHandle, &JsRuntimeState::onAlkaAsync) == 0) {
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

    InstallReflectBufferAllocator(isolate);
    Bindings::EnsureAlkaClasses(isolate);

    if (auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>()) {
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
        node::AddLinkedBinding(env, "clovernt", &LinkedBinding::registerBinding, mSelfCell);
    }

    CloverntGlobal::install(*this);
    CloverContext::setShuttingDown(false);
    ModuleResolver::install(*this);
    mEsmLoader = std::make_unique<EsmLoader>(*this);
    mEsmLoader->attach(isolate, context);
    mHostPlatform->onRuntimeAttached(*this, isolate, context);
}

void JsRuntimeState::driveQueuedPlugins() {
    drivePendingPlugins();
}

void JsRuntimeState::onBootAsyncPluginSettled(const std::string_view key,
                                              const bool             ok,
                                              const std::string_view error,
                                              const bool             touchesView) {
    if (ok && touchesView) {
        std::lock_guard lock(mMutex);
        mBootAnyLoadedTouchesView = true;
    }
    if (mCallbacks.onPluginResult) {
        mCallbacks.onPluginResult(key, ok, error);
    }
    {
        std::lock_guard lock(mMutex);
        if (mBootPendingAsyncCount > 0) {
            --mBootPendingAsyncCount;
        }
    }
    maybeFinishBootDrive();
}

void JsRuntimeState::maybeFinishBootDrive() {
    bool shouldFinish;
    bool touchesView;
    bool hasHook;
    {
        std::lock_guard lock(mMutex);
        if (mBootDriveInProgress || mBootPendingAsyncCount > 0) {
            return;
        }
        shouldFinish              = true;
        touchesView               = mBootAnyLoadedTouchesView;
        mBootAnyLoadedTouchesView = false;
        hasHook                   = !mLifecycleNotifyHook.IsEmpty();
    }
    if (!shouldFinish) {
        return;
    }
    if (!mHostPlatform->isHeadless() && touchesView && !hasHook) {
        if (isOnMainThread()) {
            reloadAllWindows();
        } else {
            requestReloadWindows();
        }
    }
    if (mCallbacks.onPluginsDone) {
        mCallbacks.onPluginsDone();
    }
}

void JsRuntimeState::drivePendingPlugins() {
    std::vector<std::shared_ptr<CloverNT::Plugin::JsPlugin>> snapshot;
    {
        std::lock_guard lock(mMutex);
        if (!mAttached || mIsolate == nullptr || mDetaching) {
            return;
        }
        snapshot                  = mQueue;
        mBootDriveInProgress      = true;
        mBootAnyLoadedTouchesView = false;
    }
    if (!snapshot.empty() && mCallbacks.onLoadStarting) {
        mCallbacks.onLoadStarting();
    }
    for (const auto& plugin: snapshot) {
        if (!plugin) {
            continue;
        }
        const std::string key = Plugin::OwnerKeyOf(*plugin);
        bool              alreadyLoaded{};
        {
            std::lock_guard lock(mMutex);
            alreadyLoaded = mRecords.contains(key);
        }
        if (alreadyLoaded) {
            continue;
        }

        Expected<JsLoadStatus> loadStatus = JsLoadStatus::Loaded;
        if (isOnMainThread()) {
            loadStatus = PluginLifecycle::load(*this, *plugin, 0, /*reportBootResult=*/true);
        } else {
            auto remoteStatus = JsLoadStatus::Loaded;
            auto res          = runOnMainThread([this, plugin, &remoteStatus]() -> Expected<void> {
                auto status = PluginLifecycle::load(*this, *plugin, 0, /*reportBootResult=*/true);
                if (!status) {
                    return Unexpected(status.error());
                }
                remoteStatus = *status;
                return {};
            });
            if (!res) {
                loadStatus = Unexpected(res.error());
            } else {
                loadStatus = remoteStatus;
            }
        }

        if (!loadStatus) {
            if (mCallbacks.onPluginResult) {
                mCallbacks.onPluginResult(key, false, loadStatus.error().message);
            }
            continue;
        }

        if (*loadStatus == JsLoadStatus::PendingAsync) {
            std::lock_guard lock(mMutex);
            ++mBootPendingAsyncCount;
            continue;
        }

        if (plugin->preloadEntry().has_value() || plugin->rendererEntry().has_value()) {
            std::lock_guard lock(mMutex);
            mBootAnyLoadedTouchesView = true;
        }
        if (mCallbacks.onPluginResult) {
            mCallbacks.onPluginResult(key, true, {});
        }
    }

    {
        std::lock_guard lock(mMutex);
        mBootDriveInProgress = false;
    }
    maybeFinishBootDrive();
}

auto JsRuntimeState::awaitHotAsyncLoad(const std::shared_ptr<AsyncHotLoadWaiter>& waiter) -> Expected<void> {
    if (!waiter) {
        return {};
    }
    while (!waiter->done) {
        if (!isAttached()) {
            return MakeJsError("JS runtime detached while awaiting async ESM plugin load", CommonErrorCode::Inactive);
        }
        tickCallback();
        if (!waiter->done) {
            if (runEventLoopOnce() == 0 && !waiter->done) {
                return MakeJsError("async ESM plugin top-level await never settled", CommonErrorCode::OperationFailed);
            }
        }
    }
    if (!waiter->ok) {
        return MakeJsError(waiter->error.empty() ? "async ESM plugin load failed" : waiter->error,
                           CommonErrorCode::CallbackFailed);
    }
    return {};
}

JsRuntimeState::ActiveOwnerScope::ActiveOwnerScope(JsRuntimeState& state, std::string owner) : mState(state) {
    std::lock_guard lock(mState.mMutex);
    mState.mActiveOwnerStack.push_back(std::move(owner));
}

JsRuntimeState::ActiveOwnerScope::~ActiveOwnerScope() {
    std::lock_guard lock(mState.mMutex);
    if (!mState.mActiveOwnerStack.empty()) {
        mState.mActiveOwnerStack.pop_back();
    }
}

auto JsRuntimeState::bumpReloadEpoch(const std::string_view key) -> std::uint64_t {
    std::lock_guard lock(mMutex);
    return ++mReloadEpochs[std::string{key}];
}

auto JsRuntimeState::currentReloadEpoch(const std::string_view key) const -> std::uint64_t {
    std::lock_guard lock(mMutex);
    if (const auto it = mReloadEpochs.find(std::string{key}); it != mReloadEpochs.end()) {
        return it->second;
    }
    return 0;
}

auto JsRuntimeState::resolveCallerOwner(v8::Isolate* isolate) const -> std::string {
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
                const std::string raw = ToUtf8(isolate, scriptName);
                if (raw.empty() || raw.starts_with("node:")) {
                    continue;
                }
                const auto fsPath = ModuleResolver::fileUrlOrPathToPath(raw);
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
                        if (plugin && Plugin::OwnerKeyOf(*plugin) == activeKey &&
                            CloverNT::Utils::System::IsPathInside(fsPath, plugin->directory())) {
                            return activeKey;
                        }
                    }
                }
                for (const auto& plugin: mQueue) {
                    if (plugin && plugin->mainEntry() && *plugin->mainEntry() == fsPath) {
                        return Plugin::OwnerKeyOf(*plugin);
                    }
                }
                for (const auto& plugin: mQueue) {
                    if (plugin && CloverNT::Utils::System::IsPathInside(fsPath, plugin->directory())) {
                        return Plugin::OwnerKeyOf(*plugin);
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

auto JsRuntimeState::scopedEventsForOwner(const v8::Local<v8::Context> context, const std::string& owner)
        -> v8::Local<v8::Value> {
    v8::Isolate* const isolate   = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    bool               hasRecord = false;
    {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner); it != mRecords.end() && it->second) {
            hasRecord = true;
            if (!it->second->scopedEvents.IsEmpty()) {
                return it->second->scopedEvents.Get(isolate);
            }
        }
    }
    const auto minted = Bindings::MintEvents(context, *this, owner);
    if (hasRecord && !minted.IsEmpty() && minted->IsObject()) {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner);
            it != mRecords.end() && it->second && it->second->scopedEvents.IsEmpty()) {
            it->second->scopedEvents.Reset(isolate, minted.As<v8::Object>());
        }
    }
    return minted;
}

auto JsRuntimeState::scopedBridgeForOwner(const v8::Local<v8::Context> context, const std::string& owner)
        -> v8::Local<v8::Value> {
    v8::Isolate* const isolate   = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    bool               hasRecord = false;
    {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner); it != mRecords.end() && it->second) {
            hasRecord = true;
            if (!it->second->scopedBridge.IsEmpty()) {
                return it->second->scopedBridge.Get(isolate);
            }
        }
    }
    const auto minted = Bindings::MintBridge(context, *this, owner);
    if (hasRecord && !minted.IsEmpty() && minted->IsObject()) {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner);
            it != mRecords.end() && it->second && it->second->scopedBridge.IsEmpty()) {
            it->second->scopedBridge.Reset(isolate, minted.As<v8::Object>());
        }
    }
    return minted;
}

auto JsRuntimeState::scopedCommandsForOwner(const v8::Local<v8::Context> context, const std::string& owner)
        -> v8::Local<v8::Value> {
    v8::Isolate* const isolate   = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    bool               hasRecord = false;
    {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner); it != mRecords.end() && it->second) {
            hasRecord = true;
            if (!it->second->scopedCommands.IsEmpty()) {
                return it->second->scopedCommands.Get(isolate);
            }
        }
    }
    const auto minted = Bindings::MintCommands(context, *this, owner);
    if (hasRecord && !minted.IsEmpty() && minted->IsObject()) {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner);
            it != mRecords.end() && it->second && it->second->scopedCommands.IsEmpty()) {
            it->second->scopedCommands.Reset(isolate, minted.As<v8::Object>());
        }
    }
    return minted;
}

auto JsRuntimeState::scopedJsHookForOwner(const v8::Local<v8::Context> context, const std::string& owner)
        -> v8::Local<v8::Value> {
    v8::Isolate* const isolate   = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    bool               hasRecord = false;
    {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner); it != mRecords.end() && it->second) {
            hasRecord = true;
            if (!it->second->scopedJsHook.IsEmpty()) {
                return it->second->scopedJsHook.Get(isolate);
            }
        }
    }
    const auto minted = Bindings::MintJsHook(context, *this, owner);
    if (hasRecord && !minted.IsEmpty() && minted->IsObject()) {
        std::lock_guard lock(mMutex);
        if (const auto it = mRecords.find(owner);
            it != mRecords.end() && it->second && it->second->scopedJsHook.IsEmpty()) {
            it->second->scopedJsHook.Reset(isolate, minted.As<v8::Object>());
        }
    }
    return minted;
}

void JsRuntimeState::notifyLifecycleHook(const std::string_view type, const JsPluginRecord& record) const {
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
    SetProperty(context, ev, "type", V8Str(isolate, type));
    SetProperty(context, ev, "key", V8Str(isolate, record.key));
    SetProperty(context, ev, "name", V8Str(isolate, record.name));
    SetProperty(context, ev, "epoch", v8::Number::New(isolate, static_cast<double>(record.epoch)));
    SetProperty(context, ev, "hasPreload", v8::Boolean::New(isolate, record.preloadPath.has_value()));
    SetProperty(context, ev, "hasRenderer", v8::Boolean::New(isolate, record.rendererPath.has_value()));
    v8::Local<v8::Value> argv[1] = {ev};
    (void) hookFn->Call(context, context->Global(), 1, argv);
}

void JsRuntimeState::onAlkaAsync(uv_async_t* handle) {
    auto* self = static_cast<JsRuntimeState*>(handle != nullptr ? handle->data : nullptr);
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

void JsRuntimeState::syncAlkaLoopRef() noexcept {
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

void JsRuntimeState::trackJsSubscription(const Event::SubscriptionId id) {
    if (id == Event::kInvalidSubscriptionId) {
        return;
    }
    std::lock_guard lock(mJsSubMutex);
    if (mJsEventSubIds.size() >= 64) {
        std::erase_if(mJsEventSubIds,
                      [](const Event::SubscriptionId subId) { return !Event::EventBus::hasSubscription(subId); });
    }
    mJsEventSubIds.insert(id);
}

void JsRuntimeState::untrackJsSubscription(const Event::SubscriptionId id) noexcept {
    std::lock_guard lock(mJsSubMutex);
    mJsEventSubIds.erase(id);
}

void JsRuntimeState::clearAllJsSubscriptions() noexcept {
    std::vector<CloverNT::Event::SubscriptionId> ids;
    {
        std::lock_guard lock(mJsSubMutex);
        ids.assign(mJsEventSubIds.begin(), mJsEventSubIds.end());
        mJsEventSubIds.clear();
    }
    for (const auto id: ids) {
        (void) Event::EventBus::off(id);
    }
}

void JsRuntimeState::detach() {
    v8::Isolate* isolateForHookRemoval = nullptr;
    bool         removeCleanupHook     = false;
    {
        std::lock_guard lock(mMutex);
        if (!mAttached && mIsolate == nullptr) {
            return;
        }
        mDetaching = true;
        if (mNodeCleanupHookRegistered && mIsolate != nullptr) {
            isolateForHookRemoval      = mIsolate;
            removeCleanupHook          = true;
            mNodeCleanupHookRegistered = false;
        }
    }

    if (!isOnMainThread()) {
        LogConsumerId logSinkId;
        auto          deferred = std::make_unique<DeferredCleanup>();
        {
            std::lock_guard lock(mMutex);
            logSinkId = std::exchange(mLogSinkConsumerId, 0);
            if (mAlkaDispatcher) {
                mAlkaDispatcher.setActivityHook({});
                mAlkaDispatcher.setWakeup({});
            }
            deferred->isolate = std::exchange(mIsolate, nullptr);
            if (mAsyncInited && mLifecycleAsync != nullptr) {
                mLifecycleAsync->data    = nullptr;
                deferred->lifecycleAsync = std::exchange(mLifecycleAsync, nullptr);
                mAsyncInited             = false;
            }
            if (mAlkaAsyncInited && mAlkaAsync != nullptr) {
                mAlkaAsync->data    = nullptr;
                deferred->alkaAsync = std::exchange(mAlkaAsync, nullptr);
                mAlkaAsyncInited    = false;
                mAlkaReferenced     = false;
            }
            deferred->esmLoader = std::move(mEsmLoader);
            for (const auto& wp: mBindings) {
                if (const auto binding = wp.lock()) {
                    binding->alive.store(false, std::memory_order_release);
                    binding->record.store(nullptr, std::memory_order_release);
                    binding->state.store(nullptr, std::memory_order_release);
                }
            }
            mBindings.clear();
            mAttached = false;
        }
        {
            std::lock_guard lock(mManagedExternalsMutex);
            deferred->managedExternals.swap(mManagedExternals);
        }
        if (mSelfCell != nullptr) {
            {
                std::lock_guard lock(mSelfCell->deferredMutex);
                mSelfCell->deferred = std::move(deferred);
            }
            mSelfCell->state.store(nullptr, std::memory_order_release);
        }
        if (logSinkId != 0) {
            (void) LoggerRegistry::getInstance().removeGlobalConsumer(logSinkId);
        }
        if (auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>()) {
            br->clearRendererStreamSink();
            br->clearJsThreadDispatcher();
        }
        clearAllJsSubscriptions();
        Bindings::ClearBindings(*this);
        if (!Utils::System::IsProcessShuttingDown()) {
            logger().error("JsRuntime::detach called off the JS main thread; deferred V8/libuv resource teardown to "
                           "Node environment cleanup");
        }
        drainLifecycleQueue(MakeJsError("JS runtime detached", CommonErrorCode::Inactive));
        return;
    }

    if (removeCleanupHook && isolateForHookRemoval != nullptr) {
        node::RemoveEnvironmentCleanupHook(isolateForHookRemoval, &JsRuntimeState::onNodeEnvironmentCleanup, mSelfCell);
    }

    drainLifecycleQueue(MakeJsError("JS runtime detached", CommonErrorCode::Inactive));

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

auto JsRuntimeState::enqueue(std::shared_ptr<CloverNT::Plugin::JsPlugin> plugin) -> Expected<void> {
    if (!plugin) {
        return MakeJsError("JS plugin is null", CommonErrorCode::InvalidArgument);
    }
    const auto      key = Plugin::OwnerKeyOf(*plugin);
    std::lock_guard lock(mMutex);
    if (mDetaching) {
        return MakeJsError("JS runtime is detaching", CommonErrorCode::Inactive);
    }
    for (auto& existing: mQueue) {
        if (existing && Plugin::OwnerKeyOf(*existing) == key) {
            existing = std::move(plugin);
            return {};
        }
    }
    mQueue.push_back(std::move(plugin));
    return {};
}

void JsRuntimeState::forget(const std::string_view name) {
    std::lock_guard lock(mMutex);
    std::erase_if(mQueue, [&](auto const& plugin) { return plugin && Plugin::OwnerKeyOf(*plugin) == name; });
}

void JsRuntimeState::onPluginUnloaded(const std::string_view logicalPluginName) {
    if (logicalPluginName.empty()) {
        return;
    }
    v8::Isolate* isolate;
    {
        std::lock_guard lock(mMutex);
        isolate = mIsolate;
    }
    if (isolate != nullptr && isOnMainThread()) {
        Bindings::EvictPluginBindings(*this, isolate, logicalPluginName);
    } else {
        Bindings::EvictPluginBindings(*this, nullptr, logicalPluginName);
    }
    evictLoggerScope(logicalPluginName);
    {
        std::lock_guard lock(mJsSubMutex);
        std::erase_if(mJsEventSubIds,
                      [](const Event::SubscriptionId subId) { return !Event::EventBus::hasSubscription(subId); });
    }
}

void JsRuntimeState::evictNativeModule(const ModuleHandle module) {
    if (module == nullptr || Utils::System::IsProcessShuttingDown()) {
        return;
    }
    v8::Isolate* isolate;
    {
        std::lock_guard lock(mMutex);
        if (!mAttached || mDetaching) {
            return;
        }
        isolate = mIsolate;
    }
    if (isolate == nullptr) {
        return;
    }
    if (isOnMainThread()) {
        const v8::Isolate::Scope isolateScope(isolate);
        const v8::HandleScope    handleScope(isolate);
        EvictReflectModule(isolate, module);
        return;
    }
    (void) runOnMainThread([this, module]() -> Expected<void> {
        v8::Isolate* liveIso;
        {
            std::lock_guard lock(mMutex);
            liveIso = mIsolate;
        }
        if (liveIso != nullptr) {
            const v8::Isolate::Scope isolateScope(liveIso);
            const v8::HandleScope    handleScope(liveIso);
            EvictReflectModule(liveIso, module);
        }
        return {};
    });
}

void JsRuntimeState::evictLoggerScope(const std::string_view scope) noexcept {
    if (scope.empty() || scope == "CloverCore" || scope == "renderer") {
        return;
    }
    std::lock_guard   lock(mLoggerMutex);
    const std::string key(scope);
    mLoggers.erase(key);
    mRendererScopes.erase(key);
}

auto JsRuntimeState::loadPlugin(const std::string_view name) -> Expected<void> {
    return runLifecycle(LifecycleOp::Load, name);
}
auto JsRuntimeState::unloadPlugin(const std::string_view name) -> Expected<void> {
    return runLifecycle(LifecycleOp::Unload, name);
}
auto JsRuntimeState::reloadPlugin(const std::string_view name) -> Expected<void> {
    return runLifecycle(LifecycleOp::Reload, name);
}
void JsRuntimeState::requestReloadWindows() {
    (void) runOnMainThread([this]() -> Expected<void> {
        reloadAllWindows();
        return {};
    });
}

void JsRuntimeState::detachState() {
    const auto               remainingUnits = orderedActiveUnits();
    std::vector<std::string> loaderIds;
    {
        std::lock_guard lock(mMutex);
        for (const auto& id: mLoaders | std::views::keys) {
            loaderIds.push_back(id);
        }
    }

    for (const auto& unit: std::views::reverse(remainingUnits)) {
        if (auto unloaded = PluginLifecycle::unload(*this, unit.key); !unloaded) {
            logger().warn(
                    "Failed to unload JS plugin '{}' during runtime detach: {}", unit.key, unloaded.error().message);
        }
    }
    for (const auto& id: loaderIds) {
        if (auto unregistered = CloverNT::Plugin::PluginManager::unregisterLoader(id); !unregistered) {
            logger().warn("Failed to unregister JS plugin loader '{}' during runtime detach: {}",
                          id,
                          unregistered.error().message);
        }
    }

    LogConsumerId logSinkId = 0;
    v8::Isolate*  isolate   = nullptr;
    {
        std::lock_guard lock(mMutex);
        logSinkId = std::exchange(mLogSinkConsumerId, 0);
        isolate   = mIsolate;
        if (mAlkaDispatcher) {
            mAlkaDispatcher.setActivityHook({});
            mAlkaDispatcher.setWakeup({});
        }
    }

    if (logSinkId != 0) {
        (void) LoggerRegistry::getInstance().removeGlobalConsumer(logSinkId);
    }

    if (auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>()) {
        br->clearRendererStreamSink();
        br->clearJsThreadDispatcher();
    }
    clearAllJsSubscriptions();

    if (isolate != nullptr && !mContext.IsEmpty()) {
        const v8::Isolate::Scope isolateScope(isolate);
        const v8::HandleScope    handleScope(isolate);
        const auto               context = mContext.Get(isolate);
        const v8::Context::Scope contextScope(context);
        const v8::TryCatch       tryCatch(isolate);

        mHostPlatform->onBeforeDetach(*this, isolate, context);

        if (mEsmLoader) {
            mEsmLoader->detach(isolate);
            mEsmLoader.reset();
        }

        if (mModuleLoadPatched && !mModuleBuiltin.IsEmpty() && !mOriginalModuleLoad.IsEmpty()) {
            const auto mod = mModuleBuiltin.Get(isolate);
            if (const auto curLoad = GetProperty(context, mod, "_load");
                !curLoad.IsEmpty() && !mPatchedModuleLoad.IsEmpty() &&
                curLoad->StrictEquals(mPatchedModuleLoad.Get(isolate))) {
                (void) mod->Set(context, V8Str(isolate, "_load"), mOriginalModuleLoad.Get(isolate));
            }
        }
        if (mResolveFilenamePatched && !mModuleBuiltin.IsEmpty() && !mOriginalResolveFilename.IsEmpty()) {
            const auto mod = mModuleBuiltin.Get(isolate);
            if (const auto curResolve = GetProperty(context, mod, "_resolveFilename");
                !curResolve.IsEmpty() && !mPatchedResolveFilename.IsEmpty() &&
                curResolve->StrictEquals(mPatchedResolveFilename.Get(isolate))) {
                (void) mod->Set(context, V8Str(isolate, "_resolveFilename"), mOriginalResolveFilename.Get(isolate));
            }
        }
        if (mProcessDlopenPatched && !mProcessObj.IsEmpty() && !mOriginalProcessDlopen.IsEmpty()) {
            const auto proc = mProcessObj.Get(isolate);
            if (const auto curDlopen = GetProperty(context, proc, "dlopen");
                !curDlopen.IsEmpty() && !mPatchedProcessDlopen.IsEmpty() &&
                curDlopen->StrictEquals(mPatchedProcessDlopen.Get(isolate))) {
                (void) proc->Set(context, V8Str(isolate, "dlopen"), mOriginalProcessDlopen.Get(isolate));
            }
        }

        (void) context->Global()->Delete(context, V8Str(isolate, "clovernt"));
    }

    clearManagedExternals();

    if (mSelfCell != nullptr) {
        mSelfCell->state.store(nullptr, std::memory_order_release);
    }

    if (isolate != nullptr) {
        DisposeJsEventDecorators(isolate);
        DisposeReflectIsolate(isolate);
        Alka::disposeIsolate(isolate);
    }

    Bindings::ClearBindings(*this);

    std::lock_guard lock(mMutex);
    mAlkaDispatcher = Alka::Dispatcher{};

    if (mAlkaAsyncInited && mAlkaAsync != nullptr) {
        mAlkaAsync->data = nullptr;
        uv_close(reinterpret_cast<uv_handle_t*>(mAlkaAsync),
                 [](uv_handle_t* handle) { delete reinterpret_cast<uv_async_t*>(handle); });
        mAlkaAsync       = nullptr;
        mAlkaAsyncInited = false;
        mAlkaReferenced  = false;
    }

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

    for (const auto& wp: mBindings) {
        if (const auto binding = wp.lock()) {
            binding->alive.store(false, std::memory_order_release);
            binding->record.store(nullptr, std::memory_order_release);
            binding->state.store(nullptr, std::memory_order_release);
        }
    }
    mBindings.clear();
    mEsmLoader.reset();
    mLoadingRecord = nullptr;
    mHeadersMuxes.clear();
    mRecords.clear();
    mNextLoadSeq = 0;
    for (auto& session: mSessions) {
        if (session) {
            session->weakSession.ClearWeak();
            session->weakSession.Reset();
        }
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
    mContextDecoratorHook.Reset();
    mHeadlessDebugShutdown.Reset();
    mReloadEpochs.clear();
    mActiveOwnerStack.clear();
    mRendererLogListener.Reset();
    mSessionCreatedListener.Reset();
    mAppQuitListener.Reset();
    mRendererEntriesHandled = false;
    mProcessTickCallback.Reset();
    mElectronReady            = false;
    mHeadlessReady            = false;
    mBootDriveInProgress      = false;
    mBootPendingAsyncCount    = 0;
    mBootAnyLoadedTouchesView = false;

    mShutdownHookRegistered = false;
    mShutdownUnloadDone     = false;

    mAttached = false;
}

auto JsRuntimeState::callHandler(const v8::Global<v8::Function>& handler, const std::string_view name) const
        -> Expected<void> {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr || handler.IsEmpty()) {
        return MakeJsError("JS lifecycle handler is not available", CommonErrorCode::Inactive);
    }
    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = mContext.Get(isolate);
    const v8::Context::Scope contextScope(context);
    const v8::TryCatch       tryCatch(isolate);

    v8::Local<v8::String> nameValue;
    if (!v8::String::NewFromUtf8(isolate, name.data(), v8::NewStringType::kNormal, static_cast<int>(name.size()))
                 .ToLocal(&nameValue)) {
        return MakeJsError("failed to build plugin name argument");
    }
    v8::Local<v8::Value> args[] = {nameValue};
    v8::Local<v8::Value> resultValue;
    if (!handler.Get(isolate)->Call(context, context->Global(), 1, args).ToLocal(&resultValue)) {
        if (tryCatch.HasCaught()) {
            logger().error(
                    "Plugin '{}' lifecycle handler threw: {}", name, DescribeException(isolate, context, tryCatch));
        }
        return MakeJsError(ExtractExceptionMessage(isolate, context, tryCatch), CommonErrorCode::CallbackFailed);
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
        message = ExtractValueErrorMessage(isolate, context, errorValue);
    }
    return MakeJsError(message.empty() ? "lifecycle handler failed" : message, CommonErrorCode::CallbackFailed);
}

auto JsRuntimeState::callUnitHandler(const v8::Global<v8::Function>&               handler,
                                     CloverNT::Plugin::PluginUnitDescriptor const& unit) const -> Expected<void> {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr || handler.IsEmpty()) {
        return MakeJsError("JS unit lifecycle handler is not available", CommonErrorCode::Inactive);
    }
    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = mContext.Get(isolate);
    const v8::Context::Scope contextScope(context);
    const v8::TryCatch       tryCatch(isolate);

    Alka::ConvertCtx     cx{isolate, context};
    v8::Local<v8::Value> args[] = {Alka::toJs(cx, Bindings::PluginUnitDescriptorDto::fromNative(unit))};
    v8::Local<v8::Value> resultValue;
    if (!handler.Get(isolate)->Call(context, context->Global(), 1, args).ToLocal(&resultValue)) {
        if (tryCatch.HasCaught()) {
            logger().error("Sub-plugin '{}' lifecycle handler threw: {}",
                           unit.ownerKey,
                           DescribeException(isolate, context, tryCatch));
        }
        return MakeJsError(ExtractExceptionMessage(isolate, context, tryCatch), CommonErrorCode::CallbackFailed);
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
        message = ExtractValueErrorMessage(isolate, context, errorValue);
    }
    return MakeJsError(message.empty() ? "unit lifecycle handler failed" : message, CommonErrorCode::CallbackFailed);
}

auto JsRuntimeState::dispatchLifecycle(const LifecycleOp op, const std::string_view name) -> Expected<void> {
    switch (op) {
    case LifecycleOp::Load: {
        std::shared_ptr<CloverNT::Plugin::JsPlugin> plugin;
        {
            std::lock_guard lock(mMutex);
            for (auto const& queued: mQueue) {
                if (queued && Plugin::OwnerKeyOf(*queued) == name) {
                    plugin = queued;
                    break;
                }
            }
        }
        if (!plugin) {
            return MakeJsError("JS plugin is not queued: " + std::string(name), CommonErrorCode::NotFound);
        }
        const auto waiter = std::make_shared<AsyncHotLoadWaiter>();
        auto       status = PluginLifecycle::load(*this, *plugin, 0, /*reportBootResult=*/false, waiter);
        if (!status) {
            return Unexpected(status.error());
        }
        if (*status == JsLoadStatus::PendingAsync) {
            return awaitHotAsyncLoad(waiter);
        }
        return {};
    }
    case LifecycleOp::Unload:
        return PluginLifecycle::unload(*this, name);
    case LifecycleOp::Reload:
        return PluginLifecycle::reload(*this, name);
    }
    return MakeJsError("unknown lifecycle operation");
}

auto JsRuntimeState::runOnMainThread(std::function<Expected<void>()> action) const -> Expected<void> {
    v8::Isolate* isolate;
    {
        std::lock_guard lock(mMutex);
        if (mIsolate == nullptr || !mAsyncInited || mDetaching) {
            return MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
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
            return MakeJsError("JS runtime detached", CommonErrorCode::Inactive);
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
            return MakeJsError(std::string("failed to signal JS thread: ") + uv_strerror(rc),
                               CommonErrorCode::OperationFailed);
        }
    }
    return future.get();
}

auto JsRuntimeState::runLifecycle(const LifecycleOp op, const std::string_view name) -> Expected<void> {
    return runOnMainThread([this, op, key = std::string(name)] { return dispatchLifecycle(op, key); });
}

void JsRuntimeState::onLifecycleAsync(uv_async_t* handle) {
    auto* self = static_cast<JsRuntimeState*>(handle->data);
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
        for (auto& [action, promise]: ops) {
            promise.set_value(MakeJsError("JS runtime detached", CommonErrorCode::Inactive));
        }
        return;
    }

    v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope    handleScope(isolate);

    for (auto& [action, promise]: ops) {
        Expected<void> outcome;
        try {
            outcome = action ? action() : MakeJsError("empty lifecycle action");
        } catch (const std::exception& exception) {
            logger().error("JsRuntime lifecycle dispatch faulted: {}", exception.what());
            outcome = MakeJsError(std::string("lifecycle dispatch faulted: ") + exception.what(),
                                  CommonErrorCode::OperationFailed);
        } catch (...) {
            logger().error("JsRuntime lifecycle dispatch faulted with an unknown exception");
            outcome = MakeJsError("lifecycle dispatch faulted", CommonErrorCode::OperationFailed);
        }
        promise.set_value(std::move(outcome));
    }
}

void JsRuntimeState::drainLifecycleQueue(const Expected<void>& reason) {
    std::vector<PendingOp> ops;
    {
        std::lock_guard lock(mLifecycleQueueMutex);
        ops.swap(mLifecycleQueue);
    }
    for (auto& [action, promise]: ops) {
        promise.set_value(reason);
    }
}

bool JsRuntimeState::registerLoaderCallbacks(std::string id, const Bindings::PluginLoaderConfigDto& config) {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr) {
        return false;
    }
    auto       callbacks = std::make_shared<LoaderCallbacks>();
    const auto store     = [&](const auto& fn, v8::Global<v8::Function>& slot) {
        if (fn.valid() && fn.belongsTo(isolate)) {
            if (const auto local = fn.local(isolate); !local.IsEmpty() && local->IsFunction()) {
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

void JsRuntimeState::unregisterLoaderCallbacks(const std::string_view id) {
    std::lock_guard lock(mMutex);
    if (const auto it = mLoaders.find(id); it != mLoaders.end()) {
        std::shared_ptr<LoaderCallbacks> removed = std::move(it->second);
        mLoaders.erase(it);
    }
}

bool JsRuntimeState::loaderSupportsSubPlugin(const std::string_view id) const noexcept {
    std::lock_guard lock(mMutex);
    const auto      it = mLoaders.find(id);
    return it != mLoaders.end() && it->second != nullptr && it->second->supportsSubPlugin;
}

auto JsRuntimeState::loaderLifecycle(const std::string_view id, const LifecycleOp op, const std::string_view name) const
        -> Expected<void> {
    return runOnMainThread([this, loaderId = std::string(id), op, pluginName = std::string(name)]() -> Expected<void> {
        std::shared_ptr<LoaderCallbacks> cb;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoaders.find(loaderId);
            if (it == mLoaders.end() || !it->second) {
                return MakeJsError("loader not registered: " + loaderId, CommonErrorCode::NotFound);
            }
            cb = it->second;
        }
        const v8::Global<v8::Function>& handler = op == LifecycleOp::Load     ? cb->load
                                                  : op == LifecycleOp::Unload ? cb->unload
                                                                              : cb->reload;
        return callHandler(handler, pluginName);
    });
}

auto JsRuntimeState::loaderUnitLifecycle(const std::string_view                        id,
                                         const LifecycleOp                             op,
                                         CloverNT::Plugin::PluginUnitDescriptor const& unit) const -> Expected<void> {
    return runOnMainThread([this, loaderId = std::string(id), op, desc = unit]() -> Expected<void> {
        std::shared_ptr<LoaderCallbacks> cb;
        {
            std::lock_guard lock(mMutex);
            const auto      it = mLoaders.find(loaderId);
            if (it == mLoaders.end() || !it->second) {
                return MakeJsError("loader not registered: " + loaderId, CommonErrorCode::NotFound);
            }
            if (!it->second->supportsSubPlugin) {
                return MakeJsError("loader '" + loaderId + "' does not support mixed sub-plugins",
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

int JsRuntimeState::runEventLoopOnce() const {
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

auto JsRuntimeState::requireModule(const v8::Local<v8::Context> context, const std::string& path) const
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
    const auto createRequireValue = GetProperty(context, moduleObj, "createRequire");
    if (createRequireValue.IsEmpty() || !createRequireValue->IsFunction()) {
        return {};
    }
    const v8::Local<v8::Value> pathValue        = V8Str(isolate, path);
    v8::Local<v8::Value>       createReqArgs[1] = {pathValue};
    v8::Local<v8::Value>       userRequireValue;
    if (!createRequireValue.As<v8::Function>()->Call(context, moduleObj, 1, createReqArgs).ToLocal(&userRequireValue) ||
        !userRequireValue->IsFunction()) {
        return {};
    }
    v8::Local<v8::Value> entryArgs[1] = {pathValue};
    return userRequireValue.As<v8::Function>()->Call(context, context->Global(), 1, entryArgs);
}

auto JsRuntimeState::loadEntryModule(const v8::Local<v8::Context> context,
                                     const std::filesystem::path& entryPath,
                                     JsPluginRecord&              record) -> Expected<ModuleLoadOutcome> {
    if (!mEsmLoader) {
        return MakeJsError("ESM loader is not initialized", CommonErrorCode::Inactive);
    }
    JsPluginRecord* prevLoading;
    {
        std::lock_guard lock(mMutex);
        prevLoading    = mLoadingRecord;
        mLoadingRecord = &record;
    }
    struct LoadingGuard {
        JsRuntimeState& state;
        JsPluginRecord* prev;
        ~LoadingGuard() {
            std::lock_guard lock(state.mMutex);
            state.mLoadingRecord = prev;
        }
    } guard{.state = *this, .prev = prevLoading};

    return mEsmLoader->loadPluginEntry(context, entryPath, record);
}

auto JsRuntimeState::orderedActiveUnits() const -> std::vector<ActiveUnitSnapshot> {
    namespace Resolver = Plugin::Resolver;
    std::vector<ActiveUnitSnapshot>        raw;
    std::vector<Resolver::JsUnitOrderNode> nodes;
    {
        std::lock_guard lock(mMutex);
        raw.reserve(mRecords.size());
        nodes.reserve(mRecords.size());
        for (const auto& [key, rec]: mRecords) {
            if (!rec) {
                continue;
            }
            raw.push_back(ActiveUnitSnapshot{
                    .key          = key,
                    .name         = rec->name,
                    .directory    = rec->directory,
                    .format       = rec->format,
                    .epoch        = rec->epoch,
                    .preloadId    = rec->preloadId,
                    .preloadPath  = rec->preloadPath,
                    .rendererPath = rec->rendererPath,
            });
            nodes.push_back(Resolver::JsUnitOrderNode{
                    .key      = key,
                    .name     = rec->name,
                    .loadSeq  = rec->loadSeq,
                    .manifest = rec->manifest,
            });
        }
    }
    if (raw.size() <= 1) {
        return raw;
    }

    std::vector<CloverNT::Plugin::Manifest> loadedManifests;
    if (const auto pr = Subsystems::SubsystemManager::getInstance().getSubsystem<Plugin::PluginRuntime>()) {
        loadedManifests = pr->loadedPluginManifests();
    }
    const auto order = Resolver::SortJsUnitOrder(nodes, loadedManifests);

    std::vector<ActiveUnitSnapshot> sorted;
    sorted.reserve(order.size());
    for (const auto idx: order) {
        if (idx < raw.size()) {
            sorted.push_back(std::move(raw[idx]));
        }
    }
    return sorted;
}

auto JsRuntimeState::buildPluginInfoArray(const v8::Local<v8::Context> context) const -> v8::Local<v8::Value> {
    v8::Isolate* isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();

    std::vector<std::shared_ptr<CloverNT::Plugin::JsPlugin>> snapshot;
    {
        std::lock_guard lock(mMutex);
        snapshot = mQueue;
    }

    std::vector<Bindings::PluginListDto> dtos;
    dtos.reserve(snapshot.size());
    for (auto const& plugin: snapshot) {
        if (!plugin) {
            continue;
        }
        Bindings::PluginListDto dto;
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

void JsRuntimeState::tickCallback() {
    v8::Isolate* isolate = mIsolate;
    if (isolate == nullptr) {
        return;
    }
    const auto context = mContext.Get(isolate);
    if (mProcessTickCallback.IsEmpty()) {
        if (const auto processVal = GetProperty(context, context->Global(), "process");
            !processVal.IsEmpty() && processVal->IsObject()) {
            if (const auto tickVal = GetProperty(context, processVal.As<v8::Object>(), "_tickCallback");
                !tickVal.IsEmpty() && tickVal->IsFunction()) {
                mProcessTickCallback.Reset(isolate, tickVal.As<v8::Function>());
            }
        }
    }
    if (!mProcessTickCallback.IsEmpty()) {
        const v8::TryCatch tryCatch(isolate);
        (void) mProcessTickCallback.Get(isolate)->Call(context, context->Global(), 0, nullptr);
        if (tryCatch.HasCaught()) {
            logger().warn("process._tickCallback failed: {}", DescribeException(isolate, context, tryCatch));
        }
    }
}

void JsRuntimeState::registerPreloadOn(const v8::Local<v8::Context> context,
                                       const v8::Local<v8::Object>  session,
                                       const std::string&           id,
                                       const std::string&           filePath) {
    v8::Isolate*       isolate = v8::Isolate::GetCurrent();
    const v8::TryCatch tryCatch(isolate);
    const auto         options = v8::Object::New(isolate);
    SetProperty(context, options, "type", V8Str(isolate, "frame"));
    SetProperty(context, options, "id", V8Str(isolate, id));
    SetProperty(context, options, "filePath", V8Str(isolate, filePath));
    InvokeMethod(context, session, "registerPreloadScript", {options});
    if (tryCatch.HasCaught()) {
        logger().error("registerPreloadScript({}) failed: {}", id, DescribeException(isolate, context, tryCatch));
    }
}

void JsRuntimeState::unregisterPreloadOn(const v8::Local<v8::Context> context,
                                         const v8::Local<v8::Object>  session,
                                         const std::string&           id) {
    v8::Isolate*       isolate = v8::Isolate::GetCurrent();
    const v8::TryCatch tryCatch(isolate);
    InvokeMethod(context, session, "unregisterPreloadScript", {V8Str(isolate, id)});
    if (tryCatch.HasCaught()) {
        logger().warn("unregisterPreloadScript({}) failed: {}", id, DescribeException(isolate, context, tryCatch));
    }
}

void JsRuntimeState::reloadAllWindows() const {
    mHostPlatform->reloadWindows(*this);
}

auto JsRuntimeState::logger() -> Logger& {
    return CoreLogger();
}

void JsRuntime::ensureStaticPools() {
    (void) SelfCellPoolInstance();
}

auto JsRuntimeState::loggerHandle(const std::string& scope) -> LoggerHandle& {
    std::lock_guard lock(mLoggerMutex);
    if (const auto it = mLoggers.find(scope); it != mLoggers.end()) {
        return it->second;
    }
    return mLoggers.emplace(scope, LoggerHandle{LoggerRegistry::getInstance().getOrCreate(scope)}).first->second;
}

auto JsRuntimeState::resolveLogger(const std::string& scope) -> std::shared_ptr<Logger> {
    return loggerHandle(scope).logger;
}

auto JsRuntimeState::resolveRendererLogger(const std::string& scope) -> std::shared_ptr<Logger> {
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

JsRuntime::JsRuntime(Callbacks callbacks) : mState(std::make_unique<JsRuntimeState>(std::move(callbacks))) {}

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

auto JsRuntime::enqueue(std::shared_ptr<CloverNT::Plugin::JsPlugin> plugin) const -> Expected<void> {
    return mState->enqueue(std::move(plugin));
}

void JsRuntime::forget(const std::string_view name) const {
    mState->forget(name);
}

void JsRuntime::onPluginUnloaded(const std::string_view logicalPluginName) const {
    mState->onPluginUnloaded(logicalPluginName);
}

void JsRuntime::evictNativeModule(const ModuleHandle module) const {
    mState->evictNativeModule(module);
}

bool JsRuntime::isReady() const noexcept {
    return mState->isElectronReady();
}

bool JsRuntime::hasLifecycleHook() const noexcept {
    std::lock_guard lock(mState->mMutex);
    return !mState->mLifecycleNotifyHook.IsEmpty();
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

} // namespace CloverNT::Core::JsHost
