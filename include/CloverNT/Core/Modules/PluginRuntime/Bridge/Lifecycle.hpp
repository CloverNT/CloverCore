#pragma once
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Plugin {
class JsPlugin;
} // namespace CloverNT::Plugin

namespace CloverNT::Core::Modules::bridge {

class CloverContext {
public:
    [[nodiscard]] static auto create(JsRuntime::State&                 state,
                                     v8::Local<v8::Context>            context,
                                     JsRuntime::State::JsPluginRecord& record) -> v8::Local<v8::Object>;

    static void runDisposers(JsRuntime::State&                 state,
                             v8::Local<v8::Context>            context,
                             JsRuntime::State::JsPluginRecord& record,
                             std::vector<std::string>&         errors);

    static void invalidateBindings(JsRuntime::State& state, const JsRuntime::State::JsPluginRecord* record);

    static void               setShuttingDown(bool value);
    [[nodiscard]] static bool isShuttingDown() noexcept;

private:
    [[nodiscard]] static auto liveBinding(const v8::FunctionCallbackInfo<v8::Value>& args)
            -> JsRuntime::State::PluginBinding*;
    [[nodiscard]] static auto pushListenerDisposer(JsRuntime::State::PluginBinding* binding,
                                                   v8::Isolate*                     isolate,
                                                   v8::Local<v8::Object>            target,
                                                   const std::string&               key,
                                                   v8::Local<v8::Function>          listener) -> std::uint64_t;

    static void appOn(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void ipcOn(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void ipcHandle(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onHeadersReceived(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setTimer(const v8::FunctionCallbackInfo<v8::Value>& args, bool interval);
    static void setTimeout(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setInterval(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void config(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void openStorage(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void sqlite(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onReady(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onUnload(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void registerDisposer(const v8::FunctionCallbackInfo<v8::Value>& args);
};

class PluginLifecycle {
public:
    [[nodiscard]] static auto
    load(JsRuntime::State& state, const Plugin::JsPlugin& plugin, std::uint64_t preservedLoadSeq = 0) -> Expected<void>;
    [[nodiscard]] static auto unload(JsRuntime::State& state, std::string_view name) -> Expected<void>;
    [[nodiscard]] static auto reload(JsRuntime::State& state, std::string_view name) -> Expected<void>;

    [[nodiscard]] static auto activateLoadedModule(JsRuntime::State&                 state,
                                                   v8::Local<v8::Context>            context,
                                                   JsRuntime::State::JsPluginRecord& record,
                                                   v8::Local<v8::Value>              exports) -> Expected<void>;

private:
    static void
    purgeCache(JsRuntime::State& state, v8::Local<v8::Context> context, const JsRuntime::State::JsPluginRecord& record);
    static void onAsyncModuleFulfilled(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onAsyncModuleRejected(const v8::FunctionCallbackInfo<v8::Value>& args);
};

} // namespace CloverNT::Core::Modules::bridge
