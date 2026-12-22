#include <CloverNT/Core/JsHost/Binding.hpp>
#include <CloverNT/Core/JsHost/EsmLoader.hpp>
#include <CloverNT/Core/JsHost/HostPlatform.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <filesystem>
#include <memory>
#include <mutex>
#include <string_view>
#include <system_error>

namespace CloverNT::Core::JsHost {
namespace {

    void ReturnNoopCleanup(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args,
                        [&] { args.GetReturnValue().Set(MakeNoopCleanupFn(args.GetIsolate()->GetCurrentContext())); });
    }

    void ReturnEmptyArray(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] { args.GetReturnValue().Set(v8::Array::New(args.GetIsolate(), 0)); });
    }

    void ReturnZero(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] { args.GetReturnValue().Set(v8::Integer::New(args.GetIsolate(), 0)); });
    }

    [[nodiscard]] auto MakeHeadlessIpcStub(v8::Isolate* isolate, const v8::Local<v8::Context> context)
            -> v8::Local<v8::Object> {
        const auto undef = v8::Undefined(isolate);
        const auto ipc   = v8::Object::New(isolate);
        SetProperty(context, ipc, "intercept", MakeFn(context, &ReturnNoopCleanup, undef));
        SetProperty(context, ipc, "onPush", MakeFn(context, &ReturnNoopCleanup, undef));
        return ipc;
    }

    [[nodiscard]] auto MakeHeadlessWindowsStub(v8::Isolate* isolate, const v8::Local<v8::Context> context)
            -> v8::Local<v8::Object> {
        const auto undef = v8::Undefined(isolate);
        const auto wins  = v8::Object::New(isolate);
        SetProperty(context, wins, "list", MakeFn(context, &ReturnEmptyArray, undef));
        SetProperty(context, wins, "reload", MakeFn(context, &ReturnZero, undef));
        SetProperty(context, wins, "onBeforeCreate", MakeFn(context, &ReturnNoopCleanup, undef));
        SetProperty(context, wins, "onCreated", MakeFn(context, &ReturnNoopCleanup, undef));
        return wins;
    }

    class HeadlessNodeHost final : public IHostPlatform {
    public:
        [[nodiscard]] bool isHeadless() const noexcept override {
            return true;
        }

        void onRuntimeAttached(JsRuntimeState&              state,
                               v8::Isolate*                 isolate,
                               const v8::Local<v8::Context> context) override {
            if (state.mElectron.IsEmpty() && state.mEsmLoader) {
                const v8::TryCatch   tryCatch(isolate);
                v8::Local<v8::Value> stubVal;
                if (state.mEsmLoader->loadSdkBuiltinSync(context, "electron").ToLocal(&stubVal) && stubVal->IsObject()) {
                    state.mElectron.Reset(isolate, stubVal.As<v8::Object>());
                }
            }
            {
                std::lock_guard lock(state.mMutex);
                state.mHeadlessReady = true;
            }
            std::error_code ec;
            const auto      debugScript = state.mCoreDir / "framework" / "clovernt-debug.cjs";
            if (std::filesystem::is_regular_file(debugScript, ec) && !ec) {
                const v8::TryCatch   tryCatch(isolate);
                v8::Local<v8::Value> exported;
                if (state.requireModule(context, debugScript.string()).ToLocal(&exported)) {
                    if (exported->IsObject()) {
                        if (const auto shutdownVal = GetProperty(context, exported.As<v8::Object>(), "shutdown");
                            !shutdownVal.IsEmpty() && shutdownVal->IsFunction()) {
                            std::lock_guard lock(state.mMutex);
                            state.mHeadlessDebugShutdown.Reset(isolate, shutdownVal.As<v8::Function>());
                        }
                    }
                } else {
                    JsRuntimeState::logger().error("clovernt-debug.cjs failed to load: {}",
                                                   DescribeException(isolate, context, tryCatch));
                }
            }
        }

        [[nodiscard]] bool onModuleLoaded(JsRuntimeState&,
                                          v8::Isolate*,
                                          v8::Local<v8::Context>,
                                          std::string_view,
                                          v8::Local<v8::Object>) override {
            return false;
        }

        void onBeforeDetach(JsRuntimeState& state, v8::Isolate* isolate, const v8::Local<v8::Context> context) override {
            if (!state.mHeadlessDebugShutdown.IsEmpty()) {
                const v8::TryCatch tryCatch(isolate);
                (void) state.mHeadlessDebugShutdown.Get(isolate)->Call(context, v8::Undefined(isolate), 0, nullptr);
                state.mHeadlessDebugShutdown.Reset();
            }
        }

        void reloadWindows(const JsRuntimeState&) const override {}

        [[nodiscard]] bool hasFrameworkPreload(const JsRuntimeState&) const noexcept override {
            return false;
        }

        void attachGlobalExtensions(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> context,
                                    const v8::Local<v8::Object>  cloverGlobal) const override {
            SetProperty(context, cloverGlobal, "ipc", MakeHeadlessIpcStub(isolate, context));
            SetProperty(context, cloverGlobal, "windows", MakeHeadlessWindowsStub(isolate, context));
        }

        void attachContextExtensions(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> context,
                                     const v8::Local<v8::Object>  ctxObj) const override {
            SetProperty(context, ctxObj, "ipc", MakeHeadlessIpcStub(isolate, context));
            SetProperty(context, ctxObj, "windows", MakeHeadlessWindowsStub(isolate, context));
        }
    };

} // namespace

auto CreateHostPlatform() -> std::unique_ptr<IHostPlatform> {
    return std::make_unique<HeadlessNodeHost>();
}

} // namespace CloverNT::Core::JsHost
