#pragma once

#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace CloverNT::Core::JsHost {
struct JsRuntimeState;
} // namespace CloverNT::Core::JsHost

namespace CloverNT::Core::Bindings {

class BridgePeerApi;

void EnsureAlkaClasses(v8::Isolate* isolate);

[[nodiscard]] auto MintHostEnv(v8::Local<v8::Context> context, const JsHost::JsRuntimeState& state)
        -> v8::Local<v8::Value>;
[[nodiscard]] auto MintPluginManager(v8::Local<v8::Context> context, JsHost::JsRuntimeState& state)
        -> v8::Local<v8::Value>;
[[nodiscard]] auto MintLogger(v8::Local<v8::Context> context, JsHost::JsRuntimeState& state, const std::string& scope)
        -> v8::Local<v8::Value>;
[[nodiscard]] auto MintEvents(v8::Local<v8::Context>  context,
                              JsHost::JsRuntimeState& state,
                              const std::string&      ownerName) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintBridge(v8::Local<v8::Context>  context,
                              JsHost::JsRuntimeState& state,
                              const std::string&      ownerName) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintCommands(v8::Local<v8::Context>  context,
                                JsHost::JsRuntimeState& state,
                                const std::string&      ownerName) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintJsHook(v8::Local<v8::Context>  context,
                              JsHost::JsRuntimeState& state,
                              const std::string&      ownerName) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintPacket(v8::Local<v8::Context> context, JsHost::JsRuntimeState& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintNtClient(v8::Local<v8::Context> context, JsHost::JsRuntimeState& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintStorage(v8::Local<v8::Context>                     context,
                               JsHost::JsRuntimeState&                    state,
                               const std::string&                         pluginName,
                               const ::CloverNT::Storage::StorageOptions& options = {}) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintSqlite(v8::Local<v8::Context>  context,
                              JsHost::JsRuntimeState& state,
                              const std::string&      pluginName,
                              const std::string&      filename = {},
                              bool                    readOnly = false) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintConfig(v8::Local<v8::Context>                     context,
                              JsHost::JsRuntimeState&                    state,
                              const std::string&                         pluginName,
                              const std::optional<Reflect::BridgeValue>& defaults = std::nullopt)
        -> v8::Local<v8::Value>;

[[nodiscard]] auto AcquireBridgePeer(JsHost::JsRuntimeState* state,
                                     const std::string&      callerOwner,
                                     std::string             targetPlugin) -> BridgePeerApi*;

void EvictPluginBindings(JsHost::JsRuntimeState& state, v8::Isolate* isolate, std::string_view logicalPlugin);
void ClearBindings(JsHost::JsRuntimeState& state);

} // namespace CloverNT::Core::Bindings
