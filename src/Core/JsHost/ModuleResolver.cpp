#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/JsHost/Binding.hpp>
#include <CloverNT/Core/JsHost/EsmLoader.hpp>
#include <CloverNT/Core/JsHost/EsmResolver.hpp>
#include <CloverNT/Core/JsHost/HostPlatform.hpp>
#include <CloverNT/Core/JsHost/ModuleResolver.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost {
namespace {

    struct RegisteredObserver {
        ModuleObserverId     id{};
        std::string          matchName;
        ModuleLoadedCallback callback;
    };

    struct ObserverRegistry {
        std::mutex                      mutex;
        std::atomic<ModuleObserverId>   nextId{1};
        std::vector<RegisteredObserver> observers;
    };

    auto Observers() -> ObserverRegistry& {
        static ObserverRegistry registry{};
        return registry;
    }

    [[nodiscard]] bool SpecifierMatchesName(const std::string_view spec, const std::string_view matchName) noexcept {
        if (matchName.empty() || spec.size() < matchName.size()) {
            return false;
        }
        if (spec == matchName) {
            return true;
        }
        if (!spec.ends_with(matchName)) {
            return false;
        }
        const char sep = spec[spec.size() - matchName.size() - 1];
        return sep == '/' || sep == '\\';
    }

    void NotifyModuleObservers(v8::Isolate*                 isolate,
                               const v8::Local<v8::Context> context,
                               const std::string_view       specifier,
                               const v8::Local<v8::Object>  exportsObj) {
        std::vector<ModuleLoadedCallback> matched;
        {
            auto&           reg = Observers();
            std::lock_guard lock(reg.mutex);
            for (const auto& entry: reg.observers) {
                if (entry.callback && SpecifierMatchesName(specifier, entry.matchName)) {
                    matched.push_back(entry.callback);
                }
            }
        }
        for (const auto& cb: matched) {
            cb(isolate, context, exportsObj);
        }
    }

} // namespace

auto ModuleResolver::addModuleObserver(std::string matchName, ModuleLoadedCallback observer) -> ModuleObserverId {
    if (matchName.empty() || !observer) {
        return 0;
    }
    auto&           reg = Observers();
    const auto      id  = reg.nextId.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(reg.mutex);
    reg.observers.push_back(RegisteredObserver{
            .id        = id,
            .matchName = std::move(matchName),
            .callback  = std::move(observer),
    });
    return id;
}

void ModuleResolver::removeModuleObserver(const ModuleObserverId id) noexcept {
    if (id == 0) {
        return;
    }
    auto&           reg = Observers();
    std::lock_guard lock(reg.mutex);
    std::erase_if(reg.observers, [id](const RegisteredObserver& entry) { return entry.id == id; });
}

void ModuleResolver::clearModuleObserversForName(const std::string_view matchName) noexcept {
    auto&           reg = Observers();
    std::lock_guard lock(reg.mutex);
    std::erase_if(reg.observers, [matchName](const RegisteredObserver& entry) { return entry.matchName == matchName; });
}

auto ModuleResolver::resolveBuiltinToDiskPath(const JsRuntimeState& state, const std::string_view spec)
        -> std::filesystem::path {
    std::filesystem::path coreDir;
    {
        std::lock_guard lock(state.mMutex);
        coreDir = state.mCoreDir;
    }
    return EsmResolver::resolveBuiltinToDiskPath(coreDir, spec, state.hostPlatform().isHeadless());
}

auto ModuleResolver::fileUrlOrPathToPath(const std::string_view raw) -> std::filesystem::path {
    return EsmResolver::fileUrlOrPathToPath(raw);
}

void ModuleResolver::install(JsRuntimeState& state) {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return;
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
            if (const auto procVal = GetProperty(context, context->Global(), "process");
                !procVal.IsEmpty() && procVal->IsObject()) {
                if (const auto getBuiltin = GetProperty(context, procVal.As<v8::Object>(), "getBuiltinModule");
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
        JsRuntimeState::logger().error("ModuleResolver::install: could not resolve 'module' builtin");
        return;
    }
    state.mModuleBuiltin.Reset(isolate, moduleObj);

    if (const auto cacheVal = GetProperty(context, moduleObj, "_cache"); !cacheVal.IsEmpty() && cacheVal->IsObject()) {
        state.mModuleCache.Reset(isolate, cacheVal.As<v8::Object>());
    }

    if (const auto resolveVal = GetProperty(context, moduleObj, "_resolveFilename");
        !resolveVal.IsEmpty() && resolveVal->IsFunction()) {
        const auto origResolve = resolveVal.As<v8::Function>();
        state.mOriginalResolveFilename.Reset(isolate, origResolve);

        const auto resolveData = v8::Array::New(isolate, 3);
        (void) resolveData->Set(context, 0, v8::External::New(isolate, state.selfCell()));
        (void) resolveData->Set(context, 1, origResolve);
        (void) resolveData->Set(context, 2, moduleObj);

        const auto patchedResolve = MakeFn(context, &ModuleResolver::onResolveFilename, resolveData);
        state.mPatchedResolveFilename.Reset(isolate, patchedResolve);
        state.mResolveFilenamePatched = true;
        (void) moduleObj->Set(context, V8Str(isolate, "_resolveFilename"), patchedResolve);
    }

    const auto loadVal = GetProperty(context, moduleObj, "_load");
    if (loadVal.IsEmpty() || !loadVal->IsFunction()) {
        JsRuntimeState::logger().error("ModuleResolver::install: Module._load unavailable");
        return;
    }
    const auto originalLoad = loadVal.As<v8::Function>();
    state.mOriginalModuleLoad.Reset(isolate, originalLoad);

    const auto hookData = v8::Array::New(isolate, 3);
    (void) hookData->Set(context, 0, v8::External::New(isolate, state.selfCell()));
    (void) hookData->Set(context, 1, originalLoad);
    (void) hookData->Set(context, 2, moduleObj);

    const auto patched = MakeFn(context, &ModuleResolver::onModuleLoad, hookData);
    state.mPatchedModuleLoad.Reset(isolate, patched);
    state.mModuleLoadPatched = true;
    (void) moduleObj->Set(context, V8Str(isolate, "_load"), patched);

    if (const auto procVal = GetProperty(context, context->Global(), "process");
        !procVal.IsEmpty() && procVal->IsObject()) {
        const auto procObj = procVal.As<v8::Object>();
        if (const auto dlopenVal = GetProperty(context, procObj, "dlopen");
            !dlopenVal.IsEmpty() && dlopenVal->IsFunction()) {
            const auto origDlopen = dlopenVal.As<v8::Function>();
            state.mProcessObj.Reset(isolate, procObj);
            state.mOriginalProcessDlopen.Reset(isolate, origDlopen);

            const auto dlopenData = v8::Array::New(isolate, 2);
            (void) dlopenData->Set(context, 0, v8::External::New(isolate, state.selfCell()));
            (void) dlopenData->Set(context, 1, origDlopen);

            const auto patchedDlopen = MakeFn(context, &ModuleResolver::onProcessDlopen, dlopenData);
            state.mPatchedProcessDlopen.Reset(isolate, patchedDlopen);
            state.mProcessDlopenPatched = true;
            (void) procObj->Set(context, V8Str(isolate, "dlopen"), patchedDlopen);
        }
    }
}

void ModuleResolver::onResolveFilename(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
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
                                   ? static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value())
                                   : nullptr;
        if (const auto* self = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            self != nullptr && args.Length() >= 1 && args[0]->IsString()) {
            const std::string request = ToUtf8(isolate, args[0]);
            if (const auto diskPath = resolveBuiltinToDiskPath(*self, request); !diskPath.empty()) {
                args.GetReturnValue().Set(V8Str(isolate, diskPath.string()));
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
    GuardedCallback(args, [&] {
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
                                       ? static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value())
                                       : nullptr;
        auto*       self     = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        const auto  original = origVal.As<v8::Function>();
        const auto  moduleBuiltin = modVal.As<v8::Object>();

        const std::string request =
                args.Length() >= 1 && args[0]->IsString() ? ToUtf8(isolate, args[0]) : std::string{};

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

        const auto exportedObj = exported.As<v8::Object>();
        if (self->hostPlatform().onModuleLoaded(*self, isolate, context, request, exportedObj)) {
            return;
        }
        NotifyModuleObservers(isolate, context, request, exportedObj);
    });
}

void ModuleResolver::onProcessDlopen(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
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
                                   ? static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value())
                                   : nullptr;
        const auto* self = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        const auto  orig = origVal.As<v8::Function>();

        const std::string filename =
                (args.Length() >= 2 && args[1]->IsString()) ? ToUtf8(isolate, args[1]) : std::string{};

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

        if (self == nullptr || filename.empty() || args.Length() < 1 || !args[0]->IsObject()) {
            return;
        }
        if (const auto exportsVal = GetProperty(context, args[0].As<v8::Object>(), "exports");
            !exportsVal.IsEmpty() && exportsVal->IsObject()) {
            NotifyModuleObservers(isolate, context, filename, exportsVal.As<v8::Object>());
        }
    });
}

} // namespace CloverNT::Core::JsHost
