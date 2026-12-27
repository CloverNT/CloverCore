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

    auto ReadHeadlessSnapshot() -> std::optional<CloverHeadlessConfigSnapshot> {
        using GetCfgFn       = CloverBool(CloverNT_KERNEL_CALL*)(CloverHeadlessConfigSnapshot*);
        static const auto fn = reinterpret_cast<GetCfgFn>(Host::ResolveHostSymbol("CloverHostGetHeadlessConfig"));
        if (fn == nullptr) {
            return std::nullopt;
        }
        CloverHeadlessConfigSnapshot snap{};
        if (fn(&snap) == 0) {
            return std::nullopt;
        }
        return snap;
    }


    auto ResolveHeadlessRuntimeMetadata(v8::Isolate*                                       isolate,
                                        const v8::Local<v8::Context>                       ctx,
                                        const v8::Local<v8::Object>                        loginSvc,
                                        const std::optional<CloverHeadlessConfigSnapshot>& snapOpt)
            -> HeadlessRuntimeMetadata {
        auto nonEmptyOr = [](const char* s, std::string fallback) -> std::string {
            return (s != nullptr && s[0] != '\0') ? std::string{s} : std::move(fallback);
        };
        const auto        hostEnv   = Host::GetEnvironment();
        const std::string rawVer    = snapOpt ? nonEmptyOr(snapOpt->qqVersion, hostEnv.qqVersion) : hostEnv.qqVersion;
        const auto        dashPos   = rawVer.find('-');
        const std::string baseVer   = dashPos != std::string::npos ? rawVer.substr(0, dashPos) : rawVer;
        const std::string verSuffix = dashPos != std::string::npos ? rawVer.substr(dashPos + 1) : hostEnv.buildId;
        const std::string buildId   = snapOpt ? nonEmptyOr(snapOpt->buildId, verSuffix) : verSuffix;

        HeadlessRuntimeMetadata meta{};
        meta.dataDir = snapOpt ? nonEmptyOr(snapOpt->dataDir, hostEnv.dataDir) : hostEnv.dataDir;
        meta.qqVer =
                (dashPos != std::string::npos || buildId.empty()) ? rawVer : std::format("{}-{}", baseVer, buildId);
        meta.appId = snapOpt ? nonEmptyOr(snapOpt->appId, hostEnv.appId) : hostEnv.appId;
        meta.qua   = snapOpt ? nonEmptyOr(snapOpt->qua, hostEnv.qua) : hostEnv.qua;
#if defined(CloverNT_SYSTEM_MACOS)
        constexpr const char* kDefaultHostName = "MacBook-Pro.local";
        constexpr const char* kDefaultOsVer    = "macOS 15.3.1";
        constexpr const char* kDefaultOsRel    = "24.3.0";
#elif defined(CloverNT_SYSTEM_LINUX)
        constexpr const char* kDefaultHostName = "clover-desktop";
        constexpr const char* kDefaultOsVer    = "Linux 6.8.0";
        constexpr const char* kDefaultOsRel    = "6.8.0";
#else
        constexpr const char* kDefaultHostName = "DESKTOP-CLOVER";
        constexpr const char* kDefaultOsVer    = "Windows 10.0.22631";
        constexpr const char* kDefaultOsRel    = "10.0.22631";
#endif
        meta.hostName = snapOpt ? nonEmptyOr(snapOpt->hostName, kDefaultHostName) : kDefaultHostName;
        meta.osVer    = snapOpt ? nonEmptyOr(snapOpt->osVersion, kDefaultOsVer) : kDefaultOsVer;
        meta.osRel    = snapOpt ? nonEmptyOr(snapOpt->osRelease, kDefaultOsRel) : kDefaultOsRel;
        meta.cpuName  = snapOpt ? nonEmptyOr(snapOpt->cpuName, "") : "";

        const std::string rawGuid = snapOpt ? nonEmptyOr(snapOpt->machineGuid, meta.hostName) : meta.hostName;
        meta.guid                 = Md5StringHex(rawGuid);
        if (!loginSvc.IsEmpty()) {
            if (auto nativeGuid = CallMethod(ctx, loginSvc, "getMachineGuid");
                nativeGuid && (*nativeGuid)->IsString()) {
                if (const auto ng = ToUtf8(isolate, *nativeGuid); !ng.empty()) {
                    meta.guid = ng;
                }
            }
        }
        return meta;
    }

} // namespace SessionDetail

auto NtSessionBridge::startHeadless() -> Expected<void> {
    Host::SetPhase("starting-nt");
    auto* const currentIso = v8::Isolate::TryGetCurrent();
    if (currentIso == nullptr || !Platform::NodeEnvironment::isPresent()) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "Node environment is not attached"));
    }
    const v8::Isolate::Scope     is(currentIso);
    const v8::HandleScope        hs(currentIso);
    Platform::EnvironmentContext envCtx{};
    if (!Platform::NodeEnvironment::current(envCtx) || envCtx.isolate == nullptr || envCtx.context.IsEmpty()) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "Node environment is not attached"));
    }
    auto* const              isolate = envCtx.isolate;
    const auto               ctx     = envCtx.context;
    const v8::Context::Scope cs(ctx);
    {
        std::lock_guard lock(mMutex);
        attachIsolateLocked(isolate, ctx);
    }

    const auto  snapOpt         = SessionDetail::ReadHeadlessSnapshot();
    const char* wrapperOverride = snapOpt && snapOpt->wrapperPath != nullptr && snapOpt->wrapperPath[0] != '\0'
                                          ? snapOpt->wrapperPath
                                          : nullptr;

    using LoadWrapperFn = CloverBool(CloverNT_KERNEL_CALL*)(const char*, char*, std::size_t);
    if (const auto loadFn = reinterpret_cast<LoadWrapperFn>(Host::ResolveHostSymbol("CloverHostLoadWrapper"));
        loadFn != nullptr) {
        char errBuf[512]{};
        if (loadFn(wrapperOverride, errBuf, sizeof(errBuf)) == 0) {
            if (wrapperOverride == nullptr) {
                SessionDetail::BridgeLogger().info("Standalone headless mode initialized (wrapper=none)");
                Host::SetPhase("ready");
                return {};
            }
            return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::OperationFailed, std::string{errBuf}));
        }
    }

    static constexpr auto kBindWrapperSrc = "(function() {\n"
                                            "  if (typeof process._linkedBinding === 'function') {\n"
                                            "    try {\n"
                                            "      const shim = process._linkedBinding('clovernt_napi_shim');\n"
                                            "      if (shim && typeof shim.bindLoadedWrapper === 'function') {\n"
                                            "        return shim.bindLoadedWrapper();\n"
                                            "      }\n"
                                            "    } catch (_) {}\n"
                                            "  }\n"
                                            "  return null;\n"
                                            "})()";
    v8::Local<v8::Script> bindScript;
    v8::Local<v8::Value>  exportsVal;
    if (!v8::Script::Compile(ctx, V8Str(isolate, kBindWrapperSrc)).ToLocal(&bindScript) ||
        !bindScript->Run(ctx).ToLocal(&exportsVal) || !exportsVal->IsObject()) {
        if (wrapperOverride == nullptr) {
            Host::SetPhase("ready");
            return {};
        }
        return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "failed binding wrapper.node exports"));
    }

    using SetBoundFn = void(CloverNT_KERNEL_CALL*)(CloverBool);
    if (const auto setBound = reinterpret_cast<SetBoundFn>(Host::ResolveHostSymbol("CloverHostSetWrapperBound"))) {
        setBound(1);
    }

    const auto exports = exportsVal.As<v8::Object>();
    onWrapperExportsAvailable(isolate, ctx, exports);

    const auto engine = loadObject(isolate, mEngine);
    if (engine.IsEmpty()) {
        const auto engineCls = GetProperty(ctx, exports, "NodeIQQNTWrapperEngine");
        if (engineCls.IsEmpty() || !engineCls->IsObject()) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::NotFound,
                                        "NodeIQQNTWrapperEngine missing on wrapper.node"));
        }
        return Unexpected(MakeError(
                ErrorCategory::Plugin, CommonErrorCode::OperationFailed, "NodeIQQNTWrapperEngine.get failed"));
    }

    const auto meta = SessionDetail::ResolveHeadlessRuntimeMetadata(isolate, ctx, loginService(isolate), snapOpt);
    const auto& [dataDir, qqVer, appId, qua, hostNm, osVer, osRel, cpuName, guidMd5] = meta;
    if (qqVer.empty() || appId.empty() || qua.empty()) {
        return Unexpected(
                MakeError(ErrorCategory::Plugin,
                          CommonErrorCode::InvalidState,
                          "Missing client metadata (version, app_id, or qua); re-extract backend using CloverTools"));
    }

    std::error_code ec;
    const auto      ntDataRoot = std::filesystem::path{dataDir} / "nt";
    const auto      ntGlobal   = ntDataRoot / "global";
    const auto      ntAccounts = ntDataRoot / "accounts";
    const auto      ntDownload = std::filesystem::path{dataDir} / "downloads";
    std::filesystem::create_directories(ntGlobal, ec);
    std::filesystem::create_directories(ntAccounts, ec);
    std::filesystem::create_directories(ntDownload, ec);

#if defined(CloverNT_SYSTEM_MACOS)
    constexpr std::int32_t kNtPlatformType = 4; // PlatformType.kMACOS = 4
#elif defined(CloverNT_SYSTEM_LINUX)
    constexpr std::int32_t kNtPlatformType = 5; // PlatformType.kLINUX = 5
#else
    constexpr std::int32_t kNtPlatformType = 3; // PlatformType.kWINDOWS = 3
#endif
    const auto desktopCfg = v8::Object::New(isolate);
    SetPropertyStr(ctx, desktopCfg, "base_path_prefix", "");
    SetPropertyInt(ctx, desktopCfg, "platform_type", kNtPlatformType);
    SetPropertyInt(ctx, desktopCfg, "app_type", 4); // AppType.kDESKTOP = 4
    SetPropertyStr(ctx, desktopCfg, "app_version", qqVer);
    SetPropertyStr(ctx, desktopCfg, "os_version", osVer);
    SetPropertyBool(ctx, desktopCfg, "use_xlog", true);
    SetPropertyStr(ctx, desktopCfg, "qua", qua);
    const auto globalPathCfg = v8::Object::New(isolate);
    SetPropertyStr(ctx, globalPathCfg, "desktopGlobalPath", ntGlobal.string());
    SetProperty(ctx, desktopCfg, "global_path_config", globalPathCfg);
    const auto thumbCfg = v8::Object::New(isolate);
    SetPropertyInt(ctx, thumbCfg, "maxSide", 324);
    SetPropertyInt(ctx, thumbCfg, "minSide", 48);
    SetPropertyInt(ctx, thumbCfg, "longLimit", 6);
    SetPropertyInt(ctx, thumbCfg, "density", 2);
    SetProperty(ctx, desktopCfg, "thumb_config", thumbCfg);
    SetPropertyBool(ctx, desktopCfg, "enableEnvConfig", false);

    static constexpr auto kGlobalAdapterSrc =
            "(function(clientVer, guid, hostName, osVer, cpuName) {\n"
            "  const deviceInfo = { guid, buildVer: clientVer, localId: 2052, devName: hostName, devType: "
#if defined(CloverNT_SYSTEM_MACOS)
            "'Darwin', vendorName: '', osVer, vendorOsName: 'darwin', setMute: false, vendorType: 0 };\n"
#elif defined(CloverNT_SYSTEM_LINUX)
            "'Linux', vendorName: '', osVer, vendorOsName: 'linux', setMute: false, vendorType: 0 };\n"
#else
            "'Windows_NT', vendorName: '', osVer, vendorOsName: 'win32', setMute: false, vendorType: 0 };\n"
#endif
            "  const codecInfo = { platformChipInfo: cpuName, osVersion: osVer, deviceName: hostName };\n"
            "  const base = {\n"
            "    onLog() {},\n"
            "    onGetSrvCalTime: () => '0',\n"
            "    onShowErrUITips: () => '0',\n"
            "    async getMarkdownPlainText(reqs, cb) {\n"
            "      const results = Array.isArray(reqs) ? reqs.map((r) => ({ msgId: r?.msgId, content: "
            "Array.isArray(r?.markdownElements) ? r.markdownElements.map((x) => x?.content || '').join('').trim() : '' "
            "})) : [];\n"
            "      cb?.onResult?.(0, '', results);\n"
            "      return { errCode: 0, errMsg: '', results };\n"
            "    },\n"
            "    fixPicImgType: async () => '',\n"
            "    getAppSetting: () => ({ colorUser: false, debugVersion: false, publicVersion: false, grayVersion: "
            "false }),\n"
            "    onInstallFinished() {},\n"
            "    onSendSSORequest() {},\n"
            "    getDeviceInfo: () => ({ ...deviceInfo }),\n"
            "    getActiveIPStackType: () => 0,\n"
            "    getMSFUsedIpProtocolType: () => 0,\n"
            "    generatePicAioThumb: () => false,\n"
            "    generateThumb: () => false,\n"
            "    getRichMediaImgSize: () => ({ width: 0, height: 0 }),\n"
            "    tryErasePrivacyInfo: () => ({ results: new Map() }),\n"
            "    getFlashTransferThumbnailSavePathWithId: () => '',\n"
            "    detectPrivacyInfo: (req) => ({ path: req?.path || '', results: new Map() }),\n"
            "    getFileAssistantSwitch: () => false,\n"
            "    iOSAlbumAssetExists: () => false,\n"
            "    checkiOSAlbumPermission: () => 0,\n"
            "    onDataReport() {},\n"
            "    onDataReportWithAppKey() {},\n"
            "    onParseMarkdown: (req) => ({ result: 0, errMsg: '', parseResult: req?.markdownText || '' }),\n"
            "    onGetMqqOpentelemetryTraceReportPlan: () => ({ isOpen: false, isReport: false }),\n"
            "    onCompressVideo: () => ({ code: 1, errMsg: '' }),\n"
            "    getDeviceCodecFormatInfo: () => ({ ...codecInfo }),\n"
            "    avifTranscodeJpgAndGenAIOThumb: () => ({ transcodeStep: 1, genAioResult: false }),\n"
            "  };\n"
            "  return new Proxy(base, { get(t, p, r) { if (p in t || typeof p === 'symbol') return Reflect.get(t, p, "
            "r); return () => {}; } });\n"
            "})";
    v8::Local<v8::Value>  globalAdapter = CreateJsListenerProxy(isolate, ctx, v8::Object::New(isolate));
    v8::Local<v8::Script> gaScript;
    if (v8::Script::Compile(ctx, V8Str(isolate, kGlobalAdapterSrc)).ToLocal(&gaScript)) {
        v8::Local<v8::Value> gaFn;
        if (gaScript->Run(ctx).ToLocal(&gaFn) && gaFn->IsFunction()) {
            v8::Local<v8::Value> gaArgs[5] = {
                    V8Str(isolate, qqVer),
                    V8Str(isolate, guidMd5),
                    V8Str(isolate, hostNm),
                    V8Str(isolate, osVer),
                    V8Str(isolate, cpuName),
            };
            (void) gaFn.As<v8::Function>()->Call(ctx, ctx->Global(), 5, gaArgs).ToLocal(&globalAdapter);
        }
    }

    v8::Local<v8::Value> engArgs[2] = {desktopCfg, globalAdapter};
    (void) CallMethod(ctx, engine, "initWithDeskTopConfig", engArgs);

    if (auto tpVal = CallMethod(ctx, engine, "getThirdPartySigService"); tpVal && (*tpVal)->IsObject()) {
        const auto tpCfg = v8::Object::New(isolate);
        SetPropertyStr(ctx, tpCfg, "commonPath", ntGlobal.string());
        SetPropertyStr(ctx, tpCfg, "openidPath", ntGlobal.string());
        SetPropertyStr(ctx, tpCfg, "bid", appId.empty() ? "537328836" : appId);
        v8::Local<v8::Value> tpArgs[1] = {tpCfg};
        (void) CallMethod(ctx, (*tpVal).As<v8::Object>(), "initConfig", tpArgs);
    }

    if (const auto startupCls = GetProperty(ctx, exports, "NodeIQQNTStartupSessionWrapper"); startupCls->IsObject()) {
        if (auto startupVal = CallMethod(ctx, startupCls.As<v8::Object>(), "create");
            startupVal && (*startupVal)->IsObject()) {
            const auto startupObj = startupVal->As<v8::Object>();
            (void) storeHandle(isolate, ctx, mStartupSession, startupObj);
            std::string ntSid   = "nt_1";
            std::string gproSid = "gpro_1";
            if (auto idListVal = CallMethod(ctx, startupObj, "getSessionIdList"); idListVal && (*idListVal)->IsMap()) {
                const auto           idMap = (*idListVal).As<v8::Map>();
                v8::Local<v8::Value> ntIdVal;
                if (idMap->Get(ctx, V8Str(isolate, "nt")).ToLocal(&ntIdVal) && ntIdVal->IsString()) {
                    if (const auto s = ToUtf8(isolate, ntIdVal); !s.empty())
                        ntSid = s;
                }
                v8::Local<v8::Value> gpIdVal;
                if (idMap->Get(ctx, V8Str(isolate, "gpro")).ToLocal(&gpIdVal) && gpIdVal->IsString()) {
                    if (const auto s = ToUtf8(isolate, gpIdVal); !s.empty())
                        gproSid = s;
                }
            }
            {
                std::lock_guard lock(mMutex);
                if (mIsolate.load(std::memory_order_acquire) == isolate) {
                    mNtSessionId   = ntSid;
                    mGproSessionId = gproSid;
                }
            }
            if (const auto ntSessCls = GetProperty(ctx, exports, "NodeIQQNTWrapperSession"); ntSessCls->IsObject()) {
                v8::Local<v8::Value> sArgs[1] = {V8Str(isolate, ntSid)};
                if (auto ntSess = CallMethod(ctx, ntSessCls.As<v8::Object>(), "getNTWrapperSession", sArgs);
                    ntSess && (*ntSess)->IsObject()) {
                    (void) storeHandle(isolate, ctx, mSession, *ntSess);
                }
            }
            if (const auto gpSessCls = GetProperty(ctx, exports, "NodeIQQGProWrapperSession"); gpSessCls->IsObject()) {
                v8::Local<v8::Value> gArgs[1] = {V8Str(isolate, gproSid)};
                if (auto gpSess = CallMethod(ctx, gpSessCls.As<v8::Object>(), "getGProWrapperSession", gArgs);
                    gpSess && (*gpSess)->IsObject()) {
                    (void) storeHandle(isolate, ctx, mSessionGpro, *gpSess);
                }
            }
        }
    }

    UiTelemetrySimulator::instance().initialize(isolate, ctx, exports, appId);

    SessionDetail::BridgeLogger().info("Wrapper engine initialized (version={}, qua={})", qqVer, qua);

    if (const auto loginSvc = loginService(isolate); !loginSvc.IsEmpty()) {
        const auto loginCfg = v8::Object::New(isolate);
        SetPropertyStr(ctx, loginCfg, "machineId", "");
        SetPropertyStr(ctx, loginCfg, "appid", appId);
        SetPropertyStr(ctx, loginCfg, "platVer", osRel);
        SetPropertyStr(ctx, loginCfg, "commonPath", ntGlobal.string());
        SetPropertyStr(ctx, loginCfg, "clientVer", qqVer);
        SetPropertyStr(ctx, loginCfg, "hostName", hostNm);
        SetPropertyBool(ctx, loginCfg, "externalVersion", false);
        v8::Local<v8::Value> lCfgArgs[1] = {loginCfg};
        (void) CallMethod(ctx, loginSvc, "initConfig", lCfgArgs);

        startHeadlessLoginFlow(isolate, ctx, qqVer);
    }

    return {};
}

void NtSessionBridge::startHeadlessLoginFlow(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const std::string&           qqVer) {
    const auto loginSvc = loginService(isolate);
    if (loginSvc.IsEmpty()) {
        return;
    }
    mLoginConnected.store(false, std::memory_order_release);
    const auto snapOpt  = SessionDetail::ReadHeadlessSnapshot();
    const auto handlers = v8::Object::New(isolate);

    v8::Local<v8::Function> qrFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const iso = info.GetIsolate();
                    if (instance().isolate() != iso) {
                        return;
                    }
                    const auto c = iso->GetCurrentContext();
                    if (info.Length() < 1 || !info[0]->IsObject())
                        return;
                    auto obj = info[0].As<v8::Object>();
                    if (const auto inner = GetProperty(c, obj, "qrcodeInfo"); !inner.IsEmpty() && inner->IsObject()) {
                        obj = inner.As<v8::Object>();
                    }
                    const auto  pngB64   = ToUtf8(iso, GetProperty(c, obj, "pngBase64QrcodeData"));
                    const auto  qrUrl    = ToUtf8(iso, GetProperty(c, obj, "qrcodeUrl"));
                    const auto  expire   = ToInt32(c, GetProperty(c, obj, "expireTime"), 120);
                    std::string b64Clean = pngB64;
                    if (const auto comma = b64Clean.find(','); comma != std::string::npos) {
                        b64Clean = b64Clean.substr(comma + 1);
                    }
                    const auto  pngPath = (Host::GetDataDirectory() / "nt" / "qrcode.png").string();
                    std::string terminalQr;
                    if (const auto pngBytes = Base64Decode(b64Clean)) {
                        std::error_code ec;
                        std::filesystem::create_directories(Host::GetDataDirectory() / "nt", ec);
                        if (std::ofstream ofs(pngPath, std::ios::binary | std::ios::trunc); ofs && !pngBytes->empty()) {
                            ofs.write(reinterpret_cast<const char*>(pngBytes->data()),
                                      static_cast<std::streamsize>(pngBytes->size()));
                        }
                        if (const auto ascii = RenderPngQrToTerminal(*pngBytes)) {
                            terminalQr = *ascii;
                            SessionDetail::BridgeLogger().info(
                                    "QR code ready (path=\"{}\", expireSeconds={})\n{}", pngPath, expire, terminalQr);
                        }
                    }
                    CloverNT::Nt::QrCodeInfo qrInfo{
                            .pngBase64     = b64Clean,
                            .qrcodeUrl     = qrUrl,
                            .expireSeconds = expire,
                            .pngPath       = pngPath,
                            .terminalText  = std::move(terminalQr),
                    };
                    NtStore::instance().setLastQrCode(qrInfo);
                    NtEventRouter::instance().settleQrCode(qrInfo);
                    Host::SetPhase("waiting-qrcode");
                    (void) NtEventRouterAccess::publish<Event::Events::LoginQrCode>(Event::LoginQrCodeEvent{
                            .pngBase64     = b64Clean,
                            .qrcodeUrl     = qrUrl,
                            .expireSeconds = expire,
                            .pngPath       = pngPath,
                    });
                })
                .ToLocal(&qrFn)) {
        SetProperty(ctx, handlers, "onQRCodeGetPicture", qrFn);
    }

    v8::Local<v8::Function> scanFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const iso = info.GetIsolate();
                    if (instance().isolate() != iso) {
                        return;
                    }
                    const auto  c = iso->GetCurrentContext();
                    std::string avatar;
                    if (info.Length() >= 2 && info[1]->IsString()) {
                        avatar = ToUtf8(iso, info[1]);
                    } else if (info.Length() >= 1 && info[0]->IsObject()) {
                        avatar = ToUtf8(iso, GetProperty(c, info[0].As<v8::Object>(), "avatarUrl"));
                    }
                    if (const auto ls = instance().loginService(iso); !ls.IsEmpty()) {
                        v8::Local<v8::Value> tArg[1] = {v8::Boolean::New(iso, true)};
                        (void) CallMethod(c, ls, "setAutoLogin", tArg);
                        (void) CallMethod(c, ls, "setRemerberPwd", tArg);
                    }
                    SessionDetail::BridgeLogger().info("QR code scanned; awaiting mobile confirmation.");
                    (void) NtEventRouterAccess::publish<Event::Events::LoginQrCodeScanned>(
                            Event::LoginQrCodeScannedEvent{.uin = 0, .avatarUrl = std::move(avatar)});
                })
                .ToLocal(&scanFn)) {
        SetProperty(ctx, handlers, "onQRCodeSessionUserScaned", scanFn);
    }

    v8::Local<v8::Function> connectedFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    if (instance().isolate() != info.GetIsolate()) {
                        return;
                    }
                    instance().mLoginConnected.store(true, std::memory_order_release);
                    (void) NtEventRouterAccess::publish<Event::Events::LoginConnected>(
                            Event::LoginConnectedEvent{.timestamp = NowUnixSeconds()});
                })
                .ToLocal(&connectedFn)) {
        SetProperty(ctx, handlers, "onLoginConnected", connectedFn);
    }

    v8::Local<v8::Function> loggedInFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const iso = info.GetIsolate();
                    if (instance().isolate() != iso) {
                        return;
                    }
                    const auto c = iso->GetCurrentContext();
                    if (c.IsEmpty()) {
                        return;
                    }
                    std::int64_t uin = 0;
                    std::string  uid;
                    std::string  nick;
                    if (info.Length() >= 1 && info[0]->IsString()) {
                        try {
                            uin = std::stoll(ToUtf8(iso, info[0]));
                        } catch (...) {}
                    }
                    if (info.Length() >= 2 && info[1]->IsObject()) {
                        const auto uInfo = info[1].As<v8::Object>();
                        uid              = ToUtf8(iso, GetProperty(c, uInfo, "uid"));
                        nick             = ToUtf8(iso, GetProperty(c, uInfo, "nickName"));
                        if (uin == 0) {
                            uin = ToInt64(c, GetProperty(c, uInfo, "uin"));
                        }
                    } else if (info.Length() >= 1 && info[0]->IsObject()) {
                        auto uInfo = info[0].As<v8::Object>();
                        if (const auto resInner = GetProperty(c, uInfo, "result");
                            !resInner.IsEmpty() && resInner->IsObject()) {
                            uInfo = resInner.As<v8::Object>();
                        }
                        uin  = ToInt64(c, GetProperty(c, uInfo, "uin"));
                        uid  = ToUtf8(iso, GetProperty(c, uInfo, "uid"));
                        nick = ToUtf8(iso, GetProperty(c, uInfo, "nickName"));
                    }
                    if (uin > 0 && !uid.empty()) {
                        instance().bootstrapHeadlessSession(iso, c, uin, uid, nick);
                    }
                })
                .ToLocal(&loggedInFn)) {
        SetProperty(ctx, handlers, "onUserLoggedIn", loggedInFn);
        SetProperty(ctx, handlers, "onQRCodeLoginSucceed", loggedInFn);
    }

    const auto           listenerProxy = CreateJsListenerProxy(isolate, ctx, handlers);
    v8::Local<v8::Value> addArgs[1]    = {listenerProxy};
    const auto           addRes        = CallMethod(ctx, loginSvc, "addKernelLoginListener", addArgs);
    const auto           listenerToken =
            addRes && !addRes->IsEmpty() && !(*addRes)->IsUndefined() && !(*addRes)->IsNull() ? *addRes : listenerProxy;
    if (!storeHandle(isolate, ctx, mLoginListener, listenerToken)) {
        if (!listenerToken.IsEmpty() && !listenerToken->IsUndefined() && !listenerToken->IsNull()) {
            v8::Local<v8::Value> rmArgs[1] = {listenerToken};
            (void) CallMethod(ctx, loginSvc, "removeKernelLoginListener", rmArgs);
        }
        return;
    }

    {
        const auto loginGroups = v8::Array::New(isolate, 3);
        (void) loginGroups->Set(ctx, 0, V8Str(isolate, "105490"));
        (void) loginGroups->Set(ctx, 1, V8Str(isolate, "102829"));
        (void) loginGroups->Set(ctx, 2, V8Str(isolate, "103190"));
        v8::Local<v8::Value> ugArgs[1] = {loginGroups};
        (void) CallMethod(ctx, loginSvc, "registerUnitedConfigPushGroupList", ugArgs);
        v8::Local<v8::Value> ucArgs[1] = {V8Str(isolate, qqVer)};
        (void) CallMethod(ctx, loginSvc, "loadNoLoginUnitedConfig", ucArgs);
    }

    (void) CallMethod(ctx, loginSvc, "connect");
    UiTelemetrySimulator::instance().reportLoginMounted(isolate, ctx);

    if (snapOpt && snapOpt->exitOnWaiting != 0) {
        Host::SetPhase("login-ready");
        SessionDetail::BridgeLogger().info("Login service initialized (mode=exit_on_waiting, status=0)");
        Logger::flushAll();
        v8::Local<v8::Script> exitScript;
        if (v8::Script::Compile(ctx, V8Str(isolate, "process.exitCode = 0; setImmediate(() => process.exit(0));"))
                    .ToLocal(&exitScript)) {
            (void) exitScript->Run(ctx);
        }
        return;
    }

    const std::string targetUin = (snapOpt && snapOpt->uin && snapOpt->uin[0] != '\0') ? snapOpt->uin : "";
    const std::string rawPwd = (snapOpt && snapOpt->password && snapOpt->password[0] != '\0') ? snapOpt->password : "";
    std::string       pwdMd5;
    if (!rawPwd.empty()) {
        const std::string& trimmed = rawPwd;
        if (trimmed.size() >= 4 && (trimmed.starts_with("md5:") || trimmed.starts_with("MD5:"))) {
            pwdMd5 = trimmed.substr(4);
        } else {
            pwdMd5 = Md5StringHex(trimmed);
        }
    }
    const bool          allowQuick = !snapOpt || snapOpt->quickLogin != 0;
    const bool          autoLogin  = !snapOpt || snapOpt->autoLogin != 0;
    const bool          qrFallback = !snapOpt || snapOpt->qrcodeFallback != 0;
    const bool          wantQr     = !snapOpt || snapOpt->fetchQrCode != 0;
    const std::uint32_t delayMs    = (snapOpt ? snapOpt->loginDelay : 0u) * 1000u;

    static constexpr auto kDriveLoginSrc =
            "(async function(loginSvc, clientVer, targetUin, pwdMd5, allowQuick, autoLogin, qrFallback, wantQr, "
            "delayMs, isConnectedFn, onSeed, onAuth, onQuickO3, onPwdO3) {\n"
            "  const deadline = Date.now() + 5000;\n"
            "  while (!isConnectedFn() && Date.now() < deadline) {\n"
            "    await new Promise((r) => setTimeout(r, 80));\n"
            "  }\n"
            "  try {\n"
            "    if (typeof loginSvc.getLoginMiscData === 'function' && typeof loginSvc.setLoginMiscData === "
            "'function') {\n"
            "      const prev = await loginSvc.getLoginMiscData('appVersion');\n"
            "      if (prev?.value !== clientVer) await loginSvc.setLoginMiscData('appVersion', clientVer);\n"
            "    }\n"
            "  } catch (_) {}\n"
            "  if (delayMs > 0) await new Promise((r) => setTimeout(r, delayMs));\n"
            "  const prepPersist = async (u) => {\n"
            "    try {\n"
            "      loginSvc.setAutoLogin?.(Boolean(autoLogin));\n"
            "      loginSvc.setRemerberPwd?.(true);\n"
            "      if (u) await loginSvc.setLoginMiscData?.(`clearPwdOnLogout-Disable-${u}`, '0')?.catch?.(() => "
            "null);\n"
            "    } catch (_) {}\n"
            "  };\n"
            "  if (allowQuick && typeof loginSvc.getLoginList === 'function') {\n"
            "    try {\n"
            "      const res = await loginSvc.getLoginList();\n"
            "      const list = Array.isArray(res?.LocalLoginInfoList) ? res.LocalLoginInfoList : [];\n"
            "      const cand = targetUin ? list.find((x) => String(x?.uin) === targetUin && (x?.isQuickLogin || "
            "x?.isAutoLogin)) : (list.find((x) => x?.isQuickLogin && x?.isAutoLogin) || list.find((x) => "
            "x?.isQuickLogin));\n"
            "      const quickUin = String(cand?.uin || '').trim();\n"
            "      if (quickUin && typeof loginSvc.quickLoginWithUin === 'function') {\n"
            "        const candUid = String(cand?.uid || '').trim();\n"
            "        const candNick = String(cand?.nickName || '').trim();\n"
            "        if (candUid || candNick) onSeed(quickUin, candUid, candNick);\n"
            "        await prepPersist(quickUin);\n"
            "        onQuickO3();\n"
            "        const ql = await loginSvc.quickLoginWithUin(quickUin);\n"
            "        const errCode = Number(ql?.loginErrorInfo?.errCode ?? ql?.result ?? -1);\n"
            "        if (errCode === 0) {\n"
            "          const uid = String(ql?.loginErrorInfo?.uid || candUid || '').trim();\n"
            "          if (uid) onAuth(quickUin, uid, candNick);\n"
            "          return;\n"
            "        }\n"
            "      }\n"
            "    } catch (_) {}\n"
            "  }\n"
            "  if (targetUin && pwdMd5 && typeof loginSvc.passwordLogin === 'function') {\n"
            "    try {\n"
            "      await prepPersist(targetUin);\n"
            "      onPwdO3();\n"
            "      const pl = await loginSvc.passwordLogin({\n"
            "        uin: targetUin,\n"
            "        passwordMd5: pwdMd5,\n"
            "        step: 0,\n"
            "        proofWaterSig: new Uint8Array(0),\n"
            "        proofWaterRand: new Uint8Array(0),\n"
            "        proofWaterSid: new Uint8Array(0),\n"
            "        newDeviceLoginSig: new Uint8Array(0),\n"
            "        unusualDeviceCheckSig: new Uint8Array(0),\n"
            "        registerSucceedSig: '',\n"
            "      });\n"
            "      if (String(pl?.result ?? '-1') === '0') return;\n"
            "      if (!qrFallback) return;\n"
            "    } catch (_) { if (!qrFallback) return; }\n"
            "  }\n"
            "  if (wantQr && typeof loginSvc.getQRCodePicture === 'function') {\n"
            "    await loginSvc.getQRCodePicture();\n"
            "  }\n"
            "})";
    v8::Local<v8::Script> driveScript;
    if (v8::Script::Compile(ctx, V8Str(isolate, kDriveLoginSrc)).ToLocal(&driveScript)) {
        v8::Local<v8::Value>    driveFn;
        v8::Local<v8::Function> isConnCb;
        v8::Local<v8::Function> seedCb;
        v8::Local<v8::Function> authCb;
        v8::Local<v8::Function> quickO3Cb;
        v8::Local<v8::Function> pwdO3Cb;
        if (driveScript->Run(ctx).ToLocal(&driveFn) && driveFn->IsFunction() &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        info.GetReturnValue().Set(instance().isolate() == info.GetIsolate() &&
                                                  instance().mLoginConnected.load(std::memory_order_acquire));
                    })
                    .ToLocal(&isConnCb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        if (info.Length() < 3 || instance().isolate() != iso) {
                            return;
                        }
                        const auto c    = iso->GetCurrentContext();
                        const auto uin  = ToInt64(c, info[0]);
                        const auto uid  = ToUtf8(iso, info[1]);
                        const auto nick = ToUtf8(iso, info[2]);
                        if (uin > 0) {
                            NtStore::instance().setSelfAccount(uin, uid, nick, false);
                        }
                    })
                    .ToLocal(&seedCb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        if (info.Length() < 2 || instance().isolate() != iso) {
                            return;
                        }
                        const auto c    = iso->GetCurrentContext();
                        const auto uin  = ToInt64(c, info[0]);
                        const auto uid  = ToUtf8(iso, info[1]);
                        const auto nick = info.Length() >= 3 ? ToUtf8(iso, info[2]) : std::string{};
                        if (uin > 0 && !uid.empty()) {
                            instance().bootstrapHeadlessSession(iso, c, uin, uid, nick);
                        }
                    })
                    .ToLocal(&authCb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        if (instance().isolate() != iso || !iso->InContext()) {
                            return;
                        }
                        UiTelemetrySimulator::instance().reportQuickLoginClick(iso, iso->GetCurrentContext());
                    })
                    .ToLocal(&quickO3Cb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        if (instance().isolate() != iso || !iso->InContext()) {
                            return;
                        }
                        UiTelemetrySimulator::instance().reportPasswordLoginSequence(iso, iso->GetCurrentContext());
                    })
                    .ToLocal(&pwdO3Cb)) {
            v8::Local<v8::Value> dArgs[14] = {
                    loginSvc,
                    V8Str(isolate, qqVer),
                    V8Str(isolate, targetUin),
                    V8Str(isolate, pwdMd5),
                    v8::Boolean::New(isolate, allowQuick),
                    v8::Boolean::New(isolate, autoLogin),
                    v8::Boolean::New(isolate, qrFallback),
                    v8::Boolean::New(isolate, wantQr),
                    v8::Integer::NewFromUnsigned(isolate, delayMs),
                    isConnCb,
                    seedCb,
                    authCb,
                    quickO3Cb,
                    pwdO3Cb,
            };
            (void) driveFn.As<v8::Function>()->Call(ctx, ctx->Global(), 14, dArgs);
        }
    }
}

void NtSessionBridge::bootstrapHeadlessSession(v8::Isolate*                 isolate,
                                               const v8::Local<v8::Context> ctx,
                                               const std::int64_t           uin,
                                               const std::string&           uid,
                                               const std::string&           nick) {
    if (isolate == nullptr || ctx.IsEmpty() || mIsolate.load(std::memory_order_acquire) != isolate) {
        return;
    }
    const auto prevSelf     = NtStore::instance().getSelfAccount();
    const auto resolvedNick = !nick.empty() ? nick : prevSelf.uin == uin ? prevSelf.nickname : std::string{};
    NtStore::instance().setSelfAccount(uin, uid, resolvedNick, true);

    if (mSessionReady.load(std::memory_order_acquire) ||
        mSessionBootstrapping.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    if (!resolvedNick.empty()) {
        SessionDetail::BridgeLogger().info(
                "Account authenticated (uin={}, uid={}, nick=\"{}\"); initializing session.", uin, uid, resolvedNick);
    } else {
        SessionDetail::BridgeLogger().info("Account authenticated (uin={}, uid={}); initializing session.", uin, uid);
    }

    v8::Local<v8::Object> sessObj = session(isolate);
    const auto            exports = wrapperExports(isolate);
    if (sessObj.IsEmpty()) {
        const auto sessCls = GetProperty(ctx, exports, "NodeIQQNTWrapperSession");
        if (!sessCls->IsObject()) {
            return;
        }
        const auto ntSid = [&] {
            std::lock_guard lock(mMutex);
            return mNtSessionId;
        }();
        v8::Local<v8::Value> getArgs[1] = {V8Str(isolate, ntSid)};
        auto                 sessVal    = CallMethod(ctx, sessCls.As<v8::Object>(), "getNTWrapperSession", getArgs);
        if (!sessVal || !(*sessVal)->IsObject()) {
            return;
        }
        sessObj = sessVal->As<v8::Object>();
        if (!storeHandle(isolate, ctx, mSession, sessObj)) {
            return;
        }
    }

    const auto snapOpt = SessionDetail::ReadHeadlessSnapshot();
    const auto meta    = SessionDetail::ResolveHeadlessRuntimeMetadata(isolate, ctx, loginService(isolate), snapOpt);
    const auto& [dataDir, qqVer, appId, _qua, hostNm, osVer, osRel, _cpuName, guid] = meta;
    const auto      userData = (std::filesystem::path{dataDir} / "nt" / "accounts").string();
    const auto      dlPath   = (std::filesystem::path{dataDir} / "downloads").string();
    std::error_code ec;
    std::filesystem::create_directories(userData, ec);
    std::filesystem::create_directories(dlPath, ec);

#if defined(CloverNT_SYSTEM_MACOS)
    constexpr const char*  kNtDevType      = "Darwin";
    constexpr const char*  kNtVendorOsName = "darwin";
    constexpr std::int32_t kNtPlatformType = 4;
#elif defined(CloverNT_SYSTEM_LINUX)
    constexpr const char*  kNtDevType      = "Linux";
    constexpr const char*  kNtVendorOsName = "linux";
    constexpr std::int32_t kNtPlatformType = 5;
#else
    constexpr const char*  kNtDevType      = "Windows_NT";
    constexpr const char*  kNtVendorOsName = "win32";
    constexpr std::int32_t kNtPlatformType = 3;
#endif
    const auto deviceInfo = v8::Object::New(isolate);
    SetPropertyStr(ctx, deviceInfo, "guid", guid);
    SetPropertyStr(ctx, deviceInfo, "buildVer", qqVer);
    SetPropertyInt(ctx, deviceInfo, "localId", 2052);
    SetPropertyStr(ctx, deviceInfo, "devName", hostNm);
    SetPropertyStr(ctx, deviceInfo, "devType", kNtDevType);
    SetPropertyStr(ctx, deviceInfo, "vendorName", "");
    SetPropertyStr(ctx, deviceInfo, "osVer", osVer);
    SetPropertyStr(ctx, deviceInfo, "vendorOsName", kNtVendorOsName);
    SetPropertyBool(ctx, deviceInfo, "setMute", false);
    SetPropertyInt(ctx, deviceInfo, "vendorType", 0);

    const auto initCfg = v8::Object::New(isolate);
    SetPropertyStr(ctx, initCfg, "selfUin", std::to_string(uin));
    SetPropertyStr(ctx, initCfg, "selfUid", uid);
    SetPropertyStr(ctx, initCfg, "sysPath", "");
    SetPropertyStr(ctx, initCfg, "userPath", "");
    const auto desktopPathCfg = v8::Object::New(isolate);
    SetPropertyStr(ctx, desktopPathCfg, "account_path", userData);
    SetProperty(ctx, initCfg, "desktopPathConfig", desktopPathCfg);
    SetPropertyStr(ctx, initCfg, "clientVer", qqVer);
    SetPropertyStr(ctx, initCfg, "a2", "");
    SetPropertyStr(ctx, initCfg, "d2", "");
    SetPropertyStr(ctx, initCfg, "d2Key", "");
    SetPropertyStr(ctx, initCfg, "machineId", "");
    SetPropertyInt(ctx, initCfg, "platform", kNtPlatformType);
    SetPropertyStr(ctx, initCfg, "platVer", osRel);
    SetPropertyStr(ctx, initCfg, "appid", appId);
    const auto rdelivery = v8::Object::New(isolate);
    SetPropertyStr(ctx, rdelivery, "appKey", "");
    SetPropertyInt(ctx, rdelivery, "systemId", 0);
    SetPropertyStr(ctx, rdelivery, "appId", "");
    SetPropertyStr(ctx, rdelivery, "logicEnvironment", "");
    SetPropertyInt(ctx, rdelivery, "platform", kNtPlatformType);
    SetPropertyStr(ctx, rdelivery, "language", "");
    SetPropertyStr(ctx, rdelivery, "sdkVersion", "");
    SetPropertyStr(ctx, rdelivery, "userId", "");
    SetPropertyStr(ctx, rdelivery, "appVersion", "");
    SetPropertyStr(ctx, rdelivery, "osVersion", "");
    SetPropertyStr(ctx, rdelivery, "bundleId", "");
    SetPropertyStr(ctx, rdelivery, "serverUrl", "");
    const auto hitKeys = v8::Array::New(isolate, 1);
    (void) hitKeys->Set(ctx, 0, V8Str(isolate, ""));
    SetProperty(ctx, rdelivery, "fixedAfterHitKeys", hitKeys);
    SetProperty(ctx, initCfg, "rdeliveryConfig", rdelivery);
    SetPropertyStr(ctx, initCfg, "defaultFileDownloadPath", dlPath);
    SetProperty(ctx, initCfg, "deviceInfo", deviceInfo);
    SetPropertyStr(ctx, initCfg, "deviceConfig", R"({"appearance":{"isSplitViewMode":true},"msg":{}})");
    SetPropertyInt(ctx, initCfg, "deviceType", 3); // DeviceType.kCOMPUTER = 3
    SetPropertyBool(ctx, initCfg, "useNewVerBuddyData", false);

    static constexpr auto kDependsSrc =
            "(function(deviceInfo) {\n"
            "  const base = {\n"
            "    getGroupCode: () => '0',\n"
            "    getAppActiveStatus: (cb) => { cb?.onResult?.(1); return 1; },\n"
            "    getA2Ticket: (_u, cb) => { cb?.onResult?.(0, '', ''); },\n"
            "    getRegisterProxyOnlineReqParam: () => ({ deviceInfo, onLineBusinessInfo: { kikPc: 0, notifySwitch: 1, "
            "bindUinNotifySwitch: 1 } }),\n"
            "  };\n"
            "  return new Proxy(base, { get(t, p, r) { if (p in t || typeof p === 'symbol') return Reflect.get(t, p, "
            "r); return () => {}; } });\n"
            "})";
    v8::Local<v8::Value>  depends = CreateJsListenerProxy(isolate, ctx, v8::Object::New(isolate));
    v8::Local<v8::Script> depScript;
    if (v8::Script::Compile(ctx, V8Str(isolate, kDependsSrc)).ToLocal(&depScript)) {
        v8::Local<v8::Value> depFn;
        if (depScript->Run(ctx).ToLocal(&depFn) && depFn->IsFunction()) {
            v8::Local<v8::Value> dArgs[1] = {deviceInfo};
            (void) depFn.As<v8::Function>()->Call(ctx, ctx->Global(), 1, dArgs).ToLocal(&depends);
        }
    }

    const auto dispatcher = CreateJsListenerProxy(isolate, ctx, v8::Object::New(isolate));
    const auto sessHand   = v8::Object::New(isolate);

    const auto initCapObj = v8::Object::New(isolate);
    SetPropertyStr(ctx, initCapObj, "uid", uid);
    SetPropertyStr(ctx, initCapObj, "qqVer", qqVer);

    v8::Local<v8::Function> onSessionInitFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const iso = info.GetIsolate();
                    if (instance().isolate() != iso) {
                        return;
                    }
                    const auto  c = iso->GetCurrentContext();
                    std::string capturedUid;
                    std::string capturedVer;
                    if (!info.Data().IsEmpty() && info.Data()->IsObject()) {
                        const auto dataObj = info.Data().As<v8::Object>();
                        capturedUid        = ToUtf8(iso, GetProperty(c, dataObj, "uid"));
                        capturedVer        = ToUtf8(iso, GetProperty(c, dataObj, "qqVer"));
                    }
                    if (info.Length() >= 1) {
                        const auto code = info[0]->IsObject()
                                                  ? ToInt32(c, GetProperty(c, info[0].As<v8::Object>(), "result"), 0)
                                                  : ToInt32(c, info[0], 0);
                        if (code != 0) {
                            instance().mSessionBootstrapping.store(false, std::memory_order_release);
                            SessionDetail::BridgeLogger().error("Session initialization failed (status={})", code);
                            return;
                        }
                    }
                    if (const auto sess = instance().session(iso); !sess.IsEmpty()) {
                        instance().initializePostLoginFacilities(iso, c, sess, capturedUid, capturedVer);
                        instance().onSessionInitialized(iso, c, sess);
                    }
                },
                initCapObj)
                .ToLocal(&onSessionInitFn)) {
        SetProperty(ctx, sessHand, "onSessionInitComplete", onSessionInitFn);
    }

    v8::Local<v8::Value> initArgs[4] = {initCfg, depends, dispatcher, CreateJsListenerProxy(isolate, ctx, sessHand)};
    (void) CallMethod(ctx, sessObj, "init", initArgs);

    v8::Local<v8::Object> gpObj;
    v8::Local<v8::Object> startupObj;
    {
        std::lock_guard lock(mMutex);
        gpObj      = SessionDetail::AsV8Object(mSessionGpro, isolate);
        startupObj = SessionDetail::AsV8Object(mStartupSession, isolate);
    }
    if (!gpObj.IsEmpty()) {
        const auto gpCfg = v8::Object::New(isolate);
        SetPropertyStr(ctx, gpCfg, "selfUin", std::to_string(uin));
        SetPropertyStr(ctx, gpCfg, "selfUid", uid);
        SetPropertyStr(ctx, gpCfg, "gproDBName", "");
        SetPropertyStr(ctx, gpCfg, "clientVer", qqVer);
        SetPropertyStr(ctx, gpCfg, "a2", "");
        SetPropertyStr(ctx, gpCfg, "d2", "");
        SetPropertyStr(ctx, gpCfg, "d2Key", "");
        const auto              gpHandlers = v8::Object::New(isolate);
        v8::Local<v8::Function> onTinyIdFn;
        if (v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        if (instance().isolate() != iso) {
                            return;
                        }
                        if (info.Length() >= 1) {
                            if (const auto tinyId = ToUtf8(iso, info[0]); !tinyId.empty() && tinyId != "0") {
                                NtStore::instance().setGuildSelfTinyId(tinyId);
                            }
                        }
                    })
                    .ToLocal(&onTinyIdFn)) {
            SetProperty(ctx, gpHandlers, "onGetSelfTinyId", onTinyIdFn);
        }
        v8::Local<v8::Function> onGproCreateFn;
        if (v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        if (instance().isolate() != iso || !iso->InContext()) {
                            return;
                        }
                        const auto c = iso->GetCurrentContext();
                        if (const auto gp = instance().gproSession(iso); !gp.IsEmpty()) {
                            (void) CallMethod(c, gp, "start");
                        }
                    })
                    .ToLocal(&onGproCreateFn)) {
            SetProperty(ctx, gpHandlers, "onGProSessionCreate", onGproCreateFn);
        }
        v8::Local<v8::Value> gpArgs[3] = {
                gpCfg,
                depends,
                CreateJsListenerProxy(isolate, ctx, gpHandlers),
        };
        (void) CallMethod(ctx, gpObj, "init", gpArgs);
    }

    if (!startupObj.IsEmpty()) {
        (void) CallMethod(ctx, startupObj, "start");
    } else {
        initializePostLoginFacilities(isolate, ctx, sessObj, uid, qqVer);
        onSessionInitialized(isolate, ctx, sessObj);
    }
}

void NtSessionBridge::initializePostLoginFacilities(v8::Isolate*                 isolate,
                                                    const v8::Local<v8::Context> ctx,
                                                    v8::Local<v8::Object>        sessObj,
                                                    const std::string&           uid,
                                                    const std::string&           qqVer) {
    if (const auto eng = loadObject(isolate, mEngine); !eng.IsEmpty()) {
        (void) CallMethod(ctx, eng, "readyToShow");
    }

    UiTelemetrySimulator::instance().reportLoginClosed(isolate, ctx);
    disposeLoginAfterSessionReady(isolate, ctx);

    if (const auto nodeMisc = getService(isolate, ctx, "getNodeMiscService"); !nodeMisc.IsEmpty()) {
        std::string regVer = qqVer;
        std::ranges::replace(regVer, '-', '.');
        if (!regVer.empty()) {
            v8::Local<v8::Value> verArgs[1] = {V8Str(isolate, regVer)};
            (void) CallMethod(ctx, nodeMisc, "writeVersionToRegistry", verArgs);
        }

        std::string qimei36;
        if (auto qNew = CallMethod(ctx, nodeMisc, "getQimei36WithNewSdk"); qNew && (*qNew)->IsString()) {
            qimei36 = ToUtf8(isolate, *qNew);
        }
        if (qimei36.empty()) {
            if (auto qOld = CallMethod(ctx, nodeMisc, "getQimei36"); qOld && (*qOld)->IsString()) {
                qimei36 = ToUtf8(isolate, *qOld);
            }
        }
        if (!qimei36.empty()) {
            v8::Local<v8::Value> qArgs[1] = {V8Str(isolate, qimei36)};
            (void) CallMethod(ctx, sessObj, "setQimei36", qArgs);
            SessionDetail::BridgeLogger().debug("Session QIMEI36 bound (prefix={})",
                                                qimei36.substr(0, std::min<std::size_t>(8, qimei36.size())));
        }

        (void) CallMethod(ctx, nodeMisc, "mainWindowInitComplete");
    }

    (void) CallMethod(ctx, sessObj, "switchToFront");
    if (const auto msgSvc = getService(isolate, ctx, "getMsgService"); !msgSvc.IsEmpty()) {
        (void) CallMethod(ctx, msgSvc, "switchForeGround");
    }

    if (const auto ucSvc = getService(isolate, ctx, "getUnitedConfigService"); !ucSvc.IsEmpty()) {
        static constexpr std::string_view kSessionGroups[] = {
                "100243",
                "100836",
                "101053",
                "101342",
                "101585",
                "101644",
                "101725",
                "101850",
                "102059",
                "102776",
                "102829",
                "103190",
                "105490",
        };
        const auto arr = v8::Array::New(isolate, std::size(kSessionGroups));
        for (std::size_t i = 0; i < std::size(kSessionGroups); ++i) {
            (void) arr->Set(ctx, static_cast<std::uint32_t>(i), V8Str(isolate, kSessionGroups[i]));
        }
        v8::Local<v8::Value> ugArgs[1] = {arr};
        (void) CallMethod(ctx, ucSvc, "registerUnitedConfigPushGroupList", ugArgs);
    }

    if (const auto setSvc = getService(isolate, ctx, "getSettingService"); !setSvc.IsEmpty()) {
        const auto           emptyArr   = v8::Array::New(isolate, 0);
        v8::Local<v8::Value> numArgs[1] = {emptyArr};
        (void) CallMethod(ctx, setSvc, "getSettingForNum", numArgs);

        const auto strKeys = v8::Array::New(isolate, 4);
        for (int i = 0; i < 4; ++i) {
            (void) strKeys->Set(ctx, static_cast<std::uint32_t>(i), v8::Integer::New(isolate, i + 1));
        }
        v8::Local<v8::Value> strArgs[1] = {strKeys};
        (void) CallMethod(ctx, setSvc, "getSettingForStr", strArgs);
    }

    if (!uid.empty()) {
        if (const auto profSvc = getService(isolate, ctx, "getProfileService"); !profSvc.IsEmpty()) {
            const auto uidArr = v8::Array::New(isolate, 1);
            (void) uidArr->Set(ctx, 0, V8Str(isolate, uid));
            v8::Local<v8::Value> baseArgs[2] = {V8Str(isolate, "clover_facilities"), uidArr};
            if (auto baseMap = CallMethod(ctx, profSvc, "getCoreAndBaseInfo", baseArgs);
                baseMap && (*baseMap)->IsMap()) {
                v8::Local<v8::Value> selfEntry;
                if (baseMap->As<v8::Map>()->Get(ctx, V8Str(isolate, uid)).ToLocal(&selfEntry) &&
                    selfEntry->IsObject()) {
                    if (const auto coreObj = GetProperty(ctx, selfEntry.As<v8::Object>(), "coreInfo");
                        !coreObj.IsEmpty() && coreObj->IsObject()) {
                        if (const auto selfNick = ToUtf8(isolate, GetProperty(ctx, coreObj.As<v8::Object>(), "nick"));
                            !selfNick.empty()) {
                            const auto curSelf = NtStore::instance().getSelfAccount();
                            NtStore::instance().setSelfAccount(curSelf.uin, curSelf.uid, selfNick, true);
                        }
                    }
                }
            }
            (void) CallMethod(ctx, profSvc, "getSelfStatus");
            v8::Local<v8::Value> pollArgs[1] = {v8::Boolean::New(isolate, true)};
            (void) CallMethod(ctx, profSvc, "startStatusPolling", pollArgs);
        }
        if (const auto avSvc = getService(isolate, ctx, "getAvatarService"); !avSvc.IsEmpty()) {
            v8::Local<v8::Value> avArgs[2] = {V8Str(isolate, uid), v8::Integer::New(isolate, 0)};
            (void) CallMethod(ctx, avSvc, "getAvatarPath", avArgs);
        }
    }

    if (const auto buddySvc = getService(isolate, ctx, "getBuddyService"); !buddySvc.IsEmpty()) {
        v8::Local<v8::Value> bArgs[3] = {
                V8Str(isolate, "clover_facilities"),
                v8::Boolean::New(isolate, false),
                v8::Integer::New(isolate, 0),
        };
        (void) CallMethod(ctx, buddySvc, "getBuddyListV2", bArgs);
    }
    if (const auto grpSvc = getService(isolate, ctx, "getGroupService"); !grpSvc.IsEmpty()) {
        v8::Local<v8::Value> gArgs[1] = {v8::Boolean::New(isolate, true)};
        (void) CallMethod(ctx, grpSvc, "getGroupList", gArgs);
    }
    if (const auto recSvc = getService(isolate, ctx, "getRecentContactService"); !recSvc.IsEmpty()) {
        v8::Local<v8::Value> rArgs[1] = {v8::Integer::New(isolate, 20)};
        (void) CallMethod(ctx, recSvc, "getRecentContactListSnapShot", rArgs);
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    if (const auto utilObj = wrapperUtil(isolate, ctx); !utilObj.IsEmpty()) {
        v8::Local<v8::Value> wsArgs[1] = {
                v8::Integer::NewFromUnsigned(isolate, static_cast<std::uint32_t>(::GetCurrentProcessId()))};
        (void) CallMethod(ctx, utilObj, "emptyWorkingSet", wsArgs);
    }
#endif
}

void NtSessionBridge::disposeLoginHandles(v8::Isolate*                 isolate,
                                          const v8::Local<v8::Context> ctx,
                                          const Alka::Value&           loginSvcHandle,
                                          const Alka::Value&           listenerHandle) noexcept {
    if (isolate == nullptr || ctx.IsEmpty()) {
        return;
    }
    const auto loginSvc = SessionDetail::AsV8Object(loginSvcHandle, isolate);
    if (!loginSvc.IsEmpty()) {
        if (const auto listener = listenerHandle.local(isolate);
            !listener.IsEmpty() && !listener->IsUndefined() && !listener->IsNull()) {
            v8::Local<v8::Value> rmArgs[1] = {listener};
            (void) CallMethod(ctx, loginSvc, "removeKernelLoginListener", rmArgs);
        }
        (void) CallMethod(ctx, loginSvc, "destroy");
    }
}

void NtSessionBridge::disposeLoginAfterSessionReady(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) noexcept {
    Alka::Value loginSvcHandle;
    Alka::Value listenerHandle;
    {
        std::lock_guard lock(mMutex);
        loginSvcHandle = std::exchange(mLoginService, {});
        listenerHandle = std::exchange(mLoginListener, {});
    }
    disposeLoginHandles(isolate, ctx, loginSvcHandle, listenerHandle);
}

} // namespace CloverNT::Core::Nt
