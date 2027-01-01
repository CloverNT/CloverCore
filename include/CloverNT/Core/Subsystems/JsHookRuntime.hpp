#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/JsHook/BytecodeRewriter.hpp>
#include <CloverNT/Core/JsHook/FunctionTrampoline.hpp>
#include <CloverNT/Core/JsHook/IgnitionIr.hpp>
#include <CloverNT/Core/JsHook/IgnitionTable.hpp>
#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>
#include <CloverNT/Core/JsHook/V8Deoptimizer.hpp>
#include <CloverNT/Core/Subsystems/ISubsystem.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Subsystems {

struct JsHookRuntimeStatus {
    bool        ready{false};
    bool        compilerHooked{false};
    bool        completeSizeTable{false};
    std::size_t calibratedSemantics{0};
    std::size_t trackedScripts{0};
    std::size_t hookedSfis{0};
    std::size_t activeDetours{0};
    std::size_t activePatches{0};
    std::size_t activeWatches{0};
    std::string abiSummary;
};

class CloverNT_TYPE_VISIBLE JsHookRuntime final : public ISubsystem {
public:
    using ResourceId = std::uint64_t;

    JsHookRuntime();
    ~JsHookRuntime() override;

    JsHookRuntime(const JsHookRuntime&)            = delete;
    JsHookRuntime& operator=(const JsHookRuntime&) = delete;

    [[nodiscard]] static auto Current() noexcept -> JsHookRuntime*;
    static void               SetCurrent(JsHookRuntime* instance) noexcept;

    [[nodiscard]] auto onLoad() -> Expected<void> override;
    [[nodiscard]] auto onUnload() -> Expected<void> override;
    [[nodiscard]] auto onEnable() -> Expected<void> override;
    [[nodiscard]] auto onDisable() -> Expected<void> override;

    [[nodiscard]] auto ensureAttached(v8::Isolate*           isolate,
                                      v8::Local<v8::Context> context,
                                      bool                   installCompilerHooks = true) -> Expected<void>;
    void               detachIsolate() const noexcept;

    [[nodiscard]] bool isReady() const noexcept;
    [[nodiscard]] bool isLazyCompileHooked() const noexcept;
    [[nodiscard]] bool isBaselineGuardHooked() const noexcept;
    [[nodiscard]] auto status() const -> JsHookRuntimeStatus;

    [[nodiscard]] auto discoverScripts(v8::Local<v8::Context> context) const -> std::size_t;

    [[nodiscard]] auto search(v8::Local<v8::Context> context, const JsHook::TargetQuery& query) const
            -> Expected<std::vector<JsHook::FunctionIr>>;

    [[nodiscard]] auto inspectFunction(v8::Local<v8::Context> context, v8::Local<v8::Function> fn) const
            -> Expected<JsHook::InspectReport>;
    [[nodiscard]] auto inspectQuery(v8::Local<v8::Context> context, const JsHook::TargetQuery& query) const
            -> Expected<JsHook::InspectReport>;

    [[nodiscard]] auto createInlineHook(v8::Local<v8::Context>    context,
                                        v8::Local<v8::Function>   targetFn,
                                        const JsHook::DetourSpec& spec) const -> Expected<ResourceId>;

    [[nodiscard]] auto createInlineHook(v8::Local<v8::Context>     context,
                                        const JsHook::TargetQuery& query,
                                        const JsHook::DetourSpec&  spec,
                                        bool watchFutureScripts = true) const -> Expected<ResourceId>;

    struct BatchInlineHookRequest {
        JsHook::TargetQuery query;
        JsHook::DetourSpec  spec;
        bool                watchFutureScripts{true};
    };

    [[nodiscard]] auto createInlineHooksBatch(v8::Local<v8::Context>                     context,
                                              const std::vector<BatchInlineHookRequest>& requests) const
            -> Expected<std::vector<ResourceId>>;

    [[nodiscard]] auto createBytecodePatch(v8::Local<v8::Context>   context,
                                           v8::Local<v8::Function>  targetFn,
                                           const JsHook::PatchPlan& plan) const -> Expected<ResourceId>;

    [[nodiscard]] auto createBytecodePatch(v8::Local<v8::Context>     context,
                                           const JsHook::TargetQuery& query,
                                           const JsHook::PatchPlan&   plan,
                                           bool watchFutureScripts = true) const -> Expected<ResourceId>;

    [[nodiscard]] auto enableResource(v8::Local<v8::Context> context, ResourceId id) const -> Expected<void>;
    [[nodiscard]] auto disableResource(v8::Local<v8::Context> context, ResourceId id) const -> Expected<void>;
    [[nodiscard]] auto removeResource(v8::Local<v8::Context> context, ResourceId id) const -> Expected<void>;
    [[nodiscard]] bool isResourceEnabled(ResourceId id) const noexcept;

    void clearPluginResources(std::string_view owner);
    void clearPluginResources(v8::Local<v8::Context> context, std::string_view owner) const;
    void clearContextResources(v8::Local<v8::Context> context) const;

    [[nodiscard]] auto abi() const noexcept -> const JsHook::V8AbiLayout*;
    [[nodiscard]] auto ignitionTable() const noexcept -> const JsHook::IgnitionTable*;
    [[nodiscard]] auto aliveToken() const noexcept -> std::shared_ptr<std::atomic<bool>>;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Core::Subsystems
