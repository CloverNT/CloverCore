#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/Core/Modules/PluginRuntime/Bridge/Electron.hpp>
#endif
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ModuleResolver.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <cctype>
#include <filesystem>
#include <mutex>
#include <optional>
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

    [[nodiscard]] int hexDigit(const char ch) noexcept {
        if (ch >= '0' && ch <= '9') {
            return ch - '0';
        }
        if (ch >= 'a' && ch <= 'f') {
            return ch - 'a' + 10;
        }
        if (ch >= 'A' && ch <= 'F') {
            return ch - 'A' + 10;
        }
        return -1;
    }

    [[nodiscard]] auto percentDecode(const std::string_view input) -> std::string {
        std::string out;
        out.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (input[i] == '%' && i + 2 < input.size()) {
                const int hi = hexDigit(input[i + 1]);
                const int lo = hexDigit(input[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    out.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }
            out.push_back(input[i]);
        }
        return out;
    }

    [[nodiscard]] auto locateSdkRoot(const JsRuntime::State& state) -> std::filesystem::path {
        std::filesystem::path coreDir;
        {
            std::lock_guard lock(state.mMutex);
            coreDir = state.mCoreDir;
        }
        if (coreDir.empty()) {
            return {};
        }
        const std::filesystem::path candidates[] = {
                coreDir / "framework" / "sdk",
                coreDir / "framework" / "dist" / "sdk",
                coreDir.parent_path() / "framework" / "dist" / "sdk",
                coreDir.parent_path().parent_path() / "framework" / "dist" / "sdk",
                coreDir.parent_path().parent_path().parent_path() / "framework" / "dist" / "sdk",
        };
        std::error_code ec;
        for (const auto& candidate: candidates) {
            if (std::filesystem::is_regular_file(candidate / "sdk" / "index.js", ec) && !ec) {
                return candidate.lexically_normal();
            }
        }
        return {};
    }

    [[nodiscard]] auto mapBuiltinRelativePath(const std::string_view spec) -> std::string {
        if (Host::isHeadless() && spec == "electron") {
            return "sdk/builtins/electron-headless.js";
        }
        if (spec == "@clovernt/sdk") {
            return "sdk/index.js";
        }
        if (spec.starts_with("@clovernt/sdk/")) {
            auto sub = std::string{spec.substr(std::string_view{"@clovernt/sdk/"}.size())};
            if (sub.empty() || sub.find("..") != std::string::npos || sub.find('\\') != std::string::npos) {
                return {};
            }
            if (!sub.ends_with(".js")) {
                sub += ".js";
            }
            if (sub.starts_with("shared/")) {
                return sub;
            }
            return "sdk/" + sub;
        }
        if (spec == "clover:core") {
            return "sdk/builtins/core.js";
        }
        if (spec == "clover:nt") {
            return "sdk/builtins/nt.js";
        }
        if (spec == "clover:events") {
            return "sdk/builtins/events.js";
        }
        if (spec == "clover:bridge") {
            return "sdk/builtins/bridge.js";
        }
        if (spec == "clover:packet") {
            return "sdk/builtins/packet.js";
        }
        if (spec == "clover:storage") {
            return "sdk/builtins/storage.js";
        }
        if (spec == "clover:renderer") {
            return "sdk/builtins/renderer.js";
        }
        if (spec == "clover:settings") {
            return "sdk/settings.js";
        }
        return {};
    }

    [[nodiscard]] auto utf8ToPath(const std::string_view text) -> std::filesystem::path {
        return {
                std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size())};
    }

} // namespace

void ModuleResolver::installEsmHooks(JsRuntime::State&            state,
                                     v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> context,
                                     const v8::Local<v8::Object>  moduleBuiltin) {
    if (const auto regHooksVal = getProp(context, moduleBuiltin, "registerHooks");
        regHooksVal.IsEmpty() || !regHooksVal->IsFunction()) {
        return;
    }
    const auto ext             = v8::External::New(isolate, state.selfCell());
    const auto resolveBuiltinFn = makeFn(context, &ModuleResolver::onResolveBuiltinHook, ext);
    const auto inspectUrlFn    = makeFn(context, &ModuleResolver::onInspectFileUrlHook, ext);
    constexpr auto bootstrapSource = std::string_view{
            "(function(Module, resolveBuiltin, inspectFileUrl) {\n"
            "  const { pathToFileURL } = process.getBuiltinModule('node:url');\n"
            "  Module.registerHooks({\n"
            "    resolve(specifier, ctx, nextResolve) {\n"
            "      if (typeof specifier === 'string') {\n"
            "        const mapped = resolveBuiltin(specifier);\n"
            "        if (typeof mapped === 'string' && mapped.length > 0) {\n"
            "          return { url: pathToFileURL(mapped).href, shortCircuit: true };\n"
            "        }\n"
            "      }\n"
            "      const resolved = nextResolve(specifier, ctx);\n"
            "      if (resolved && typeof resolved.url === 'string' && resolved.url.startsWith('file://')) {\n"
            "        const info = inspectFileUrl(resolved.url);\n"
            "        if (info && info.epoch > 0) {\n"
            "          const u = new URL(resolved.url);\n"
            "          u.searchParams.set('v', String(info.epoch));\n"
            "          return { ...resolved, url: u.href };\n"
            "        }\n"
            "      }\n"
            "      return resolved;\n"
            "    },\n"
            "  });\n"
            "})"};

    const v8::TryCatch    tryCatch(isolate);
    v8::Local<v8::Script> compiled;
    if (!v8::Script::Compile(context, v8Str(isolate, bootstrapSource)).ToLocal(&compiled)) {
        return;
    }
    v8::Local<v8::Value> fnVal;
    if (!compiled->Run(context).ToLocal(&fnVal) || !fnVal->IsFunction()) {
        return;
    }
    v8::Local<v8::Value> argv[3] = {moduleBuiltin, resolveBuiltinFn, inspectUrlFn};
    if (fnVal.As<v8::Function>()->Call(context, context->Global(), 3, argv).IsEmpty() && tryCatch.HasCaught()) {
        JsRuntime::State::logger().error("ModuleResolver::installEsmHooks failed: {}",
                                         describeException(isolate, context, tryCatch));
    }
}

void ModuleResolver::setWrapperObserver(WrapperLoadedCallback observer) {
    auto& [mutex, callback] = observerHolder();
    std::lock_guard lock(mutex);
    callback = std::move(observer);
}

auto ModuleResolver::resolveBuiltinToDiskPath(const JsRuntime::State& state, const std::string_view spec)
        -> std::filesystem::path {
    const auto rel = mapBuiltinRelativePath(spec);
    if (rel.empty()) {
        return {};
    }
    const auto sdkRoot = locateSdkRoot(state);
    if (sdkRoot.empty()) {
        return {};
    }
    const auto candidate = (sdkRoot / rel).lexically_normal();
    if (std::error_code ec;
        !Utils::System::IsPathInside(candidate, sdkRoot) || !std::filesystem::is_regular_file(candidate, ec) || ec) {
        return {};
    }
    return candidate;
}

auto ModuleResolver::fileUrlOrPathToPath(std::string_view raw) -> std::filesystem::path {
    if (raw.empty()) {
        return {};
    }
    if (const auto qPos = raw.find_first_of("?#"); qPos != std::string_view::npos) {
        raw = raw.substr(0, qPos);
    }
    if (raw.starts_with("file://")) {
        raw = raw.substr(std::string_view{"file://"}.size());
        if (raw.starts_with("localhost/")) {
            raw = raw.substr(std::string_view{"localhost"}.size());
        }
        std::string decoded = percentDecode(raw);
#if defined(CloverNT_SYSTEM_WINDOWS)
        if (decoded.size() >= 3 && decoded[0] == '/' &&
            std::isalpha(static_cast<unsigned char>(decoded[1])) != 0 && decoded[2] == ':') {
            decoded.erase(decoded.begin());
        }
#endif
        return utf8ToPath(decoded).lexically_normal();
    }
    return utf8ToPath(raw).lexically_normal();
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

    if (const auto resolveVal = getProp(context, moduleObj, "_resolveFilename");
        !resolveVal.IsEmpty() && resolveVal->IsFunction()) {
        const auto origResolve = resolveVal.As<v8::Function>();
        state.mOriginalResolveFilename.Reset(isolate, origResolve);

        const auto resolveData = v8::Array::New(isolate, 3);
        (void) resolveData->Set(context, 0, v8::External::New(isolate, state.selfCell()));
        (void) resolveData->Set(context, 1, origResolve);
        (void) resolveData->Set(context, 2, moduleObj);

        const auto patchedResolve = makeFn(context, &ModuleResolver::onResolveFilename, resolveData);
        state.mPatchedResolveFilename.Reset(isolate, patchedResolve);
        state.mResolveFilenamePatched = true;
        (void) moduleObj->Set(context, v8Str(isolate, "_resolveFilename"), patchedResolve);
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

    installEsmHooks(state, isolate, context, moduleObj);

    if (Host::isHeadless() && state.mElectron.IsEmpty()) {
        if (const auto stubPath = resolveBuiltinToDiskPath(state, "electron"); !stubPath.empty()) {
            const v8::TryCatch   tryCatch(isolate);
            v8::Local<v8::Value> stubVal;
            if (state.requireModule(context, stubPath.string()).ToLocal(&stubVal) && stubVal->IsObject()) {
                state.mElectron.Reset(isolate, stubVal.As<v8::Object>());
            }
        }
    }
}

void ModuleResolver::onResolveFilename(const v8::FunctionCallbackInfo<v8::Value>& args) {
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

        const auto* cell = cellVal->IsExternal()
                                   ? static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value())
                                   : nullptr;
        if (const auto* self = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            self != nullptr && args.Length() >= 1 && args[0]->IsString()) {
            const std::string request = toUtf8(isolate, args[0]);
            if (const auto diskPath = resolveBuiltinToDiskPath(*self, request); !diskPath.empty()) {
                args.GetReturnValue().Set(v8Str(isolate, diskPath.string()));
                return;
            }
        }

        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(static_cast<std::size_t>(args.Length()));
        for (int i = 0; i < args.Length(); ++i) {
            argv.push_back(args[i]);
        }
        v8::Local<v8::Value> resolved;
        if (origVal.As<v8::Function>()
                    ->Call(context, modVal.As<v8::Object>(), static_cast<int>(argv.size()), argv.empty() ? nullptr : argv.data())
                    .ToLocal(&resolved)) {
            args.GetReturnValue().Set(resolved);
        }
    });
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

        const auto* cell          = cellVal->IsExternal()
                                            ? static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value())
                                            : nullptr;
        auto*       self          = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        const auto  original      = origVal.As<v8::Function>();
        const auto  moduleBuiltin = modVal.As<v8::Object>();

        const std::string request =
                (args.Length() >= 1 && args[0]->IsString()) ? toUtf8(isolate, args[0]) : std::string{};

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

        const std::string filename =
                (args.Length() >= 2 && args[1]->IsString()) ? toUtf8(isolate, args[1]) : std::string{};

        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(static_cast<std::size_t>(args.Length()));
        for (int i = 0; i < args.Length(); ++i) {
            argv.push_back(args[i]);
        }

        v8::Local<v8::Value> ret;
        if (!orig->Call(context, args.This(), static_cast<int>(argv.size()), argv.empty() ? nullptr : argv.data())
                     .ToLocal(&ret)) {
            return;
        }
        args.GetReturnValue().Set(ret);

        if (self == nullptr || !isWrapperSpecifier(filename) || args.Length() < 1 || !args[0]->IsObject()) {
            return;
        }
        if (const auto exportsVal = getProp(context, args[0].As<v8::Object>(), "exports");
            !exportsVal.IsEmpty() && exportsVal->IsObject()) {
            notifyWrapperObserver(isolate, context, exportsVal.As<v8::Object>());
        }
    });
}

void ModuleResolver::onResolveBuiltinHook(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* state = stateOf(args);
        if (state == nullptr || args.Length() < 1 || !args[0]->IsString()) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const std::string  spec    = toUtf8(isolate, args[0]);
        if (const auto path = resolveBuiltinToDiskPath(*state, spec); !path.empty()) {
            args.GetReturnValue().Set(v8Str(isolate, path.string()));
        }
    });
}

void ModuleResolver::onInspectFileUrlHook(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* state = stateOf(args);
        if (state == nullptr || args.Length() < 1 || !args[0]->IsString()) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         fsPath  = fileUrlOrPathToPath(toUtf8(isolate, args[0]));
        if (fsPath.empty()) {
            return;
        }
        std::optional<std::string> format;
        const auto                 epoch = state->resolveEpochForPath(fsPath, &format);
        if (epoch == 0 && !format) {
            return;
        }
        const auto out = v8::Object::New(isolate);
        setProp(context, out, "epoch", v8::Number::New(isolate, static_cast<double>(epoch)));
        if (format) {
            setProp(context, out, "format", v8Str(isolate, *format));
        }
        {
            std::lock_guard lock(state->mMutex);
            for (const auto& plugin: state->mQueue) {
                if (plugin && Utils::System::IsPathInside(fsPath, plugin->directory())) {
                    setProp(context, out, "dir", v8Str(isolate, plugin->directory().string()));
                    break;
                }
            }
        }
        args.GetReturnValue().Set(out);
    });
}

} // namespace CloverNT::Core::Modules::bridge
