#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/JsHook/IgnitionTable.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>
#include <CloverNT/Core/JsHook/V8Deoptimizer.hpp>

#include <functional>
#include <memory>

namespace CloverNT::Core::JsHook {

class V8RuntimeIntercept {
public:
    using LazyCompiledCallback =
            std::function<bool(v8::Isolate*, v8::internal::Address fnAddr, v8::internal::Address sfiAddr)>;
    using LazyScriptFilterCallback = std::function<bool(std::int32_t scriptId)>;

    V8RuntimeIntercept();
    ~V8RuntimeIntercept();

    V8RuntimeIntercept(const V8RuntimeIntercept&)            = delete;
    V8RuntimeIntercept& operator=(const V8RuntimeIntercept&) = delete;

    [[nodiscard]] auto attach(v8::Isolate*             isolate,
                              v8::Local<v8::Context>   context,
                              const V8AbiLayout*       abi,
                              V8Deoptimizer*           deoptimizer,
                              const IgnitionTable*     table,
                              LazyScriptFilterCallback shouldInspectScript,
                              LazyCompiledCallback     onLazyCompiled) -> Expected<void>;
    void               detach() noexcept;

    [[nodiscard]] bool isCompileLazyHooked() const noexcept;
    [[nodiscard]] bool isInstallBaselineHooked() const noexcept;
    [[nodiscard]] bool isJumpLoopInterruptHooked() const noexcept;

    [[nodiscard]] bool
    compileLazyFunction(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Function> fn) const;
    [[nodiscard]] bool
    compileLazySfi(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::internal::Address sfi) const;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Core::JsHook
