#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/Core/Modules/PluginRuntime/Bridge/Electron.hpp>
#endif
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ModuleResolver.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace CloverNT::Core::Modules::bridge {
namespace {

    struct ObserverHolder {
        std::mutex                            mutex;
        ModuleResolver::WrapperLoadedCallback callback;
    };

    auto observerHolder() -> ObserverHolder& {
        static auto* const sHolder = new ObserverHolder{};
        return *sHolder;
    }

    [[nodiscard]] bool isWrapperSpecifier(const std::string_view spec) noexcept {
        if (spec == "wrapper.node") {
            return true;
        }
        return spec.ends_with("/wrapper.node") || spec.ends_with("\\wrapper.node");
    }

    void notifyWrapperObserver(v8::Isolate*                 isolate,
                               const v8::Local<v8::Context> context,
                               const v8::Local<v8::Object>  exportsObj) {
        ModuleResolver::WrapperLoadedCallback cb;
        {
            auto&           holder = observerHolder();
            std::lock_guard lock(holder.mutex);
            cb = holder.callback;
        }
        if (cb) {
            cb(isolate, context, exportsObj);
        }
    }

    [[nodiscard]] bool isVirtualCloverSpecifier(const std::string_view spec) noexcept {
        return spec == "@clovernt/sdk" || spec.starts_with("@clovernt/sdk/") || spec.starts_with("clover:");
    }

    void noopCallback(const v8::FunctionCallbackInfo<v8::Value>&) {}

    void noopReturnResolvedPromise(const v8::FunctionCallbackInfo<v8::Value>& args) {
        v8::Isolate* const               isolate = args.GetIsolate();
        const auto                       context = isolate->GetCurrentContext();
        v8::Local<v8::Promise::Resolver> resolver;
        if (v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
            (void) resolver->Resolve(context, v8::Undefined(isolate));
            args.GetReturnValue().Set(resolver->GetPromise());
        }
    }

    void noopReturnUnsubscribe(const v8::FunctionCallbackInfo<v8::Value>& args) {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        args.GetReturnValue().Set(makeFn(context, &noopCallback, v8::Undefined(isolate)));
    }

    void noopReturnFalse(const v8::FunctionCallbackInfo<v8::Value>& args) {
        args.GetReturnValue().Set(false);
    }

    void definePluginPassThrough(const v8::FunctionCallbackInfo<v8::Value>& args) {
        if (args.Length() > 0) {
            args.GetReturnValue().Set(args[0]);
        }
    }

    auto resolveDiskSdkEntry(const JsRuntime::State& state, const std::string_view subpath) -> std::filesystem::path {
        std::filesystem::path coreDir;
        {
            std::lock_guard lock(state.mMutex);
            coreDir = state.mCoreDir;
        }
        if (coreDir.empty()) {
            return {};
        }
        const std::filesystem::path candidates[] = {
                coreDir / "framework" / "sdk" / "sdk" / subpath,
                coreDir / "framework" / "sdk" / subpath,
                coreDir / "framework" / "dist" / "sdk" / "sdk" / subpath,
                coreDir / "framework" / "dist" / "sdk" / subpath,
                coreDir.parent_path() / "framework" / "dist" / "sdk" / "sdk" / subpath,
                coreDir.parent_path() / "framework" / "dist" / "sdk" / subpath,
                coreDir.parent_path().parent_path() / "framework" / "dist" / "sdk" / "sdk" / subpath,
                coreDir.parent_path().parent_path() / "framework" / "dist" / "sdk" / subpath,
        };
        std::error_code ec;
        for (const auto& candidate: candidates) {
            if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
                return candidate;
            }
        }
        return {};
    }

    auto synthesizeBuiltinSdk(JsRuntime::State&            state,
                              v8::Isolate*                 isolate,
                              const v8::Local<v8::Context> context,
                              const std::string_view       spec) -> v8::Local<v8::Value> {
        const auto cloverGlobal = getProp(context, context->Global(), "clovernt");
        const auto cloverObj = !cloverGlobal.IsEmpty() && cloverGlobal->IsObject() ? cloverGlobal.As<v8::Object>()
                                                                                   : Clovernt::create(state, context);

        if (spec == "clover:core" || spec == "@clovernt/sdk/runtime") {
            const auto out = v8::Object::New(isolate);
            setProp(context, out, "clovernt", cloverObj);
            setProp(context, out, "cloverntRenderer", v8::Object::New(isolate));
            setProp(context, out, "default", cloverObj);
            return out;
        }
        if (spec == "clover:events") {
            return getProp(context, cloverObj, "events");
        }
        if (spec == "clover:bridge") {
            return getProp(context, cloverObj, "bridge");
        }
        if (spec == "clover:packet") {
            return getProp(context, cloverObj, "packet");
        }
        if (spec == "clover:nt") {
            const auto ntVal = getProp(context, cloverObj, "nt");
            return !ntVal.IsEmpty() ? ntVal : v8::Undefined(isolate).As<v8::Value>();
        }
        if (spec == "clover:storage") {
            const auto out = v8::Object::New(isolate);
            setProp(context, out, "storage", getProp(context, cloverObj, "storage"));
            setProp(context, out, "config", getProp(context, cloverObj, "config"));
            return out;
        }

        const auto priorities = v8::Object::New(isolate);
        setProp(context, priorities, "Monitor", v8::Integer::New(isolate, -128));
        setProp(context, priorities, "Lowest", v8::Integer::New(isolate, 0));
        setProp(context, priorities, "Low", v8::Integer::New(isolate, 1));
        setProp(context, priorities, "Normal", v8::Integer::New(isolate, 2));
        setProp(context, priorities, "High", v8::Integer::New(isolate, 3));
        setProp(context, priorities, "Highest", v8::Integer::New(isolate, 4));
        (void) priorities->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen);

        if (spec == "@clovernt/sdk/events") {
            const auto out = v8::Object::New(isolate);
            setProp(context, out, "EventPriority", priorities);
            return out;
        }

        const auto definePluginFn = makeFn(context, &definePluginPassThrough, v8::Undefined(isolate));
        if (spec == "@clovernt/sdk/plugin") {
            const auto out = v8::Object::New(isolate);
            setProp(context, out, "definePlugin", definePluginFn);
            return out;
        }

        const auto regSettingsFn   = makeFn(context, &noopReturnUnsubscribe, v8::Undefined(isolate));
        const auto unregSettingsFn = makeFn(context, &noopReturnFalse, v8::Undefined(isolate));
        const auto openSettingsFn  = makeFn(context, &noopReturnFalse, v8::Undefined(isolate));
        if (spec == "@clovernt/sdk/settings") {
            const auto out = v8::Object::New(isolate);
            setProp(context, out, "registerSettingsPage", regSettingsFn);
            setProp(context, out, "unregisterSettingsPage", unregSettingsFn);
            setProp(context, out, "openCloverSettings", openSettingsFn);
            return out;
        }

        if (spec == "@clovernt/sdk/nt") {
            const auto out = v8::Object::New(isolate);
            if (const auto ntVal = getProp(context, cloverObj, "nt"); !ntVal.IsEmpty()) {
                setProp(context, out, "nt", ntVal);
            }
            return out;
        }

        static constexpr auto kBuiltinMsgSdkSrc =
                "(function() {\n"
                "  const ChatType = Object.freeze({ Private: 1, Group: 2, Temp: 100 });\n"
                "  const Peers = Object.freeze({\n"
                "    private: (peerUid) => ({ chatType: 1, peerUid: String(peerUid), guildId: undefined }),\n"
                "    group: (groupId) => ({ chatType: 2, peerUid: String(groupId), guildId: undefined }),\n"
                "    temp: (peerUid, guildId) => ({ chatType: 100, peerUid: String(peerUid), guildId }),\n"
                "  });\n"
                "  const norm = (x) => typeof x === 'string' ? [{ type: 'text', text: x }] : Array.isArray(x) ? [...x] "
                ": (x && typeof x.build === 'function') ? x.build() : [x];\n"
                "  const seg = Object.freeze({\n"
                "    text: (text) => ({ type: 'text', text: String(text) }),\n"
                "    at: (uin, name, uid) => ({ type: 'at', uin: BigInt(uin), name, uid }),\n"
                "    atAll: () => ({ type: 'atAll', text: '@全体成员' }),\n"
                "    face: (id, opt) => ({ type: 'face', id: String(id), name: opt?.name, subType: opt?.isLarge ? 1 : "
                "undefined }),\n"
                "    marketFace: (emojiId, pkgId, key, summary) => ({ type: 'marketFace', id: emojiId, width: pkgId, "
                "md5: key, summary }),\n"
                "    reply: (id, msgSeq) => ({ type: 'reply', id: String(id), size: msgSeq !== undefined ? "
                "BigInt(msgSeq) : undefined }),\n"
                "    image: (file, opt) => ({ type: 'image', file, summary: opt?.summary, subType: opt?.subType, url: "
                "opt?.url, md5: opt?.md5 }),\n"
                "    record: (file, duration) => ({ type: 'record', file, duration }),\n"
                "    video: (file, opt) => ({ type: 'video', file, duration: opt?.duration, extra: opt?.thumb ? { "
                "thumb: opt.thumb } : undefined }),\n"
                "    file: (file, name) => ({ type: 'file', file, name }),\n"
                "    json: (data) => ({ type: 'json', text: typeof data === 'string' ? data : JSON.stringify(data) "
                "}),\n"
                "    xml: (data, serviceId = 60) => ({ type: 'xml', text: data, subType: serviceId }),\n"
                "    markdown: (content) => ({ type: 'markdown', text: content }),\n"
                "    dice: (value) => ({ type: 'dice', id: value !== undefined ? String(value) : undefined, duration: "
                "value }),\n"
                "    rps: (value) => ({ type: 'rps', id: value !== undefined ? String(value) : undefined, duration: "
                "value }),\n"
                "    poke: (pokeType = 1, pokeId = 0, strength = 0) => ({ type: 'poke', width: pokeType, height: "
                "pokeId, duration: strength }),\n"
                "    location: (lat, lon, title, address) => ({ type: 'location', name: title, summary: address, "
                "extra: { lat: String(lat), lon: String(lon) } }),\n"
                "    contact: (contactType, id, title) => ({ type: 'contact', uin: BigInt(id), name: title, extra: { "
                "contactType } }),\n"
                "  });\n"
                "  class MessageBuilder {\n"
                "    constructor() { this._s = []; }\n"
                "    get length() { return this._s.length; }\n"
                "    get segments() { return this._s; }\n"
                "    add(x) { this._s.push(...norm(x)); return this; }\n"
                "    text(t) { return this.add(seg.text(t)); }\n"
                "    at(u, n, id) { return this.add(seg.at(u, n, id)); }\n"
                "    atAll() { return this.add(seg.atAll()); }\n"
                "    face(id, opt) { return this.add(seg.face(id, opt)); }\n"
                "    reply(id, seq) { return this.add(seg.reply(id, seq)); }\n"
                "    image(f, opt) { return this.add(seg.image(f, opt)); }\n"
                "    record(f, d) { return this.add(seg.record(f, d)); }\n"
                "    video(f, opt) { return this.add(seg.video(f, opt)); }\n"
                "    file(f, n) { return this.add(seg.file(f, n)); }\n"
                "    json(d) { return this.add(seg.json(d)); }\n"
                "    xml(d, s) { return this.add(seg.xml(d, s)); }\n"
                "    markdown(c) { return this.add(seg.markdown(c)); }\n"
                "    dice(v) { return this.add(seg.dice(v)); }\n"
                "    rps(v) { return this.add(seg.rps(v)); }\n"
                "    poke(t, id, s) { return this.add(seg.poke(t, id, s)); }\n"
                "    clear() { this._s.length = 0; return this; }\n"
                "    build() { return [...this._s]; }\n"
                "  }\n"
                "  return { ChatType, Peers, seg, MessageBuilder };\n"
                "})()";

        v8::Local<v8::Value> msgHelpersVal = getProp(context, cloverObj, "msg");
        if (msgHelpersVal.IsEmpty() || !msgHelpersVal->IsObject()) {
            v8::Local<v8::Script> msgScript;
            if (v8::Script::Compile(context, v8Str(isolate, kBuiltinMsgSdkSrc)).ToLocal(&msgScript)) {
                (void) msgScript->Run(context).ToLocal(&msgHelpersVal);
            }
        }
        if (spec == "@clovernt/sdk/msg") {
            return !msgHelpersVal.IsEmpty() && msgHelpersVal->IsObject() ? msgHelpersVal
                                                                         : v8::Object::New(isolate).As<v8::Value>();
        }

        const auto sdk = v8::Object::New(isolate);
        setProp(context, sdk, "clovernt", cloverObj);
        setProp(context, sdk, "cloverntRenderer", v8::Object::New(isolate));
        setProp(context, sdk, "definePlugin", definePluginFn);
        setProp(context, sdk, "EventPriority", priorities);
        setProp(context, sdk, "registerSettingsPage", regSettingsFn);
        setProp(context, sdk, "unregisterSettingsPage", unregSettingsFn);
        setProp(context, sdk, "openCloverSettings", openSettingsFn);
        if (const auto ntVal = getProp(context, cloverObj, "nt"); !ntVal.IsEmpty()) {
            setProp(context, sdk, "nt", ntVal);
        }
        if (!msgHelpersVal.IsEmpty() && msgHelpersVal->IsObject()) {
            const auto msgObj = msgHelpersVal.As<v8::Object>();
            for (const auto& k: objectOwnKeys(context, msgObj)) {
                setProp(context, sdk, k.c_str(), getProp(context, msgObj, k.c_str()));
            }
        }
        return sdk;
    }

    void installEsmHooksIfAvailable(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> context,
                                    const v8::Local<v8::Object>  moduleBuiltin) {
        const auto regHooksVal = getProp(context, moduleBuiltin, "registerHooks");
        if (regHooksVal.IsEmpty() || !regHooksVal->IsFunction()) {
            return;
        }
        const bool headless     = Host::isHeadless();
        const auto scriptSource = std::string(
                "(function(Module, isHeadless) {\n"
                "  const VIRTUAL_PREFIX = 'clover-virtual:///';\n"
                "  const IDENT_RE = /^[A-Za-z_$][0-9A-Za-z_$]*$/;\n"
                "  const RESERVED = new "
                "Set(['default','break','case','catch','class','const','continue','debugger','delete','do','else','"
                "enum','export','extends','false','finally','for','function','if','import','in','instanceof','new','"
                "null','return','super','switch','this','throw','true','try','typeof','var','void','while','with','"
                "yield','let','static','implements','interface','package','private','protected','public','await']);\n"
                "  function isVirtual(s) {\n"
                "    if (typeof s !== 'string') return false;\n"
                "    if (s === '@clovernt/sdk' || s.startsWith('@clovernt/sdk/') || s.startsWith('clover:')) return "
                "true;\n"
                "    if (isHeadless && s === 'electron') return true;\n"
                "    return false;\n"
                "  }\n"
                "  Module.registerHooks({\n"
                "    resolve(specifier, ctx, nextResolve) {\n"
                "      if (isVirtual(specifier)) {\n"
                "        return { url: VIRTUAL_PREFIX + encodeURIComponent(specifier), shortCircuit: true };\n"
                "      }\n"
                "      return nextResolve(specifier, ctx);\n"
                "    },\n"
                "    load(url, ctx, nextLoad) {\n"
                "      if (typeof url === 'string' && url.startsWith(VIRTUAL_PREFIX)) {\n"
                "        const spec = decodeURIComponent(url.slice(VIRTUAL_PREFIX.length));\n"
                "        const mod = Module._load(spec, null, false);\n"
                "        const keys = (mod && (typeof mod === 'object' || typeof mod === 'function'))\n"
                "          ? Object.keys(mod).filter((k) => IDENT_RE.test(k) && !RESERVED.has(k))\n"
                "          : [];\n"
                "        const lines = [\n"
                "          'import Module from \"node:module\";',\n"
                "          'const _m = Module._load(' + JSON.stringify(spec) + ', null, false);',\n"
                "          'const _d = (_m && typeof _m === \"object\" && \"default\" in _m) ? _m.default : _m;',\n"
                "          'export default _d;',\n"
                "          ...keys.map((k) => 'export const ' + k + ' = _m[' + JSON.stringify(k) + '];'),\n"
                "        ];\n"
                "        return {\n"
                "          format: 'module',\n"
                "          source: lines.join('\\n'),\n"
                "          shortCircuit: true,\n"
                "        };\n"
                "      }\n"
                "      return nextLoad(url, ctx);\n"
                "    },\n"
                "  });\n"
                "})");

        const v8::TryCatch    tryCatch(isolate);
        v8::Local<v8::Script> compiled;
        if (!v8::Script::Compile(context, v8Str(isolate, scriptSource)).ToLocal(&compiled)) {
            return;
        }
        v8::Local<v8::Value> fnVal;
        if (!compiled->Run(context).ToLocal(&fnVal) || !fnVal->IsFunction()) {
            return;
        }
        v8::Local<v8::Value> argv[2] = {moduleBuiltin, v8::Boolean::New(isolate, headless)};
        (void) fnVal.As<v8::Function>()->Call(context, context->Global(), 2, argv);
    }

} // namespace

void ModuleResolver::setWrapperObserver(WrapperLoadedCallback observer) {
    auto&           holder = observerHolder();
    std::lock_guard lock(holder.mutex);
    holder.callback = std::move(observer);
}

auto ModuleResolver::buildHeadlessElectronStub(v8::Isolate* isolate, const v8::Local<v8::Context> context)
        -> v8::Local<v8::Object> {
    const auto undef  = v8::Undefined(isolate);
    const auto noopFn = makeFn(context, &noopCallback, undef);

    const auto app = v8::Object::New(isolate);
    setProp(context, app, "on", noopFn);
    setProp(context, app, "once", noopFn);
    setProp(context, app, "removeListener", noopFn);
    setProp(context, app, "off", noopFn);
    setProp(context, app, "quit", noopFn);
    setProp(context, app, "isReady", makeFn(context, &noopReturnFalse, undef));
    setProp(context, app, "whenReady", makeFn(context, &noopReturnResolvedPromise, undef));
    setProp(context, app, "getVersion", v8Str(isolate, std::string{CloverQQVersion()}));
    setProp(context,
            app,
            "getPath",
            makeFn(
                    context,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& a) {
                        a.GetReturnValue().Set(v8Str(a.GetIsolate(), Host::dataDirectory().string()));
                    },
                    undef));

    const auto ipcMain = v8::Object::New(isolate);
    setProp(context, ipcMain, "on", noopFn);
    setProp(context, ipcMain, "once", noopFn);
    setProp(context, ipcMain, "handle", noopFn);
    setProp(context, ipcMain, "removeListener", noopFn);
    setProp(context, ipcMain, "removeHandler", noopFn);

    const auto webRequest = v8::Object::New(isolate);
    setProp(context, webRequest, "onHeadersReceived", noopFn);
    setProp(context, webRequest, "onBeforeRequest", noopFn);
    setProp(context, webRequest, "onBeforeSendHeaders", noopFn);

    const auto defaultSession = v8::Object::New(isolate);
    setProp(context, defaultSession, "webRequest", webRequest);
    setProp(context, defaultSession, "registerPreloadScript", noopFn);
    setProp(context, defaultSession, "unregisterPreloadScript", noopFn);

    const auto session = v8::Object::New(isolate);
    setProp(context, session, "defaultSession", defaultSession);

    const auto webContents = v8::Object::New(isolate);
    setProp(context,
            webContents,
            "getAllWebContents",
            makeFn(
                    context,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& a) {
                        a.GetReturnValue().Set(v8::Array::New(a.GetIsolate(), 0));
                    },
                    undef));

    const auto electron = v8::Object::New(isolate);
    setProp(context, electron, "app", app);
    setProp(context, electron, "ipcMain", ipcMain);
    setProp(context, electron, "session", session);
    setProp(context, electron, "webContents", webContents);
    setProp(context, electron, "shell", v8::Object::New(isolate));
    setProp(context, electron, "dialog", v8::Object::New(isolate));
    setProp(context, electron, "clipboard", v8::Object::New(isolate));
    setProp(context, electron, "nativeImage", v8::Object::New(isolate));
    return electron;
}

void ModuleResolver::install(JsRuntime::State& state) {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return;
    }
    if (!Host::isHeadless()) {
        NtEngine::NtSessionBridge::instance().installDesktopObserver();
    }
    v8::HandleScope    handleScope(isolate);
    const auto         context = state.mContext.Get(isolate);
    v8::Context::Scope contextScope(context);

    v8::Local<v8::Object> moduleObj;
    if (!state.mModuleBuiltin.IsEmpty()) {
        moduleObj = state.mModuleBuiltin.Get(isolate);
    } else {
        if (!state.mRequire.IsEmpty()) {
            v8::Local<v8::Value> moduleArgs[] = {v8::String::NewFromUtf8Literal(isolate, "module")};
            v8::Local<v8::Value> moduleValue;
            if (state.mRequire.Get(isolate)->Call(context, context->Global(), 1, moduleArgs).ToLocal(&moduleValue) &&
                moduleValue->IsObject()) {
                moduleObj = moduleValue.As<v8::Object>();
            }
        }
        if (moduleObj.IsEmpty()) {
            if (const auto procVal = getProp(context, context->Global(), "process");
                !procVal.IsEmpty() && procVal->IsObject()) {
                if (const auto getBuiltin = getProp(context, procVal.As<v8::Object>(), "getBuiltinModule");
                    !getBuiltin.IsEmpty() && getBuiltin->IsFunction()) {
                    v8::Local<v8::Value> modArg = v8::String::NewFromUtf8Literal(isolate, "module");
                    v8::Local<v8::Value> modVal;
                    if (getBuiltin.As<v8::Function>()->Call(context, procVal, 1, &modArg).ToLocal(&modVal) &&
                        modVal->IsObject()) {
                        moduleObj = modVal.As<v8::Object>();
                    }
                }
            }
        }
    }

    if (moduleObj.IsEmpty()) {
        JsRuntime::State::logger().error("ModuleResolver::install: could not resolve 'module' builtin");
        return;
    }
    state.mModuleBuiltin.Reset(isolate, moduleObj);

    if (const auto cacheVal = getProp(context, moduleObj, "_cache"); !cacheVal.IsEmpty() && cacheVal->IsObject()) {
        state.mModuleCache.Reset(isolate, cacheVal.As<v8::Object>());
    }

    if (Host::isHeadless() && state.mElectron.IsEmpty()) {
        state.mElectron.Reset(isolate, buildHeadlessElectronStub(isolate, context));
    }

    const auto loadVal = getProp(context, moduleObj, "_load");
    if (loadVal.IsEmpty() || !loadVal->IsFunction()) {
        JsRuntime::State::logger().error("ModuleResolver::install: Module._load unavailable");
        return;
    }
    const auto originalLoad = loadVal.As<v8::Function>();
    state.mOriginalModuleLoad.Reset(isolate, originalLoad);

    const auto hookData = v8::Array::New(isolate, 3);
    (void) hookData->Set(context, 0, v8::External::New(isolate, state.selfCell()));
    (void) hookData->Set(context, 1, originalLoad);
    (void) hookData->Set(context, 2, moduleObj);

    const auto patched = makeFn(context, &ModuleResolver::onModuleLoad, hookData);
    state.mPatchedModuleLoad.Reset(isolate, patched);
    state.mModuleLoadPatched = true;
    (void) moduleObj->Set(context, v8Str(isolate, "_load"), patched);

    if (const auto procVal = getProp(context, context->Global(), "process");
        !procVal.IsEmpty() && procVal->IsObject()) {
        const auto procObj = procVal.As<v8::Object>();
        if (const auto dlopenVal = getProp(context, procObj, "dlopen");
            !dlopenVal.IsEmpty() && dlopenVal->IsFunction()) {
            const auto origDlopen = dlopenVal.As<v8::Function>();
            state.mProcessObj.Reset(isolate, procObj);
            state.mOriginalProcessDlopen.Reset(isolate, origDlopen);

            const auto dlopenData = v8::Array::New(isolate, 2);
            (void) dlopenData->Set(context, 0, v8::External::New(isolate, state.selfCell()));
            (void) dlopenData->Set(context, 1, origDlopen);

            const auto patchedDlopen = makeFn(context, &ModuleResolver::onProcessDlopen, dlopenData);
            state.mPatchedProcessDlopen.Reset(isolate, patchedDlopen);
            state.mProcessDlopenPatched = true;
            (void) procObj->Set(context, v8Str(isolate, "dlopen"), patchedDlopen);
        }
    }

    installEsmHooksIfAvailable(isolate, context, moduleObj);
    NtEngine::NtSessionBridge::instance().installDesktopObserver();
}

void ModuleResolver::onModuleLoad(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        if (!args.Data()->IsArray()) {
            return;
        }
        const auto           hookData = args.Data().As<v8::Array>();
        v8::Local<v8::Value> cellVal;
        v8::Local<v8::Value> origVal;
        v8::Local<v8::Value> modVal;
        if (!hookData->Get(context, 0).ToLocal(&cellVal) || !hookData->Get(context, 1).ToLocal(&origVal) ||
            !hookData->Get(context, 2).ToLocal(&modVal) || !origVal->IsFunction() || !modVal->IsObject()) {
            return;
        }

        const auto* cell     = cellVal->IsExternal()
                                       ? static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value())
                                       : nullptr;
        auto*       self     = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        const auto  original = origVal.As<v8::Function>();
        const auto  moduleBuiltin = modVal.As<v8::Object>();

        const std::string request =
                (args.Length() >= 1 && args[0]->IsString()) ? toUtf8(isolate, args[0]) : std::string{};

        if (self != nullptr && !request.empty()) {
            if (Host::isHeadless() && request == "electron") {
                if (self->mElectron.IsEmpty()) {
                    self->mElectron.Reset(isolate, buildHeadlessElectronStub(isolate, context));
                }
                args.GetReturnValue().Set(self->mElectron.Get(isolate));
                return;
            }

            if (isVirtualCloverSpecifier(request)) {
                if (request == "@clovernt/sdk" || request.starts_with("@clovernt/sdk/")) {
                    const std::string subFile =
                            (request == "@clovernt/sdk")
                                    ? "index.js"
                                    : (request.substr(std::string_view{"@clovernt/sdk/"}.size()) + ".js");
                    if (const auto diskEntry = resolveDiskSdkEntry(*self, subFile); !diskEntry.empty()) {
                        const v8::TryCatch   tryCatch(isolate);
                        v8::Local<v8::Value> diskArgv[1] = {v8Str(isolate, diskEntry.string())};
                        v8::Local<v8::Value> diskExported;
                        if (original->Call(context, moduleBuiltin, 1, diskArgv).ToLocal(&diskExported) &&
                            diskExported->IsObject()) {
                            const auto merged = v8::Object::New(isolate);
                            const auto synth  = synthesizeBuiltinSdk(*self, isolate, context, request);
                            if (synth->IsObject()) {
                                const auto synthObj = synth.As<v8::Object>();
                                for (const auto& k: objectOwnKeys(context, synthObj)) {
                                    setProp(context, merged, k.c_str(), getProp(context, synthObj, k.c_str()));
                                }
                            }
                            const auto diskObj = diskExported.As<v8::Object>();
                            for (const auto& k: objectOwnKeys(context, diskObj)) {
                                setProp(context, merged, k.c_str(), getProp(context, diskObj, k.c_str()));
                            }
                            if (Host::isHeadless() &&
                                (request == "@clovernt/sdk" || request == "@clovernt/sdk/settings")) {
                                const auto synthObj = synth.As<v8::Object>();
                                setProp(context,
                                        merged,
                                        "registerSettingsPage",
                                        getProp(context, synthObj, "registerSettingsPage"));
                                setProp(context,
                                        merged,
                                        "unregisterSettingsPage",
                                        getProp(context, synthObj, "unregisterSettingsPage"));
                                setProp(context,
                                        merged,
                                        "openCloverSettings",
                                        getProp(context, synthObj, "openCloverSettings"));
                            }
                            args.GetReturnValue().Set(merged);
                            return;
                        }
                    }
                }
                args.GetReturnValue().Set(synthesizeBuiltinSdk(*self, isolate, context, request));
                return;
            }
        }

        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(static_cast<std::size_t>(args.Length()));
        for (int i = 0; i < args.Length(); ++i) {
            argv.push_back(args[i]);
        }

        v8::Local<v8::Value> exported;
        if (!original->Call(context, moduleBuiltin, static_cast<int>(argv.size()), argv.empty() ? nullptr : argv.data())
                     .ToLocal(&exported)) {
            return;
        }
        args.GetReturnValue().Set(exported);

        if (self == nullptr || request.empty() || exported.IsEmpty() || !exported->IsObject()) {
            return;
        }

#if !defined(CloverNT_HEADLESS_MODE)
        if (!self->mElectronReady && request == "electron") {
            const auto electron = exported.As<v8::Object>();
            if (const auto appVal = getProp(context, electron, "app"); !appVal.IsEmpty() && appVal->IsObject()) {
                ElectronRuntime::onElectronReady(*self, electron);
            }
            return;
        }
#endif

        if (isWrapperSpecifier(request)) {
            notifyWrapperObserver(isolate, context, exported.As<v8::Object>());
        }
    });
}

void ModuleResolver::onProcessDlopen(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        if (!args.Data()->IsArray()) {
            return;
        }
        const auto           hookData = args.Data().As<v8::Array>();
        v8::Local<v8::Value> cellVal;
        v8::Local<v8::Value> origVal;
        if (!hookData->Get(context, 0).ToLocal(&cellVal) || !hookData->Get(context, 1).ToLocal(&origVal) ||
            !origVal->IsFunction()) {
            return;
        }

        const auto* cell = cellVal->IsExternal()
                                   ? static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value())
                                   : nullptr;
        const auto* self = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        const auto  orig = origVal.As<v8::Function>();

        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(static_cast<std::size_t>(args.Length()));
        for (int i = 0; i < args.Length(); ++i) {
            argv.push_back(args[i]);
        }

        v8::Local<v8::Value> retVal;
        if (!orig->Call(context, args.This(), static_cast<int>(argv.size()), argv.empty() ? nullptr : argv.data())
                     .ToLocal(&retVal)) {
            return;
        }
        args.GetReturnValue().Set(retVal);

        if (self == nullptr || args.Length() < 2 || !args[0]->IsObject() || !args[1]->IsString()) {
            return;
        }
        if (!isWrapperSpecifier(toUtf8(isolate, args[1]))) {
            return;
        }
        if (const auto exportsVal = getProp(context, args[0].As<v8::Object>(), "exports");
            !exportsVal.IsEmpty() && exportsVal->IsObject()) {
            notifyWrapperObserver(isolate, context, exportsVal.As<v8::Object>());
        }
    });
}

} // namespace CloverNT::Core::Modules::bridge
