#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace CloverNT::Core::JsHook {

class ScriptCapture {
public:
    using ScriptCompiledCallback =
            std::function<void(v8::Isolate*, v8::internal::Address scriptAddr, v8::Local<v8::Context> ownerCtx)>;

    class SuppressScope {
    public:
        SuppressScope() noexcept;
        ~SuppressScope() noexcept;
        SuppressScope(const SuppressScope&)            = delete;
        SuppressScope& operator=(const SuppressScope&) = delete;
    };

    ScriptCapture();
    ~ScriptCapture();

    ScriptCapture(const ScriptCapture&)            = delete;
    ScriptCapture& operator=(const ScriptCapture&) = delete;

    [[nodiscard]] auto installCompilerHooks() -> Expected<void>;
    void               uninstallCompilerHooks() const noexcept;

    [[nodiscard]] bool isCompilerHooked() const noexcept;

    void attachIsolate(v8::Isolate* isolate, const V8AbiLayout* abi, ScriptCompiledCallback onCompiled);

    static void detachIsolate(v8::Isolate* isolate) noexcept;
    static void trackScript(v8::Isolate*           isolate,
                            v8::internal::Address  scriptAddr,
                            v8::Local<v8::Context> ownerContext = {},
                            bool                   notify       = true);
    static void
    trackFunction(v8::Isolate* isolate, v8::Local<v8::Function> fn, v8::Local<v8::Context> ownerContext = {});
    static void trackUnboundScript(v8::Isolate*                 isolate,
                                   v8::Local<v8::UnboundScript> unbound,
                                   v8::Local<v8::Context>       ownerContext = {});

    [[nodiscard]] static auto snapshotLiveScripts(v8::Isolate* isolate, v8::Local<v8::Context> filterContext = {})
            -> std::vector<v8::internal::Address>;
    [[nodiscard]] static auto
    collectAllSfis(v8::Isolate* isolate, const V8AbiLayout& abi, v8::Local<v8::Context> filterContext = {})
            -> std::vector<v8::internal::Address>;
    [[nodiscard]] static auto collectSfisFromScript(const V8AbiLayout& abi, v8::internal::Address scriptAddr)
            -> std::vector<v8::internal::Address>;
    static void collectSfisFromScriptInto(const V8AbiLayout&                  abi,
                                          v8::internal::Address               scriptAddr,
                                          std::vector<v8::internal::Address>& out) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

[[nodiscard]] auto EvalEagerScript(v8::Isolate* isolate, v8::Local<v8::Context> context, std::string_view sourceUtf8)
        -> v8::MaybeLocal<v8::Value>;

} // namespace CloverNT::Core::JsHook
