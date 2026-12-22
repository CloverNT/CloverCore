#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/JsHost/ModuleResolver.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridgeInternal.hpp>
#include <CloverNT/Core/Nt/Session/UiTelemetrySimulator.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Runtime/Host.h>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <Windows.h>
#endif

#include <Alka/Alka.hpp>
#include <nlohmann/json.hpp>

#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <random>
#include <thread>
#include <utility>

namespace CloverNT::Core::Nt {

namespace SessionDetail {

    auto BridgeLogger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("NtSession");
        return *inst;
    }

} // namespace SessionDetail

NtSessionBridge::~NtSessionBridge() noexcept {
    stopHeadless();
}

void NtSessionBridge::trackPromiseContinuation(TrackedPromiseCont* holder) {
    std::lock_guard lock(mMutex);
    mPendingPromiseConts.insert(holder);
}

void NtSessionBridge::untrackPromiseContinuation(TrackedPromiseCont* holder) {
    std::lock_guard lock(mMutex);
    mPendingPromiseConts.erase(holder);
}

void NtSessionBridge::onNodeCleanup(void* arg) {
    if (auto* const self = static_cast<NtSessionBridge*>(arg); self != nullptr) {
        self->resetV8Handles();
    }
}

void NtSessionBridge::installCleanupHookLocked(v8::Isolate* isolate) {
    if (isolate == nullptr || mCleanupHookIsolate == isolate) {
        return;
    }
    mCleanupHookIsolate = isolate;
    node::AddEnvironmentCleanupHook(isolate, &NtSessionBridge::onNodeCleanup, this);
}

auto NtSessionBridge::instance() noexcept -> NtSessionBridge& {
    return NtSubsystem::SessionBridge();
}

void NtSessionBridge::resetV8Handles() noexcept {
    stopHeadless();
}

void NtSessionBridge::stopHeadless() noexcept {
    mSessionBootstrapping.store(false, std::memory_order_release);
    mSessionReady.store(false, std::memory_order_release);
    mReadyPublished.store(false, std::memory_order_release);
    mLoginConnected.store(false, std::memory_order_release);
    NtEventRouter::instance().reset();
    NtStore::instance().setOnline(false);

    std::vector<TrackedPromiseCont*> pendingConts;
    auto* const                      iso = mIsolate.exchange(nullptr, std::memory_order_acq_rel);
    if (iso != nullptr && v8::Isolate::TryGetCurrent() == iso) {
        const v8::HandleScope  hs(iso);
        v8::Local<v8::Context> ctx;
        v8::Local<v8::Object>  startupObj;
        {
            std::lock_guard lock(mMutex);
            if (!mContext.IsEmpty()) {
                ctx = mContext.Get(iso);
            }
            if (!mStartupSession.IsEmpty()) {
                startupObj = mStartupSession.Get(iso);
            }
            pendingConts.assign(mPendingPromiseConts.begin(), mPendingPromiseConts.end());
            mPendingPromiseConts.clear();
        }
        for (auto* holder: pendingConts) {
            holder->done = true;
            holder->weakExt.Reset();
            auto cb = std::move(holder->onRejected);
            delete holder;
            if (cb) {
                cb("QQNT session stopped");
            }
        }
        if (!ctx.IsEmpty()) {
            const v8::Context::Scope cs(ctx);
            UiTelemetrySimulator::instance().reset(iso, ctx);
            disposeLoginAfterSessionReady(iso, ctx);
            if (!startupObj.IsEmpty()) {
                (void) CallMethod(ctx, startupObj, "stop");
            }
        }
        std::lock_guard lock(mMutex);
        mSessionGpro.Reset();
        mSession.Reset();
        mStartupSession.Reset();
        mLoginListener.Reset();
        mLoginService.Reset();
        mEngine.Reset();
        mO3Service.Reset();
        mWrapperExports.Reset();
        mContext.Reset();
        mDispatcher         = Alka::Dispatcher{};
        mCleanupHookIsolate = nullptr;
    } else {
        std::lock_guard lock(mMutex);
        pendingConts.assign(mPendingPromiseConts.begin(), mPendingPromiseConts.end());
        mPendingPromiseConts.clear();
        for (auto* holder: pendingConts) {
            holder->done = true;
            holder->weakExt.ClearWeak();
            holder->weakExt.Reset();
            auto cb = std::move(holder->onRejected);
            delete holder;
            if (cb) {
                cb("QQNT session stopped");
            }
        }
    }
}

auto StartHeadlessSession() -> Expected<void> {
    return NtSessionBridge::instance().startHeadless();
}

void StopHeadlessSession() noexcept {
    NtSessionBridge::instance().stopHeadless();
}

} // namespace CloverNT::Core::Nt
