#pragma once

#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace CloverNT::Core::JsHost {

using ModuleObserverId     = std::uint64_t;
using ModuleLoadedCallback = std::function<void(v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Object>)>;

class ModuleResolver {
public:
    static void install(JsRuntimeState& state);

    [[nodiscard]] static auto addModuleObserver(std::string matchName, ModuleLoadedCallback observer)
            -> ModuleObserverId;
    static void               removeModuleObserver(ModuleObserverId id) noexcept;
    static void               clearModuleObserversForName(std::string_view matchName) noexcept;

    [[nodiscard]] static auto resolveBuiltinToDiskPath(const JsRuntimeState& state, std::string_view spec)
            -> std::filesystem::path;
    [[nodiscard]] static auto fileUrlOrPathToPath(std::string_view raw) -> std::filesystem::path;

private:
    static void onResolveFilename(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onModuleLoad(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onProcessDlopen(const v8::FunctionCallbackInfo<v8::Value>& args);
};

} // namespace CloverNT::Core::JsHost
