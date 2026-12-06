#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/Core/Modules/PluginRuntime/Bridge/Electron.hpp>
#endif
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/EsmLoader.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/EsmResolver.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ModuleResolver.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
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

} // namespace

void ModuleResolver::setWrapperObserver(WrapperLoadedCallback observer) {
    auto& [mutex, callback] = observerHolder();
    std::lock_guard lock(mutex);
    callback = std::move(observer);
}

auto ModuleResolver::resolveBuiltinToDiskPath(const JsRuntime::State& state, const std::string_view spec)
        -> std::filesystem::path {
    std::filesystem::path coreDir;
    {
        std::lock_guard lock(state.mMutex);
        coreDir = state.mCoreDir;
    }
    return EsmResolver::resolveBuiltinToDiskPath(coreDir, spec, Host::isHeadless());
}

auto ModuleResolver::fileUrlOrPathToPath(const std::string_view raw) -> std::filesystem::path {
    return EsmResolver::fileUrlOrPathToPath(raw);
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
                    ->Call(context,
                           modVal.As<v8::Object>(),
                           static_cast<int>(argv.size()),
                           argv.empty() ? nullptr : argv.data())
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

        const auto* cell     = cellVal->IsExternal()
                                       ? static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value())
                                       : nullptr;
        auto*       self     = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        const auto  original = origVal.As<v8::Function>();
        const auto  moduleBuiltin = modVal.As<v8::Object>();

        const std::string request =
                args.Length() >= 1 && args[0]->IsString() ? toUtf8(isolate, args[0]) : std::string{};

        if (self != nullptr && self->mEsmLoader && !request.empty() &&
            !resolveBuiltinToDiskPath(*self, request).empty()) {
            v8::Local<v8::Value> sdkNs;
            if (self->mEsmLoader->loadSdkBuiltinSync(context, request).ToLocal(&sdkNs)) {
                args.GetReturnValue().Set(sdkNs);
            }
            return;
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

} // namespace CloverNT::Core::Modules::bridge
