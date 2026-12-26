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

auto NtSessionBridge::context(v8::Isolate* isolate) const -> v8::Local<v8::Context> {
    if (isolate == nullptr || v8::Isolate::TryGetCurrent() != isolate) {
        return {};
    }
    std::lock_guard lock(mMutex);
    return mIsolate.load(std::memory_order_acquire) == isolate ? mContext.creationContext(isolate)
                                                               : v8::Local<v8::Context>{};
}

auto NtSessionBridge::wrapperExports(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    return loadObject(isolate, mWrapperExports);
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
    if (const auto obj = loadObject(isolate, mEngine); !obj.IsEmpty()) {
        return obj;
    }
    if (isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        if (const auto exp = wrapperExports(isolate); !ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto engCls = GetProperty(ctx, exp, "NodeIQQNTWrapperEngine"); engCls->IsObject()) {
                if (const auto engVal = CallMethod(ctx, engCls.As<v8::Object>(), "get");
                    engVal && (*engVal)->IsObject()) {
                    return engVal->As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::loginService(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    if (const auto obj = loadObject(isolate, mLoginService); !obj.IsEmpty()) {
        return obj;
    }
    if (isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        const auto exp = wrapperExports(isolate);
        if (!ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto loginCls = GetProperty(ctx, exp, "NodeIKernelLoginService"); loginCls->IsObject()) {
                if (const auto lInst = CallMethod(ctx, loginCls.As<v8::Object>(), "get");
                    lInst && (*lInst)->IsObject()) {
                    return lInst->As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::session(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    return loadObject(isolate, mSession);
}

auto NtSessionBridge::gproSession(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::string gproSid;
    {
        std::lock_guard lock(mMutex);
        if (const auto obj = SessionDetail::AsV8Object(mSessionGpro, isolate); !obj.IsEmpty()) {
            return obj;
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
    return loadObject(isolate, mO3Service);
}

auto NtSessionBridge::getService(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> ctx,
                                 const std::string_view       getterName) const -> v8::Local<v8::Object> {
    const auto sess = session(isolate);
    if (sess.IsEmpty()) {
        return {};
    }
    if (const auto svc = CallMethod(ctx, sess, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return svc->As<v8::Object>();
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
    if (const auto svc = CallMethod(ctx, eng, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return svc->As<v8::Object>();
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

} // namespace CloverNT::Core::Nt
