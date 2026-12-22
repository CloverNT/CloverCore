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

bool NtSessionBridge::isOnJsThread() const noexcept {
    const auto* iso = mIsolate.load(std::memory_order_acquire);
    return iso != nullptr && v8::Isolate::TryGetCurrent() == iso;
}

auto NtSessionBridge::wrapperExports(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return mWrapperExports.IsEmpty() ? v8::Local<v8::Object>{} : mWrapperExports.Get(isolate);
}

auto NtSessionBridge::wrapperUtil(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) const
        -> v8::Local<v8::Object> {
    const auto exp = wrapperExports(isolate);
    if (exp.IsEmpty()) {
        return {};
    }
    const auto utilVal = GetProperty(ctx, exp, "NodeQQNTWrapperUtil");
    return utilVal->IsObject() ? utilVal.As<v8::Object>() : v8::Local<v8::Object>{};
}

auto NtSessionBridge::engine(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    {
        std::lock_guard lock(mMutex);
        if (!mEngine.IsEmpty()) {
            return mEngine.Get(isolate);
        }
    }
    if (isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        if (const auto exp = wrapperExports(isolate); !ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto engCls = GetProperty(ctx, exp, "NodeIQQNTWrapperEngine"); engCls->IsObject()) {
                if (const auto engVal = CallMethod(ctx, engCls.As<v8::Object>(), "get"); engVal && (*engVal)->IsObject()) {
                    return engVal->As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::loginService(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    {
        std::lock_guard lock(mMutex);
        if (!mLoginService.IsEmpty()) {
            return mLoginService.Get(isolate);
        }
    }
    if (isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        const auto exp = wrapperExports(isolate);
        if (!ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto loginCls = GetProperty(ctx, exp, "NodeIKernelLoginService"); loginCls->IsObject()) {
                if (auto lInst = CallMethod(ctx, loginCls.As<v8::Object>(), "get"); lInst && (*lInst)->IsObject()) {
                    return (*lInst).As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::session(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return mSession.IsEmpty() ? v8::Local<v8::Object>{} : mSession.Get(isolate);
}

auto NtSessionBridge::gproSession(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::string gproSid;
    {
        std::lock_guard lock(mMutex);
        if (!mSessionGpro.IsEmpty()) {
            return mSessionGpro.Get(isolate);
        }
        gproSid = mGproSessionId;
    }
    if (!gproSid.empty() && isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        const auto exp = wrapperExports(isolate);
        if (!ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto gpSessCls = GetProperty(ctx, exp, "NodeIQQGProWrapperSession"); gpSessCls->IsObject()) {
                v8::Local<v8::Value> gArgs[1] = {V8Str(isolate, gproSid)};
                if (auto gpSess = CallMethod(ctx, gpSessCls.As<v8::Object>(), "getGProWrapperSession", gArgs);
                    gpSess && (*gpSess)->IsObject()) {
                    return (*gpSess).As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::o3Service(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return mO3Service.IsEmpty() ? v8::Local<v8::Object>{} : mO3Service.Get(isolate);
}

auto NtSessionBridge::getService(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> ctx,
                                 const std::string_view       getterName) const -> v8::Local<v8::Object> {
    const auto sess = session(isolate);
    if (sess.IsEmpty()) {
        return {};
    }
    if (auto svc = CallMethod(ctx, sess, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return (*svc).As<v8::Object>();
    }
    return {};
}

auto NtSessionBridge::getEngineService(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       const std::string_view       getterName) const -> v8::Local<v8::Object> {
    const auto eng = engine(isolate);
    if (eng.IsEmpty()) {
        return {};
    }
    if (auto svc = CallMethod(ctx, eng, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return (*svc).As<v8::Object>();
    }
    return {};
}

auto NtSessionBridge::getGProService(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const std::string_view       getterName) const -> v8::Local<v8::Object> {
    if (const auto onNt = getService(isolate, ctx, getterName); !onNt.IsEmpty()) {
        return onNt;
    }
    const auto gp = gproSession(isolate);
    if (gp.IsEmpty()) {
        return {};
    }
    if (const auto svc = CallMethod(ctx, gp, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return svc->As<v8::Object>();
    }
    return {};
}

void NtSessionBridge::reportO3Action(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const std::string_view       action,
                                     const std::string_view       param) {
    if (action == "login") {
        UiTelemetrySimulator::instance().reportLoginMounted(isolate, ctx);
    } else if (action == "beforeSendMessage") {
        UiTelemetrySimulator::instance().beforeSendMessage(isolate, ctx, 0, param);
    } else if (action == "afterSendMessage") {
        UiTelemetrySimulator::instance().afterSendMessage(isolate, ctx, 0, param);
    }
}

auto NtSessionBridge::executeOnJsThread(std::function<void(v8::Isolate*, v8::Local<v8::Context>)> task) -> bool {
    auto* const iso = mIsolate.load(std::memory_order_acquire);
    if (iso == nullptr) {
        return false;
    }
    if (v8::Isolate::TryGetCurrent() == iso) {
        const v8::HandleScope  hs(iso);
        v8::Local<v8::Context> ctx;
        {
            std::lock_guard lock(mMutex);
            if (!mContext.IsEmpty()) {
                ctx = mContext.Get(iso);
            }
        }
        if (ctx.IsEmpty()) {
            ctx = iso->GetCurrentContext();
        }
        if (ctx.IsEmpty()) {
            return false;
        }
        const v8::Context::Scope cs(ctx);
        task(iso, ctx);
        return true;
    }

    Alka::Dispatcher disp;
    {
        std::lock_guard lock(mMutex);
        disp = mDispatcher;
    }
    return disp.post([this, task = std::move(task)]() mutable {
        auto* const liveIso = mIsolate.load(std::memory_order_acquire);
        if (liveIso == nullptr) {
            return;
        }
        const v8::Isolate::Scope is(liveIso);
        const v8::HandleScope    hs(liveIso);
        v8::Local<v8::Context>   ctx;
        {
            std::lock_guard lock(mMutex);
            if (!mContext.IsEmpty()) {
                ctx = mContext.Get(liveIso);
            }
        }
        if (ctx.IsEmpty()) {
            return;
        }
        const v8::Context::Scope cs(ctx);
        task(liveIso, ctx);
    });
}


} // namespace CloverNT::Core::Nt
