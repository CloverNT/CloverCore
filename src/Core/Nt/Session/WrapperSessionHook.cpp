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

void NtSessionBridge::installDesktopObserver() {
    JsHost::ModuleResolver::clearModuleObserversForName("wrapper.node");
    (void) JsHost::ModuleResolver::addModuleObserver(
            "wrapper.node", [](v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> exports) {
                instance().onWrapperExportsAvailable(isolate, context, exports);
            });
}

void NtSessionBridge::onWrapperExportsAvailable(v8::Isolate*           isolate,
                                                v8::Local<v8::Context> context,
                                                v8::Local<v8::Object>  exports) {
    if (isolate == nullptr || context.IsEmpty() || exports.IsEmpty()) {
        return;
    }
    {
        Alka::Value     prevExports;
        std::lock_guard lock(mMutex);
        attachIsolateLocked(isolate, context);
        (void) storeHandleLocked(isolate, context, mWrapperExports, exports, prevExports);
    }

    if (const auto engineCls = GetProperty(context, exports, "NodeIQQNTWrapperEngine"); engineCls->IsObject()) {
        if (auto eInst = CallMethod(context, engineCls.As<v8::Object>(), "get"); eInst && (*eInst)->IsObject()) {
            (void) storeHandle(isolate, context, mEngine, *eInst);
        }
    }

    if (const auto o3Cls = GetProperty(context, exports, "NodeIO3MiscService"); o3Cls->IsObject()) {
        if (auto o3Inst = CallMethod(context, o3Cls.As<v8::Object>(), "get"); o3Inst && (*o3Inst)->IsObject()) {
            (void) storeHandle(isolate, context, mO3Service, *o3Inst);
        }
    }

    if (const auto loginCls = GetProperty(context, exports, "NodeIKernelLoginService"); loginCls->IsObject()) {
        if (auto lInst = CallMethod(context, loginCls.As<v8::Object>(), "get"); lInst && (*lInst)->IsObject()) {
            (void) storeHandle(isolate, context, mLoginService, *lInst);
        }
    }

    if (Host::IsHeadless()) {
        return;
    }

    const auto sessClsVal = GetProperty(context, exports, "NodeIQQNTWrapperSession");
    if (!sessClsVal->IsObject()) {
        return;
    }
    const auto sessCls = sessClsVal.As<v8::Object>();

    static constexpr auto kHookSrc =
            "(function(exportsObj, origCls, onReady, onGproReady) {\n"
            "  const origGet = origCls.getNTWrapperSession;\n"
            "  if (typeof origGet !== 'function') return;\n"
            "  const isReady = (s) => {\n"
            "    try {\n"
            "      if (!s) return false;\n"
            "      if (s.getAccountPath?.(0)) return true;\n"
            "      return Boolean(globalThis.authData?.uid && s.getMsgService?.());\n"
            "    } catch (_) { return false; }\n"
            "  };\n"
            "  const fire = (s, cfg, uid) => {\n"
            "    try { onReady(s, cfg || null, String(uid || '')); } catch (_) {}\n"
            "  };\n"
            "  if (exportsObj.__cloverSessionObserved) return;\n"
            "  Object.defineProperty(exportsObj, '__cloverSessionObserved', { value: true });\n"
            "  const origGproCls = exportsObj.NodeIQQGProWrapperSession;\n"
            "  if (origGproCls && typeof origGproCls.getGProWrapperSession === 'function') {\n"
            "    const origGetGpro = origGproCls.getGProWrapperSession;\n"
            "    const wrapGpro = (gpSess, gpSid) => {\n"
            "      if (!gpSess || typeof gpSess !== 'object') return gpSess;\n"
            "      try { onGproReady(gpSess, String(gpSid || ''), ''); } catch (_) {}\n"
            "      if (typeof gpSess.init === 'function' && !gpSess.__cloverWrappedInit && "
            "Object.isExtensible(gpSess)) {\n"
            "        const origGpInit = gpSess.init;\n"
            "        Object.defineProperty(gpSess, '__cloverWrappedInit', { value: true });\n"
            "        Object.defineProperty(gpSess, 'init', {\n"
            "          configurable: true,\n"
            "          writable: true,\n"
            "          value: function(...gpInitArgs) {\n"
            "            const args = gpInitArgs.slice();\n"
            "            const listener = args[2];\n"
            "            if (listener && (typeof listener === 'object' || typeof listener === 'function')) {\n"
            "              args[2] = new Proxy({}, {\n"
            "                get(_t, prop) {\n"
            "                  const fn = Reflect.get(listener, prop, listener);\n"
            "                  if (prop !== 'onGetSelfTinyId') {\n"
            "                    return typeof fn === 'function' ? fn.bind(listener) : fn;\n"
            "                  }\n"
            "                  return (...cbArgs) => {\n"
            "                    const res = typeof fn === 'function' ? fn.apply(listener, cbArgs) : undefined;\n"
            "                    try { onGproReady(gpSess, String(gpSid || ''), String(cbArgs[0] ?? '')); } catch (_) "
            "{}\n"
            "                    return res;\n"
            "                  };\n"
            "                }\n"
            "              });\n"
            "            }\n"
            "            return origGpInit.apply(this, args);\n"
            "          }\n"
            "        });\n"
            "      }\n"
            "      return gpSess;\n"
            "    };\n"
            "    const hookedGetGpro = (...args) => wrapGpro(origGetGpro.apply(origGproCls, args), args[0]);\n"
            "    const gproClsProxy = new Proxy(function() {}, {\n"
            "      get(_t, prop) {\n"
            "        if (prop === 'getGProWrapperSession') return hookedGetGpro;\n"
            "        const val = Reflect.get(origGproCls, prop, origGproCls);\n"
            "        return typeof val === 'function' ? val.bind(origGproCls) : val;\n"
            "      }\n"
            "    });\n"
            "    Object.defineProperty(exportsObj, 'NodeIQQGProWrapperSession', {\n"
            "      value: gproClsProxy, writable: true, enumerable: true, configurable: true\n"
            "    });\n"
            "  }\n"
            "  const wrapSess = (sess, sid) => {\n"
            "    if (!sess || typeof sess !== 'object' || String(sid || '').startsWith('gpro')) return sess;\n"
            "    if (isReady(sess)) { fire(sess, null, ''); return sess; }\n"
            "    if (typeof sess.init === 'function' && !sess.__cloverWrappedInit && Object.isExtensible(sess)) {\n"
            "      const origInit = sess.init;\n"
            "      Object.defineProperty(sess, '__cloverWrappedInit', { value: true });\n"
            "      Object.defineProperty(sess, 'init', {\n"
            "        configurable: true,\n"
            "        writable: true,\n"
            "        value: function(...initArgs) {\n"
            "          const cfg = initArgs[0];\n"
            "          const args = initArgs.slice();\n"
            "          const listener = args[3];\n"
            "          const hasListener = Boolean(listener && (typeof listener === 'object' || typeof listener === "
            "'function'));\n"
            "          if (hasListener) {\n"
            "            args[3] = new Proxy({}, {\n"
            "              get(_t, prop) {\n"
            "                const fn = Reflect.get(listener, prop, listener);\n"
            "                if (prop !== 'onSessionInitComplete') {\n"
            "                  return typeof fn === 'function' ? fn.bind(listener) : fn;\n"
            "                }\n"
            "                return (...cbArgs) => {\n"
            "                  const res = typeof fn === 'function' ? fn.apply(listener, cbArgs) : undefined;\n"
            "                  const a0 = cbArgs[0];\n"
            "                  const code = (a0 && typeof a0 === 'object') ? Number(a0.result ?? 0) : Number(a0 ?? "
            "0);\n"
            "                  const uid = (a0 && typeof a0 === 'object') ? String(a0.uid ?? '') : String(cbArgs[2] ?? "
            "'');\n"
            "                  if (code === 0) fire(sess, cfg, uid);\n"
            "                  return res;\n"
            "                };\n"
            "              }\n"
            "            });\n"
            "          }\n"
            "          const r = origInit.apply(this, args);\n"
            "          if (!hasListener && isReady(sess)) fire(sess, cfg, '');\n"
            "          return r;\n"
            "        }\n"
            "      });\n"
            "    }\n"
            "    return sess;\n"
            "  };\n"
            "  const hookedGet = (...args) => wrapSess(origGet.apply(origCls, args), args[0]);\n"
            "  const clsProxy = new Proxy(function() {}, {\n"
            "    get(_t, prop) {\n"
            "      if (prop === 'getNTWrapperSession') return hookedGet;\n"
            "      const val = Reflect.get(origCls, prop, origCls);\n"
            "      return typeof val === 'function' ? val.bind(origCls) : val;\n"
            "    }\n"
            "  });\n"
            "  Object.defineProperty(exportsObj, 'NodeIQQNTWrapperSession', {\n"
            "    value: clsProxy, writable: true, enumerable: true, configurable: true\n"
            "  });\n"
            "})";
    v8::Local<v8::Script> script;
    if (!v8::Script::Compile(context, V8Str(isolate, kHookSrc)).ToLocal(&script)) {
        return;
    }
    v8::Local<v8::Value> hookFn;
    if (!script->Run(context).ToLocal(&hookFn) || !hookFn->IsFunction()) {
        return;
    }
    v8::Local<v8::Function> cb;
    if (!v8::Function::New(
                 context,
                 +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                     auto* const iso = info.GetIsolate();
                     const auto  ctx = iso->GetCurrentContext();
                     if (info.Length() < 1 || !info[0]->IsObject() || ctx.IsEmpty() || instance().isolate() != iso) {
                         return;
                     }
                     const auto curSelf = NtStore::instance().getSelfAccount();
                     auto       uin     = curSelf.uin;
                     auto       uid     = curSelf.uid;
                     if (info.Length() >= 2 && info[1]->IsObject()) {
                         const auto cfg = info[1].As<v8::Object>();
                         if (const auto cfgUin = ToInt64(ctx, GetProperty(ctx, cfg, "selfUin")); cfgUin > 0) {
                             uin = cfgUin;
                         }
                         if (const auto cfgUid = ToUtf8(iso, GetProperty(ctx, cfg, "selfUid")); !cfgUid.empty()) {
                             uid = cfgUid;
                         }
                     }
                     if (info.Length() >= 3 && info[2]->IsString()) {
                         if (const auto cbUid = ToUtf8(iso, info[2]); !cbUid.empty()) {
                             uid = cbUid;
                         }
                     }
                     if (uin > 0 || !uid.empty()) {
                         NtStore::instance().setSelfAccount(uin, uid, curSelf.nickname, true);
                     }
                     if (!instance().isSessionReady()) {
                         instance().onSessionInitialized(iso, ctx, info[0].As<v8::Object>());
                     }
                 })
                 .ToLocal(&cb)) {
        return;
    }
    v8::Local<v8::Function> gpCb;
    if (!v8::Function::New(
                 context,
                 +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                     auto* const iso = info.GetIsolate();
                     if (instance().isolate() != iso) {
                         return;
                     }
                     const auto c = iso->GetCurrentContext();
                     if (info.Length() >= 1 && info[0]->IsObject() && !c.IsEmpty()) {
                         std::string sid;
                         if (info.Length() >= 2 && info[1]->IsString()) {
                             sid = ToUtf8(iso, info[1]);
                         }
                         auto&           self = instance();
                         Alka::Value     prevGpro;
                         std::lock_guard lock(self.mMutex);
                         if (self.storeHandleLocked(iso, c, self.mSessionGpro, info[0], prevGpro) && !sid.empty()) {
                             self.mGproSessionId = std::move(sid);
                         }
                     }
                     if (info.Length() >= 3 && info[2]->IsString()) {
                         if (auto tinyId = ToUtf8(iso, info[2]); !tinyId.empty() && tinyId != "0") {
                             NtStore::instance().setGuildSelfTinyId(std::move(tinyId));
                         }
                     }
                 })
                 .ToLocal(&gpCb)) {
        return;
    }
    v8::Local<v8::Value> hookArgs[4] = {
            exports,
            sessCls,
            cb,
            gpCb,
    };
    (void) hookFn.As<v8::Function>()->Call(context, context->Global(), 4, hookArgs);
}

void NtSessionBridge::onSessionInitialized(v8::Isolate*           isolate,
                                           v8::Local<v8::Context> context,
                                           v8::Local<v8::Object>  sessionObj) {
    if (!storeHandle(isolate, context, mSession, sessionObj)) {
        return;
    }
    if (!Host::IsHeadless()) {
        static std::atomic sTpSigInited{false};
        if (!sTpSigInited.exchange(true, std::memory_order_acq_rel)) {
            if (const auto eng = engine(isolate); !eng.IsEmpty()) {
                if (auto tpVal = CallMethod(context, eng, "getThirdPartySigService"); tpVal && (*tpVal)->IsObject()) {
                    std::string          tpPath;
                    v8::Local<v8::Value> pArgs[1] = {v8::Integer::New(isolate, 0)};
                    if (auto ap = CallMethod(context, sessionObj, "getAccountPath", pArgs); ap && (*ap)->IsString()) {
                        tpPath = ToUtf8(isolate, *ap);
                    }
                    if (tpPath.empty()) {
                        std::error_code ec;
                        const auto      fallbackDir =
                                std::filesystem::path{Host::GetEnvironment().dataDir} / "nt" / "global";
                        std::filesystem::create_directories(fallbackDir, ec);
                        tpPath = fallbackDir.string();
                    }
                    std::string defaultBid = "537328836";
                    if (const auto envAppId = Host::GetEnvironment().appId; !envAppId.empty()) {
                        std::int32_t parsed = 0;
                        const auto [ptr, ec] =
                                std::from_chars(envAppId.data(), envAppId.data() + envAppId.size(), parsed);
                        if (ec == std::errc{} && ptr == envAppId.data() + envAppId.size() && parsed > 0) {
                            defaultBid = envAppId;
                        }
                    }
                    const auto tpCfg = v8::Object::New(isolate);
                    SetPropertyStr(context, tpCfg, "commonPath", tpPath);
                    SetPropertyStr(context, tpCfg, "openidPath", tpPath);
                    SetPropertyStr(context, tpCfg, "bid", defaultBid);
                    v8::Local<v8::Value> tpArgs[1] = {tpCfg};
                    (void) CallMethod(context, (*tpVal).As<v8::Object>(), "initConfig", tpArgs);
                }
            }
        }
    }
    mSessionReady.store(true, std::memory_order_release);
    NtEventRouter::instance().attachToSession(isolate, context, sessionObj);

    {
        const auto   curSelf = NtStore::instance().getSelfAccount();
        std::int64_t uin     = curSelf.uin;
        std::string  uid     = curSelf.uid;
        std::string  nick    = curSelf.nickname;

        if (const auto authVal = GetProperty(context, context->Global(), "authData");
            !authVal.IsEmpty() && authVal->IsObject() && !authVal->IsNull()) {
            const auto authObj = authVal.As<v8::Object>();
            if (uin <= 0) {
                uin = ToInt64(context, GetProperty(context, authObj, "uin"));
            }
            if (uid.empty()) {
                uid = ToUtf8(isolate, GetProperty(context, authObj, "uid"));
            }
            if (nick.empty()) {
                nick = ToUtf8(isolate, GetProperty(context, authObj, "nickName"));
                if (nick.empty()) {
                    nick = ToUtf8(isolate, GetProperty(context, authObj, "nickname"));
                }
            }
        }

        if (uid.empty() && uin > 0) {
            uid = ResolveUidFromKernelSync(isolate, context, uin);
        }
        if (!uid.empty() && (uin <= 0 || nick.empty())) {
            if (const auto base = QueryCachedBaseProfileSync(isolate, context, uid)) {
                if (uin <= 0) {
                    uin = base->uin;
                }
                if (nick.empty()) {
                    nick = base->nickname;
                }
            }
            if (uin <= 0) {
                uin = ResolveUinFromKernelSync(isolate, context, uid);
            }
        }

        if (uin > 0 || !uid.empty() || !nick.empty()) {
            NtStore::instance().setSelfAccount(uin, uid, nick, true);
        } else {
            NtStore::instance().setOnline(true);
        }
    }

    {
        bool        needGproLookup = false;
        std::string gproSid;
        {
            std::lock_guard lock(mMutex);
            needGproLookup = (!mSessionGpro.valid() || !mSessionGpro.belongsTo(isolate)) && !mGproSessionId.empty();
            gproSid        = mGproSessionId;
        }
        if (needGproLookup) {
            if (const auto exp = wrapperExports(isolate); !exp.IsEmpty()) {
                if (const auto gpSessCls = GetProperty(context, exp, "NodeIQQGProWrapperSession");
                    gpSessCls->IsObject()) {
                    v8::Local<v8::Value> gArgs[1] = {V8Str(isolate, gproSid)};
                    if (auto gpSess = CallMethod(context, gpSessCls.As<v8::Object>(), "getGProWrapperSession", gArgs);
                        gpSess && (*gpSess)->IsObject()) {
                        (void) storeHandle(isolate, context, mSessionGpro, *gpSess);
                    }
                }
            }
        }
    }

    if (!mReadyPublished.exchange(true, std::memory_order_acq_rel)) {
        Host::SetPhase("ready");
        const auto self = NtStore::instance().getSelfAccount();
        const auto env  = Host::GetEnvironment();
        SessionDetail::BridgeLogger().info(
                "Session initialized (uin={}, mode={}, version={})", self.uin, env.mode, env.qqVersion);
        // respect
        LoggerRegistry::getInstance().getOrCreate("CloverCore")->info("アトリは、高性能ですから!");
        (void) NtEventRouterAccess::publish<Event::Events::Ready>(Event::ReadyEvent{
                .uin         = self.uin,
                .uid         = self.uid,
                .nickname    = self.nickname,
                .runtimeMode = env.mode,
                .qqVersion   = env.qqVersion,
        });
    }
}


} // namespace CloverNT::Core::Nt
