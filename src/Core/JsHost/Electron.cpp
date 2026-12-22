#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/Core/JsHost/Binding.hpp>
#include <CloverNT/Core/JsHost/Electron.hpp>
#include <CloverNT/Core/JsHost/Lifecycle.hpp>
#include <CloverNT/Core/JsHost/ModuleResolver.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost {

namespace {

    constexpr std::string_view kTrustedOrigin       = "app://.";
    constexpr std::string_view kTrustedSchemePrefix = "clover://";

    constexpr std::size_t kMaxLogScopeBytes   = 64;
    constexpr std::size_t kMaxLogMessageBytes = 8 * 1024;

    [[nodiscard]] bool IsTrustedSender(const v8::Local<v8::Context> context, const v8::Local<v8::Value> event) {
        if (event.IsEmpty() || !event->IsObject()) {
            return false;
        }
        const auto frame = GetProperty(context, event.As<v8::Object>(), "senderFrame");
        if (frame.IsEmpty() || !frame->IsObject()) {
            return false;
        }
        const auto origin = GetProperty(context, frame.As<v8::Object>(), "origin");
        if (origin.IsEmpty() || !origin->IsString()) {
            return false;
        }
        const auto text = ToUtf8(v8::Isolate::GetCurrent(), origin);
        return text == kTrustedOrigin || text.starts_with(kTrustedSchemePrefix);
    }

    [[nodiscard]] auto SanitizeLogText(std::string text, const std::size_t limit) -> std::string {
        std::erase_if(text, [](const unsigned char c) { return c < 0x20 || c == 0x7f; });
        if (text.size() <= limit) {
            return text;
        }
        text.resize(limit);
        std::size_t lead = text.size();
        while (lead > 0 && (static_cast<unsigned char>(text[lead - 1]) & 0xC0) == 0x80) {
            --lead;
        }
        if (lead > 0) {
            const auto byte = static_cast<unsigned char>(text[lead - 1]);
            if (const std::size_t length = byte < 0x80    ? 1
                                           : byte >= 0xF0 ? 4
                                           : byte >= 0xE0 ? 3
                                                          : 2;
                text.size() - (lead - 1) < length) {
                text.resize(lead - 1);
            }
        }
        return text;
    }

} // namespace

void ElectronRuntime::installDetection(JsRuntimeState& state) {
    ModuleResolver::install(state);
}

void ElectronRuntime::onElectronReady(JsRuntimeState& state, const v8::Local<v8::Object> electron) {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr || state.mElectronReady) {
        return;
    }
    state.mElectronReady = true;

    const auto context = state.mContext.Get(isolate);
    state.mElectron.Reset(isolate, electron);
    if (const auto appVal = GetProperty(context, electron, "app"); !appVal.IsEmpty() && appVal->IsObject()) {
        state.mApp.Reset(isolate, appVal.As<v8::Object>());
    }
    if (const auto ipcVal = GetProperty(context, electron, "ipcMain"); !ipcVal.IsEmpty() && ipcVal->IsObject()) {
        state.mIpcMain.Reset(isolate, ipcVal.As<v8::Object>());
    }

    const auto ext = v8::External::New(isolate, state.selfCell());

    const bool hasMainFramework = [&] {
        std::error_code ec;
        return std::filesystem::is_regular_file(state.mCoreDir / "framework" / "clovernt-main.cjs", ec) && !ec;
    }();

    if (!state.mIpcMain.IsEmpty()) {
        const auto ipc           = state.mIpcMain.Get(isolate);
        const auto rendererLogFn = MakeFn(context, &ElectronRuntime::rendererLog, ext);
        state.mRendererLogListener.Reset(isolate, rendererLogFn);
        InvokeMethod(context, ipc, "on", {V8Str(isolate, "clovernt:log"), rendererLogFn});
        if (!hasMainFramework) {
            InvokeMethod(context,
                         ipc,
                         "handle",
                         {V8Str(isolate, "clovernt:renderer-entries"),
                          MakeFn(context, &ElectronRuntime::rendererEntries, ext)});
            state.mRendererEntriesHandled = true;
        }
    }

    if (!state.mApp.IsEmpty()) {
        const auto app              = state.mApp.Get(isolate);
        const auto sessionCreatedFn = MakeFn(context, &ElectronRuntime::sessionCreated, ext);
        state.mSessionCreatedListener.Reset(isolate, sessionCreatedFn);
        InvokeMethod(context, app, "on", {V8Str(isolate, "session-created"), sessionCreatedFn});
        if (const auto whenReadyVal = GetProperty(context, app, "whenReady");
            !whenReadyVal.IsEmpty() && whenReadyVal->IsFunction()) {
            v8::Local<v8::Value> promiseVal;
            if (whenReadyVal.As<v8::Function>()->Call(context, app, 0, nullptr).ToLocal(&promiseVal) &&
                promiseVal->IsPromise()) {
                InvokeMethod(context,
                             promiseVal.As<v8::Object>(),
                             "then",
                             {MakeFn(context, &ElectronRuntime::whenReady, ext)});
            }
        }
    }

    registerShutdownHook(state);

    if (hasMainFramework) {
        const auto         mainScript = state.mCoreDir / "framework" / "clovernt-main.cjs";
        const v8::TryCatch tryCatch(isolate);
        if (state.requireModule(context, mainScript.string()).IsEmpty()) {
            JsRuntimeState::logger().error("clovernt-main.cjs failed to load: {}",
                                           DescribeException(isolate, context, tryCatch));
        }
    }

    state.drivePendingPlugins();
}

void ElectronRuntime::rendererEntries(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto*        state   = StateOf(args);
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        const auto   array   = v8::Array::New(isolate);
        if (state != nullptr && args.Length() > 0 && IsTrustedSender(context, args[0])) {
            std::vector<std::pair<std::string, std::filesystem::path>> entries;
            for (const auto& unit: state->orderedActiveUnits()) {
                if (unit.rendererPath) {
                    entries.emplace_back(unit.key, *unit.rendererPath);
                }
            }
            std::uint32_t index = 0;
            if (std::error_code ec;
                std::filesystem::exists(state->mCoreDir / "framework" / "clovernt-renderer.js", ec) && !ec) {
                const auto uiScript = state->mCoreDir / "framework" / "clovernt-renderer.js";
                const auto entry    = v8::Object::New(isolate);
                SetProperty(context, entry, "name", V8Str(isolate, "clovernt-ui"));
                SetProperty(context, entry, "source", V8Str(isolate, ReadFileUtf8(uiScript)));
                (void) array->Set(context, index++, entry);
            }
            for (auto const& [name, path]: entries) {
                const auto entry = v8::Object::New(isolate);
                SetProperty(context, entry, "name", V8Str(isolate, name));
                SetProperty(context, entry, "source", V8Str(isolate, ReadFileUtf8(path)));
                (void) array->Set(context, index++, entry);
            }
        }
        args.GetReturnValue().Set(array);
    });
}

void ElectronRuntime::rendererLog(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto*        state   = StateOf(args);
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        if (state == nullptr || args.Length() < 4 || !IsTrustedSender(context, args[0])) {
            return;
        }
        const int  level   = std::clamp(args[1]->Int32Value(context).FromMaybe(static_cast<int>(LogLevel::Info)),
                                        static_cast<int>(LogLevel::Debug),
                                        static_cast<int>(LogLevel::Fatal));
        const auto scope   = SanitizeLogText(ToUtf8(isolate, args[2]), kMaxLogScopeBytes);
        const auto message = SanitizeLogText(ToUtf8(isolate, args[3]), kMaxLogMessageBytes);
        state->resolveRendererLogger(scope.empty() ? "renderer" : scope)->log(static_cast<LogLevel>(level), message);
    });
}

void ElectronRuntime::sessionCreated(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (auto* state = StateOf(args); state != nullptr && args.Length() >= 1 && args[0]->IsObject()) {
            onSessionCreated(*state, args[0].As<v8::Object>());
        }
    });
}

void ElectronRuntime::whenReady(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr || state->mElectron.IsEmpty()) {
            return;
        }
        v8::Isolate* isolate    = args.GetIsolate();
        const auto   context    = isolate->GetCurrentContext();
        const auto   sessionVal = GetProperty(context, state->mElectron.Get(isolate), "session");
        if (sessionVal.IsEmpty() || !sessionVal->IsObject()) {
            return;
        }
        if (const auto defaultSession = GetProperty(context, sessionVal.As<v8::Object>(), "defaultSession");
            !defaultSession.IsEmpty() && defaultSession->IsObject()) {
            onSessionCreated(*state, defaultSession.As<v8::Object>());
        }
    });
}

void ElectronRuntime::onSessionCreated(JsRuntimeState& state, const v8::Local<v8::Object> session) {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return;
    }
    const auto context = state.mContext.Get(isolate);
    for (auto& existing: state.mSessions) {
        if (existing.Get(isolate)->StrictEquals(session)) {
            return;
        }
    }
    state.mSessions.emplace_back();
    state.mSessions.back().Reset(isolate, session);

    const auto frameworkPreload = state.mCoreDir / "framework" / "clovernt-preload.cjs";
    if (std::error_code ec; std::filesystem::is_regular_file(frameworkPreload, ec) && !ec) {
        JsRuntimeState::registerPreloadOn(context, session, "clovernt-framework", frameworkPreload.string());
        return;
    }

    std::vector<std::pair<std::string, std::string>> preloads;
    for (const auto& unit: state.orderedActiveUnits()) {
        if (unit.preloadPath) {
            preloads.emplace_back(unit.preloadId, unit.preloadPath->string());
        }
    }
    for (auto const& [id, path]: preloads) {
        JsRuntimeState::registerPreloadOn(context, session, id, path);
    }
}

void ElectronRuntime::onAppQuitEvent(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* self = StateOf(args);
        if (self == nullptr) {
            return;
        }
        {
            std::lock_guard lock(self->mMutex);
            if (self->mShutdownUnloadDone) {
                return;
            }
            self->mShutdownUnloadDone = true;
        }
        CloverContext::setShuttingDown(true);
        JsRuntimeState::logger().info("Unloading plugins...");
        auto runtime = Subsystems::SubsystemManager::getInstance().requireSubsystem<Plugin::PluginRuntime>();
        if (!runtime) {
            JsRuntimeState::logger().error("shutdown plugin runtime unavailable: {}", runtime.error().message);
            return;
        }
        if (auto result = runtime->get().unloadForProcessExit(); !result) {
            JsRuntimeState::logger().error("shutdown plugin unload reported errors: {}", result.error().message);
        }
    });
}

void ElectronRuntime::registerShutdownHook(JsRuntimeState& state) {
    v8::Isolate* isolate{};
    {
        std::lock_guard lock(state.mMutex);
        if (state.mShutdownHookRegistered || state.mIsolate == nullptr || state.mApp.IsEmpty()) {
            return;
        }
        isolate = state.mIsolate;
    }

    v8::HandleScope    handleScope(isolate);
    const auto         context = state.mContext.Get(isolate);
    v8::Context::Scope contextScope(context);
    const v8::TryCatch tryCatch(isolate);

    const auto           app = state.mApp.Get(isolate);
    v8::Local<v8::Value> onValue;
    if (!app->Get(context, v8::String::NewFromUtf8Literal(isolate, "on")).ToLocal(&onValue) || !onValue->IsFunction()) {
        JsRuntimeState::logger().error("electron.app.on unavailable, shutdown hook not installed");
        return;
    }

    v8::Local<v8::Function> listener;
    if (!v8::Function::New(context, &ElectronRuntime::onAppQuitEvent, v8::External::New(isolate, state.selfCell()))
                 .ToLocal(&listener)) {
        return;
    }

    v8::Local<v8::Value> onArgs[] = {v8::String::NewFromUtf8Literal(isolate, "quit"), listener};
    if (onValue.As<v8::Function>()->Call(context, app, 2, onArgs).IsEmpty()) {
        JsRuntimeState::logger().error("shutdown hook registration failed: {}",
                                       DescribeException(isolate, context, tryCatch));
        return;
    }

    {
        std::lock_guard lock(state.mMutex);
        state.mAppQuitListener.Reset(isolate, listener);
        state.mShutdownHookRegistered = true;
    }
}

} // namespace CloverNT::Core::JsHost
