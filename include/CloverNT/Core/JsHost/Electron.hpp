#pragma once

#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>

namespace CloverNT::Core::JsHost {

class ElectronRuntime {
public:
    static void installDetection(JsRuntimeState& state);
    static void onElectronReady(JsRuntimeState& state, v8::Local<v8::Object> electron);

private:
    static void onSessionCreated(JsRuntimeState& state, v8::Local<v8::Object> session);
    static void registerShutdownHook(JsRuntimeState& state);

    static void onAppQuitEvent(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void rendererEntries(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void rendererLog(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void sessionCreated(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void whenReady(const v8::FunctionCallbackInfo<v8::Value>& args);
};

} // namespace CloverNT::Core::JsHost
