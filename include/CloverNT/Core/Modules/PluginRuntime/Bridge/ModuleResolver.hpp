#pragma once
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>

#include <filesystem>
#include <functional>
#include <string_view>

namespace CloverNT::Core::Modules::bridge {

class ModuleResolver {
public:
    using WrapperLoadedCallback = std::function<void(v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Object>)>;

    static void install(JsRuntime::State& state);
    static void setWrapperObserver(WrapperLoadedCallback observer);

    [[nodiscard]] static auto resolveBuiltinToDiskPath(const JsRuntime::State& state, std::string_view spec)
            -> std::filesystem::path;
    [[nodiscard]] static auto fileUrlOrPathToPath(std::string_view raw) -> std::filesystem::path;

private:
    static void installEsmHooks(JsRuntime::State&      state,
                                v8::Isolate*           isolate,
                                v8::Local<v8::Context> context,
                                v8::Local<v8::Object>  moduleBuiltin);
    static void onResolveFilename(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onModuleLoad(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onProcessDlopen(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onResolveBuiltinHook(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onInspectFileUrlHook(const v8::FunctionCallbackInfo<v8::Value>& args);
};

} // namespace CloverNT::Core::Modules::bridge
