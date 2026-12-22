#pragma once

#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <memory>
#include <string_view>

namespace CloverNT::Core::JsHost {

class JsRuntime;
struct JsRuntimeState;

class IHostPlatform {
public:
    virtual ~IHostPlatform() = default;

    [[nodiscard]] virtual bool isHeadless() const noexcept = 0;

    virtual void onRuntimeAttached(JsRuntimeState& state, v8::Isolate* isolate, v8::Local<v8::Context> context) = 0;

    [[nodiscard]] virtual bool onModuleLoaded(JsRuntimeState&        state,
                                              v8::Isolate*           isolate,
                                              v8::Local<v8::Context> context,
                                              std::string_view       request,
                                              v8::Local<v8::Object>  exports) = 0;

    virtual void onBeforeDetach(JsRuntimeState& state, v8::Isolate* isolate, v8::Local<v8::Context> context) = 0;

    virtual void reloadWindows(const JsRuntimeState& state) const = 0;

    [[nodiscard]] virtual bool hasFrameworkPreload(const JsRuntimeState& state) const noexcept = 0;

    virtual void attachGlobalExtensions(v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Object>) const {}

    virtual void attachContextExtensions(v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Object>) const {}
};

[[nodiscard]] auto CreateHostPlatform() -> std::unique_ptr<IHostPlatform>;

} // namespace CloverNT::Core::JsHost
