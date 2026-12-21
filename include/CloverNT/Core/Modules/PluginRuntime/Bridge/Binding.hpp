#pragma once
#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>

#include <atomic>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Core::Modules::bridge {

[[nodiscard]] inline auto stateOf(const v8::FunctionCallbackInfo<v8::Value>& args) -> JsRuntime::State* {
    const auto* cell = dataOf<JsRuntime::State::SelfCell>(args);
    return cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
}

[[nodiscard]] inline auto stateOf(const v8::PropertyCallbackInfo<v8::Value>& info) -> JsRuntime::State* {
    if (!info.Data()->IsExternal()) {
        return nullptr;
    }
    const auto* cell = static_cast<JsRuntime::State::SelfCell*>(info.Data().As<v8::External>()->Value());
    return cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
}

class JsPluginLoader final : public Plugin::PluginLoader {
public:
    JsPluginLoader(JsRuntime::State::SelfCell* cell, std::string id) : mCell(cell), mId(std::move(id)) {}

    [[nodiscard]] auto id() const -> std::string_view override {
        return mId;
    }
    [[nodiscard]] auto load(const std::string_view name) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderLifecycle(mId, JsRuntime::State::LifecycleOp::Load, name)
                                : jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto unload(const std::string_view name) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderLifecycle(mId, JsRuntime::State::LifecycleOp::Unload, name)
                                : jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto reload(const std::string_view name) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderLifecycle(mId, JsRuntime::State::LifecycleOp::Reload, name)
                                : jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] bool supportsSubPlugin() const noexcept override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr && state->loaderSupportsSubPlugin(mId);
    }
    [[nodiscard]] auto loadUnit(Plugin::PluginUnitDescriptor const& unit) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderUnitLifecycle(mId, JsRuntime::State::LifecycleOp::Load, unit)
                                : jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto unloadUnit(Plugin::PluginUnitDescriptor const& unit) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderUnitLifecycle(mId, JsRuntime::State::LifecycleOp::Unload, unit)
                                : jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto reloadUnit(Plugin::PluginUnitDescriptor const& unit) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderUnitLifecycle(mId, JsRuntime::State::LifecycleOp::Reload, unit)
                                : jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }

private:
    JsRuntime::State::SelfCell* mCell{};
    std::string                 mId;
};

class Logger {
public:
    static void               factory(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void               sink(const v8::FunctionCallbackInfo<v8::Value>& args);
    [[nodiscard]] static auto create(JsRuntime::State& state, v8::Local<v8::Context> context, const std::string& scope)
            -> v8::Local<v8::Value>;
};

class PluginManager {
public:
    [[nodiscard]] static v8::Local<v8::Value> instance(JsRuntime::State& state, v8::Local<v8::Context> context);
};

class LinkedBinding {
public:
    static void registerBinding(v8::Local<v8::Object>  exports,
                                v8::Local<v8::Value>   module,
                                v8::Local<v8::Context> context,
                                void*                  priv);

private:
    static void runEventLoopOnce(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void getGuardLocked(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setGuardLocked(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void bridgeInvoke(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void bridgeInvokeWire(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void bridgeSubscribe(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void bridgeUnsubscribe(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setBridgeStreamSink(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void bridgeGet(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void inspectBridge(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void inspectEvents(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setLogSink(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void getRecentLogs(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void listLoggers(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setLoggerLevel(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void getActiveJsUnits(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setLifecycleHook(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void setContextDecorator(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void resolveCallerOwner(const v8::FunctionCallbackInfo<v8::Value>& args);
};

[[nodiscard]] auto makeNoopCleanupFn(v8::Local<v8::Context> context) -> v8::Local<v8::Function>;
[[nodiscard]] auto makeHeadlessIpcStub(v8::Local<v8::Context> context) -> v8::Local<v8::Object>;
[[nodiscard]] auto makeHeadlessWindowsStub(v8::Local<v8::Context> context) -> v8::Local<v8::Object>;

class Deasync {
public:
    [[nodiscard]] static auto create(const JsRuntime::State& state, v8::Local<v8::Context> context)
            -> v8::Local<v8::Object>;

private:
    static void loopWhile(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void await(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void awaitOnOk(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void awaitOnErr(const v8::FunctionCallbackInfo<v8::Value>& args);
};

class Clovernt {
public:
    static void               install(JsRuntime::State& state);
    [[nodiscard]] static auto create(JsRuntime::State& state, v8::Local<v8::Context> context) -> v8::Local<v8::Object>;

private:
    static void storage(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void sqlite(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void config(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void load(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void unload(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void reload(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void enable(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void disable(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void isDisabled(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void rescan(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void registerLoader(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void unregisterLoader(const v8::FunctionCallbackInfo<v8::Value>& args);
};

void pluginsGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);
void eventsGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);
void bridgeGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);

} // namespace CloverNT::Core::Modules::bridge
