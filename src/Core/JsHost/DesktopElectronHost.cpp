#include <CloverNT/Core/JsHost/Electron.hpp>
#include <CloverNT/Core/JsHost/HostPlatform.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>
#include <CloverNT/Core/JsHost/Lifecycle.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <filesystem>
#include <memory>
#include <string_view>
#include <system_error>

namespace CloverNT::Core::JsHost {
namespace {

    class DesktopElectronHost final : public IHostPlatform {
    public:
        [[nodiscard]] bool isHeadless() const noexcept override {
            return false;
        }

        void onRuntimeAttached(JsRuntimeState&, v8::Isolate*, v8::Local<v8::Context>) override {}

        [[nodiscard]] bool onModuleLoaded(JsRuntimeState& state,
                                          v8::Isolate*,
                                          const v8::Local<v8::Context> context,
                                          const std::string_view       request,
                                          const v8::Local<v8::Object>  exports) override {
            if (!state.mElectronReady && request == "electron") {
                if (const auto appVal = GetProperty(context, exports, "app"); !appVal.IsEmpty() && appVal->IsObject()) {
                    ElectronRuntime::onElectronReady(state, exports);
                }
                return true;
            }
            return false;
        }

        void
        onBeforeDetach(JsRuntimeState& state, v8::Isolate* isolate, const v8::Local<v8::Context> context) override {
            if (CloverContext::isShuttingDown()) {
                return;
            }
            if (!state.mIpcMain.IsEmpty()) {
                const auto ipc = state.mIpcMain.Get(isolate);
                if (!state.mRendererLogListener.IsEmpty()) {
                    InvokeMethod(context,
                                 ipc,
                                 "removeListener",
                                 {V8Str(isolate, "clovernt:log"), state.mRendererLogListener.Get(isolate)});
                }
                if (state.mRendererEntriesHandled) {
                    InvokeMethod(context, ipc, "removeHandler", {V8Str(isolate, "clovernt:renderer-entries")});
                }
            }
            if (!state.mApp.IsEmpty()) {
                const auto app = state.mApp.Get(isolate);
                if (!state.mSessionCreatedListener.IsEmpty()) {
                    InvokeMethod(context,
                                 app,
                                 "removeListener",
                                 {V8Str(isolate, "session-created"), state.mSessionCreatedListener.Get(isolate)});
                }
                if (!state.mAppQuitListener.IsEmpty()) {
                    InvokeMethod(context,
                                 app,
                                 "removeListener",
                                 {V8Str(isolate, "quit"), state.mAppQuitListener.Get(isolate)});
                }
            }
            for (const auto& entry: state.mSessions) {
                if (entry && !entry->weakSession.IsEmpty()) {
                    JsRuntimeState::unregisterPreloadOn(context, entry->weakSession.Get(isolate), "clovernt-framework");
                }
            }
            for (const auto& mux: state.mHeadersMuxes) {
                if (mux && !mux->webRequest.IsEmpty()) {
                    InvokeMethod(context, mux->webRequest.Get(isolate), "onHeadersReceived", {v8::Null(isolate)});
                }
            }
        }

        void reloadWindows(const JsRuntimeState& state) const override {
            v8::Isolate* isolate = state.mIsolate;
            if (isolate == nullptr || state.mElectron.IsEmpty()) {
                return;
            }
            const v8::Isolate::Scope isolateScope(isolate);
            const v8::HandleScope    handleScope(isolate);
            const auto               context = state.mContext.Get(isolate);
            const v8::Context::Scope contextScope(context);
            const v8::TryCatch       tryCatch(isolate);
            const auto               webContentsVal = GetProperty(context, state.mElectron.Get(isolate), "webContents");
            if (webContentsVal.IsEmpty() || !webContentsVal->IsObject()) {
                return;
            }
            const auto           webContents = webContentsVal.As<v8::Object>();
            const auto           getAllVal   = GetProperty(context, webContents, "getAllWebContents");
            v8::Local<v8::Value> allVal;
            if (getAllVal.IsEmpty() || !getAllVal->IsFunction() ||
                !getAllVal.As<v8::Function>()->Call(context, webContents, 0, nullptr).ToLocal(&allVal) ||
                !allVal->IsArray()) {
                return;
            }
            const auto all = allVal.As<v8::Array>();
            for (std::uint32_t i = 0; i < all->Length(); ++i) {
                v8::Local<v8::Value> wcVal;
                if (!all->Get(context, i).ToLocal(&wcVal) || !wcVal->IsObject()) {
                    continue;
                }
                const auto           wc         = wcVal.As<v8::Object>();
                const auto           getTypeVal = GetProperty(context, wc, "getType");
                v8::Local<v8::Value> typeVal;
                if (getTypeVal.IsEmpty() || !getTypeVal->IsFunction() ||
                    !getTypeVal.As<v8::Function>()->Call(context, wc, 0, nullptr).ToLocal(&typeVal)) {
                    continue;
                }
                if (ToUtf8(isolate, typeVal) == "window") {
                    InvokeMethod(context, wc, "reload", {});
                }
            }
        }

        [[nodiscard]] bool hasFrameworkPreload(const JsRuntimeState& state) const noexcept override {
            std::error_code ec;
            return !state.mCoreDir.empty() &&
                   std::filesystem::is_regular_file(state.mCoreDir / "framework" / "clovernt-preload.cjs", ec) && !ec;
        }
    };

} // namespace

auto CreateHostPlatform() -> std::unique_ptr<IHostPlatform> {
    return std::make_unique<DesktopElectronHost>();
}

} // namespace CloverNT::Core::JsHost
