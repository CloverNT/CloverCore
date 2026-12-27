#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridgeInternal.hpp>
#include <CloverNT/Core/Nt/Session/UiTelemetrySimulator.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt {

struct NtSessionBridge::CleanupCell {
    std::mutex       mutex;
    NtSessionBridge* bridge{};

    explicit CleanupCell(NtSessionBridge* owner) noexcept : bridge(owner) {}

    void detach() noexcept {
        std::lock_guard lock(mutex);
        bridge = nullptr;
    }

    template <class Fn>
    void withBridge(Fn&& fn) {
        std::lock_guard lock(mutex);
        if (bridge != nullptr) {
            std::forward<Fn>(fn)(*bridge);
        }
    }
};

// Owned by Node's cleanup hook queue until reclaimed via unique_ptr in onNodeCleanup or removeCleanupHookOnJsThread.
struct NtSessionBridge::CleanupHookEntry {
    std::shared_ptr<CleanupCell> cell;
    v8::Isolate*                 isolate{};
    Alka::Value                  context;
};

namespace {

    template <class... Flags>
    [[nodiscard]] bool ClearAtomicFlags(Flags&... flags) noexcept {
        return ((flags.exchange(false, std::memory_order_acq_rel) ? 1 : 0) + ...) != 0;
    }

    struct ExtractedHandles {
        Alka::Value sessionGpro;
        Alka::Value session;
        Alka::Value startupSession;
        Alka::Value loginListener;
        Alka::Value loginService;
        Alka::Value engine;
        Alka::Value o3Service;
        Alka::Value wrapperExports;
        Alka::Value context;
    };

    struct StopSnapshot {
        bool                                                                    hadFlags{false};
        v8::Isolate*                                                            isolate{nullptr};
        Alka::Dispatcher                                                        dispatcher;
        ExtractedHandles                                                        handles;
        std::vector<std::shared_ptr<NtSessionBridge::PromiseContinuationState>> pendingConts;

        [[nodiscard]] bool isIdle() const noexcept {
            return !hadFlags && isolate == nullptr;
        }

        [[nodiscard]] bool canRunJsCleanup(const bool shuttingDown) const noexcept {
            if (isolate == nullptr || shuttingDown) {
                return false;
            }
            if (v8::Isolate::TryGetCurrent() == isolate) {
                return true;
            }
            return Platform::NodeEnvironment::isRunnable() && dispatcher.link() && dispatcher.link()->onIsolateThread();
        }
    };

} // namespace

namespace SessionDetail {

    auto BridgeLogger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("NtSession");
        return *inst;
    }

} // namespace SessionDetail

NtSessionBridge::NtSessionBridge(NtSubsystem* owner)
    : mOwner(owner), mCleanupCell(std::make_shared<CleanupCell>(this)) {}

NtSessionBridge::~NtSessionBridge() noexcept {
    if (mCleanupCell) {
        mCleanupCell->detach();
    }
    stopHeadless();
}

auto NtSessionBridge::instance() noexcept -> NtSessionBridge& {
    return NtSubsystem::SessionBridge();
}

void NtSessionBridge::stopHeadless() noexcept {
    StopSnapshot snap;
    snap.hadFlags = ClearAtomicFlags(mSessionBootstrapping, mSessionReady, mReadyPublished, mLoginConnected);
    {
        std::lock_guard lock(mMutex);
        snap.isolate                = mIsolate.exchange(nullptr, std::memory_order_acq_rel);
        snap.dispatcher             = std::exchange(mDispatcher, Alka::Dispatcher{});
        snap.handles.sessionGpro    = std::exchange(mSessionGpro, {});
        snap.handles.session        = std::exchange(mSession, {});
        snap.handles.startupSession = std::exchange(mStartupSession, {});
        snap.handles.loginListener  = std::exchange(mLoginListener, {});
        snap.handles.loginService   = std::exchange(mLoginService, {});
        snap.handles.engine         = std::exchange(mEngine, {});
        snap.handles.o3Service      = std::exchange(mO3Service, {});
        snap.handles.wrapperExports = std::exchange(mWrapperExports, {});
        snap.handles.context        = std::exchange(mContext, {});
        mNtSessionId.clear();
        mGproSessionId.clear();
        snap.pendingConts.assign(mPendingPromiseConts.begin(), mPendingPromiseConts.end());
        mPendingPromiseConts.clear();
    }

    if (snap.isIdle()) {
        removeCleanupHookOnJsThread();
        return;
    }

    const bool  shuttingDown = Utils::System::IsProcessShuttingDown();
    auto* const ntSub        = mOwner != nullptr ? mOwner : NtSubsystem::Current();
    // Skip NtStore singleton during process shutdown because NtStore may already be destroyed (SDOF).
    if (!shuttingDown) {
        NtStore::instance().setOnline(false);
    }

    if (snap.canRunJsCleanup(shuttingDown)) {
        auto* const              iso = snap.isolate;
        const v8::Isolate::Scope is(iso);
        const v8::HandleScope    hs(iso);
        const v8::TryCatch       tc(iso);
        auto                     ctx = snap.handles.context.creationContext(iso);
        if (ctx.IsEmpty() && iso->InContext()) {
            ctx = iso->GetCurrentContext();
        }
        std::optional<v8::Context::Scope> cs;
        if (!ctx.IsEmpty()) {
            cs.emplace(ctx);
        }
        if (ntSub != nullptr) {
            ntSub->eventRouter().detachFromSession(iso, ctx);
            ntSub->telemetry().reset(iso, ctx);
        }
        SessionDetail::CancelPendingPromiseContinuations(snap.pendingConts, "QQNT session stopped");
        if (!ctx.IsEmpty()) {
            if (const auto sessObj = SessionDetail::AsV8Object(snap.handles.session, iso); !sessObj.IsEmpty()) {
                if (const auto profRes = CallMethod(ctx, sessObj, "getProfileService");
                    profRes && !profRes->IsEmpty() && (*profRes)->IsObject()) {
                    v8::Local<v8::Value> pollArgs[1] = {v8::Boolean::New(iso, false)};
                    (void) CallMethod(ctx, profRes->As<v8::Object>(), "startStatusPolling", pollArgs);
                }
            }
            disposeLoginHandles(iso, ctx, snap.handles.loginService, snap.handles.loginListener);
            if (const auto startupObj = SessionDetail::AsV8Object(snap.handles.startupSession, iso);
                !startupObj.IsEmpty()) {
                (void) CallMethod(ctx, startupObj, "stop");
            }
            removeCleanupHookOnJsThread();
        }
        // Exit Context::Scope before releasing Alka::Value handles that may hold the creation context.
        cs.reset();
        snap.handles = {};
    } else {
        if (ntSub != nullptr) {
            ntSub->eventRouter().reset();
            ntSub->telemetry().reset(nullptr, {});
        }
        SessionDetail::CancelPendingPromiseContinuations(snap.pendingConts, "QQNT session stopped");
    }
    if (!shuttingDown) {
        NtStore::instance().reset();
    }
}

void NtSessionBridge::resetV8Handles() noexcept {
    stopHeadless();
}

auto NtSessionBridge::executeOnJsThread(std::function<void(v8::Isolate*, v8::Local<v8::Context>)> task) -> bool {
    struct DispatchTarget {
        v8::Isolate*                 iso{};
        Alka::Dispatcher             disp;
        std::shared_ptr<CleanupCell> cell;
    };
    auto [iso, disp, cell] = [&]() -> DispatchTarget {
        std::lock_guard lock(mMutex);
        auto* const     curIso = mIsolate.load(std::memory_order_acquire);
        if (curIso == nullptr) {
            return {};
        }
        if (v8::Isolate::TryGetCurrent() == curIso) {
            return {.iso = curIso};
        }
        return {.iso = curIso, .disp = mDispatcher, .cell = mCleanupCell};
    }();
    if (iso == nullptr) {
        return false;
    }
    if (v8::Isolate::TryGetCurrent() == iso) {
        const v8::HandleScope hs(iso);
        auto                  ctx = context(iso);
        if (ctx.IsEmpty() && iso->InContext()) {
            ctx = iso->GetCurrentContext();
        }
        if (ctx.IsEmpty()) {
            return false;
        }
        const v8::Context::Scope cs(ctx);
        task(iso, ctx);
        return true;
    }
    if (!disp.alive() || !cell) {
        return false;
    }
    return disp.post([cell = std::move(cell), iso = iso, task = std::move(task)]() mutable {
        const v8::Isolate::Scope is(iso);
        const v8::HandleScope    hs(iso);
        v8::Local<v8::Context>   ctx;
        cell->withBridge([iso, &ctx](const NtSessionBridge& self) {
            if (self.mIsolate.load(std::memory_order_acquire) == iso) {
                ctx = self.context(iso);
            }
        });
        if (ctx.IsEmpty()) {
            return;
        }
        const v8::Context::Scope cs(ctx);
        task(iso, ctx);
    });
}

bool NtSessionBridge::trackPromiseContinuation(std::shared_ptr<PromiseContinuationState> state) {
    std::lock_guard lock(mMutex);
    if (mIsolate.load(std::memory_order_acquire) == nullptr) {
        return false;
    }
    mPendingPromiseConts.insert(std::move(state));
    return true;
}

void NtSessionBridge::untrackPromiseContinuation(const std::shared_ptr<PromiseContinuationState>& state) {
    std::lock_guard lock(mMutex);
    mPendingPromiseConts.erase(state);
}

void NtSessionBridge::onNodeCleanup(void* arg) {
    const std::unique_ptr<CleanupHookEntry> entry{static_cast<CleanupHookEntry*>(arg)};
    if (!entry || !entry->cell) {
        return;
    }
    entry->cell->withBridge([&](NtSessionBridge& self) {
        const bool shouldStop = [&] {
            std::lock_guard lock(self.mMutex);
            const bool      isActive = self.mCleanupHookEntry == entry.get();
            if (isActive) {
                self.mCleanupHookEntry = nullptr;
            }
            return isActive && self.mIsolate.load(std::memory_order_acquire) == entry->isolate;
        }();
        if (shouldStop) {
            const v8::Isolate::Scope is(entry->isolate);
            self.resetV8Handles();
        }
    });
}

void NtSessionBridge::installCleanupHookLocked(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
    if (isolate == nullptr || !mCleanupCell) {
        return;
    }
    if ((mCleanupHookEntry == nullptr || mCleanupHookEntry->isolate != isolate) && !ctx.IsEmpty() &&
        node::GetCurrentEnvironment(ctx) != nullptr) {
        auto* const entry = new CleanupHookEntry{
                .cell    = mCleanupCell,
                .isolate = isolate,
                .context = SessionDetail::WrapV8Value(isolate, ctx, ctx->Global()),
        };
        mCleanupHookEntry = entry;
        const v8::Context::Scope cs(ctx);
        node::AddEnvironmentCleanupHook(isolate, &NtSessionBridge::onNodeCleanup, entry);
    }
    if (mDisposeHookIsolate != isolate) {
        mDisposeHookIsolate = isolate;
        Alka::onDisposeIsolate(isolate, [cell = mCleanupCell, isolate] {
            cell->withBridge([isolate](NtSessionBridge& self) {
                {
                    std::lock_guard lock(self.mMutex);
                    if (self.mDisposeHookIsolate == isolate) {
                        self.mDisposeHookIsolate = nullptr;
                    }
                }
                const v8::Isolate::Scope is(isolate);
                if (self.mIsolate.load(std::memory_order_acquire) == isolate) {
                    self.stopHeadless();
                } else {
                    self.removeCleanupHookOnJsThread();
                }
            });
        });
    }
}

void NtSessionBridge::removeCleanupHookOnJsThread() noexcept {
    if (Utils::System::IsProcessShuttingDown()) {
        return;
    }
    struct HookTarget {
        v8::Isolate* iso{};
        Alka::Value  ctxHandle;
    };
    auto [iso, ctxHandle] = [&]() -> HookTarget {
        std::lock_guard lock(mMutex);
        if (mIsolate.load(std::memory_order_acquire) != nullptr || mCleanupHookEntry == nullptr) {
            return {};
        }
        return {.iso = mCleanupHookEntry->isolate, .ctxHandle = mCleanupHookEntry->context};
    }();
    if (iso == nullptr) {
        return;
    }
    const bool onIsolateThread = v8::Isolate::TryGetCurrent() == iso ||
                                 (Platform::NodeEnvironment::isRunnable() && ctxHandle.state() &&
                                  ctxHandle.state()->mLink && ctxHandle.state()->mLink->onIsolateThread());
    if (!onIsolateThread) {
        return;
    }
    const v8::Isolate::Scope is(iso);
    const v8::HandleScope    hs(iso);
    auto                     ctx = ctxHandle.creationContext(iso);
    if (ctx.IsEmpty() && iso->InContext()) {
        ctx = iso->GetCurrentContext();
    }
    if (ctx.IsEmpty() || node::GetCurrentEnvironment(ctx) == nullptr) {
        return;
    }
    auto hookEntry = [this, expectedIso = iso]() -> std::unique_ptr<CleanupHookEntry> {
        std::lock_guard lock(mMutex);
        if (mIsolate.load(std::memory_order_acquire) != nullptr || mCleanupHookEntry == nullptr ||
            mCleanupHookEntry->isolate != expectedIso) {
            return nullptr;
        }
        return std::unique_ptr<CleanupHookEntry>{std::exchange(mCleanupHookEntry, nullptr)};
    }();
    if (!hookEntry) {
        return;
    }
    {
        const v8::Context::Scope cs(ctx);
        node::RemoveEnvironmentCleanupHook(iso, &NtSessionBridge::onNodeCleanup, hookEntry.get());
    }
    hookEntry.reset();
    ctxHandle = {};
}

void NtSessionBridge::attachIsolateLocked(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
    if (isolate == nullptr || ctx.IsEmpty() || v8::Isolate::TryGetCurrent() != isolate) {
        return;
    }
    const bool alreadyAttached = mIsolate.load(std::memory_order_acquire) == isolate &&
                                 mContext.creationContext(isolate) == ctx && mDispatcher.alive();
    mIsolate.store(isolate, std::memory_order_release);
    installCleanupHookLocked(isolate, ctx);
    if (!alreadyAttached) {
        mContext    = SessionDetail::WrapV8Value(isolate, ctx, ctx->Global());
        mDispatcher = Alka::Dispatcher{isolate};
    }
}

bool NtSessionBridge::storeHandleLocked(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        Alka::Value&                 slot,
                                        const v8::Local<v8::Value>   val,
                                        Alka::Value&                 previous) {
    if (isolate == nullptr || ctx.IsEmpty() || val.IsEmpty() || v8::Isolate::TryGetCurrent() != isolate ||
        mIsolate.load(std::memory_order_acquire) != isolate) {
        return false;
    }
    previous = std::exchange(slot, SessionDetail::WrapV8Value(isolate, ctx, val));
    return true;
}

bool NtSessionBridge::storeHandle(v8::Isolate*                 isolate,
                                  const v8::Local<v8::Context> ctx,
                                  Alka::Value&                 slot,
                                  const v8::Local<v8::Value>   val) {
    Alka::Value     previous;
    std::lock_guard lock(mMutex);
    return storeHandleLocked(isolate, ctx, slot, val, previous);
}

auto NtSessionBridge::loadObject(v8::Isolate* isolate, const Alka::Value& slot) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return SessionDetail::AsV8Object(slot, isolate);
}

auto StartHeadlessSession() -> Expected<void> {
    return NtSessionBridge::instance().startHeadless();
}

void StopHeadlessSession() noexcept {
    NtSessionBridge::instance().stopHeadless();
}

} // namespace CloverNT::Core::Nt
