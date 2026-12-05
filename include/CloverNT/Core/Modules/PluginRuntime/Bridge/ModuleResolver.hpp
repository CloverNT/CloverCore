#pragma once
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>

#include <functional>

namespace CloverNT::Core::Modules::bridge {

class ModuleResolver {
public:
    using WrapperLoadedCallback = std::function<void(v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Object>)>;

    static void install(JsRuntime::State& state);
    static void setWrapperObserver(WrapperLoadedCallback observer);

    [[nodiscard]] static auto buildHeadlessElectronStub(v8::Isolate* isolate, v8::Local<v8::Context> context)
            -> v8::Local<v8::Object>;

private:
    static void onModuleLoad(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onProcessDlopen(const v8::FunctionCallbackInfo<v8::Value>& args);
};

} // namespace CloverNT::Core::Modules::bridge
