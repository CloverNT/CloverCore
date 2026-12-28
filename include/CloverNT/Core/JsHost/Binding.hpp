#pragma once

#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <atomic>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Core::JsHost {

[[nodiscard]] inline auto StateOf(const v8::FunctionCallbackInfo<v8::Value>& args) -> JsRuntimeState* {
    const auto* cell = DataOf<JsRuntimeState::SelfCell>(args);
    return cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
}

[[nodiscard]] inline auto StateOf(const v8::PropertyCallbackInfo<v8::Value>& info) -> JsRuntimeState* {
    if (!info.Data()->IsExternal()) {
        return nullptr;
    }
    const auto* cell = static_cast<JsRuntimeState::SelfCell*>(info.Data().As<v8::External>()->Value());
    return cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
}

class JsPluginLoader final : public Plugin::PluginLoader {
public:
    JsPluginLoader(JsRuntimeState::SelfCell* cell, std::string id) : mCell(cell), mId(std::move(id)) {}

    [[nodiscard]] auto id() const -> std::string_view override {
        return mId;
    }
    [[nodiscard]] auto load(const std::string_view name) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderLifecycle(mId, JsRuntimeState::LifecycleOp::Load, name)
                                : MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto unload(const std::string_view name) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderLifecycle(mId, JsRuntimeState::LifecycleOp::Unload, name)
                                : MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto reload(const std::string_view name) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderLifecycle(mId, JsRuntimeState::LifecycleOp::Reload, name)
                                : MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] bool supportsSubPlugin() const noexcept override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr && state->loaderSupportsSubPlugin(mId);
    }
    [[nodiscard]] auto loadUnit(Plugin::PluginUnitDescriptor const& unit) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderUnitLifecycle(mId, JsRuntimeState::LifecycleOp::Load, unit)
                                : MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto unloadUnit(Plugin::PluginUnitDescriptor const& unit) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderUnitLifecycle(mId, JsRuntimeState::LifecycleOp::Unload, unit)
                                : MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    [[nodiscard]] auto reloadUnit(Plugin::PluginUnitDescriptor const& unit) -> Expected<void> override {
        const auto* state = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
        return state != nullptr ? state->loaderUnitLifecycle(mId, JsRuntimeState::LifecycleOp::Reload, unit)
                                : MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }

private:
    JsRuntimeState::SelfCell* mCell{};
    std::string               mId;
};

class LoggerBridge {
public:
    static void               factory(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void               sink(const v8::FunctionCallbackInfo<v8::Value>& args);
    [[nodiscard]] static auto create(JsRuntimeState& state, v8::Local<v8::Context> context, const std::string& scope)
            -> v8::Local<v8::Value>;
};

class PluginManagerBridge {
public:
    [[nodiscard]] static auto instance(JsRuntimeState& state, v8::Local<v8::Context> context) -> v8::Local<v8::Value>;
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
    static void commandsForOwner(const v8::FunctionCallbackInfo<v8::Value>& args);
};

[[nodiscard]] auto MakeNoopCleanupFn(v8::Local<v8::Context> context) -> v8::Local<v8::Function>;

class Deasync {
public:
    [[nodiscard]] static auto create(const JsRuntimeState& state, v8::Local<v8::Context> context)
            -> v8::Local<v8::Object>;

private:
    static void loopWhile(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void await(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void awaitOnOk(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void awaitOnErr(const v8::FunctionCallbackInfo<v8::Value>& args);
};

class CloverntGlobal {
public:
    static void               install(JsRuntimeState& state);
    [[nodiscard]] static auto create(JsRuntimeState& state, v8::Local<v8::Context> context) -> v8::Local<v8::Object>;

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

void PluginsGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);
void EventsGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);
void BridgeGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);
void CommandsGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);
void JsHookGetter(v8::Local<v8::Name> property, const v8::PropertyCallbackInfo<v8::Value>& info);

} // namespace CloverNT::Core::JsHost
