#pragma once
#include <CloverNT/Core/Bindings/BridgeBinding.hpp>
#include <CloverNT/Core/Bindings/EventBinding.hpp>
#include <CloverNT/Core/Bindings/PacketBinding.hpp>
#include <CloverNT/Core/Bindings/RuntimeBinding.hpp>
#include <CloverNT/Core/Bindings/StorageBinding.hpp>
#include <CloverNT/Core/Nt/Bindings/NtModuleBindings.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <tuple>

namespace CloverNT::Core::Bindings {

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
[[nodiscard]] auto MintPacket(v8::Local<v8::Context> context, JsHost::JsRuntimeState& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintNtClient(v8::Local<v8::Context> context, JsHost::JsRuntimeState& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto MintStorage(v8::Local<v8::Context>                   context,
                               JsHost::JsRuntimeState&                  state,
                               const std::string&                       pluginName,
                               const CloverNT::Storage::StorageOptions& options = {}) -> v8::Local<v8::Value>;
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

inline constexpr auto kCoreModuleMembers = Alka::members(Alka::enumType<LogLevel>(),
                                                         Alka::enumType<Event::EventPriority>(),
                                                         Alka::type<Host::EnvironmentInfo>,
                                                         Alka::type<JsLogger>,
                                                         Alka::type<PluginManagerApi>,
                                                         Alka::type<EventsApi>,
                                                         Alka::type<BridgeExposeOptionsDto>,
                                                         Alka::type<BridgeHandleOptionsDto>,
                                                         Alka::type<BridgeStreamOptionsDto>,
                                                         Alka::type<BridgeSharedMemoryOptionsDto>,
                                                         Alka::type<BridgePeerApi>,
                                                         Alka::type<BridgeApi>,
                                                         Alka::type<PacketApi>,
                                                         Alka::type<StorageOpenOptionsDto>,
                                                         Alka::type<StorageSortFieldDto>,
                                                         Alka::type<StorageFindOptionsDto>,
                                                         Alka::type<StorageIndexOptionsDto>,
                                                         Alka::type<StorageIndexInfoDto>,
                                                         Alka::type<StorageUpdateResultDto>,
                                                         Alka::type<SqliteRunResultDto>,
                                                         Alka::type<StorageCollectionApi>,
                                                         Alka::type<SqliteDatabaseApi>,
                                                         Alka::type<PluginStorageApi>,
                                                         Alka::type<PluginConfigApi>,
                                                         Alka::type<JsEventControl>,
                                                         Alka::type<PluginListDto>,
                                                         Alka::type<PluginScanDto>,
                                                         Alka::type<PluginActionResultDto>,
                                                         Alka::type<GuardSetResultDto>,
                                                         Alka::type<PluginUnitDescriptorDto>,
                                                         Alka::type<PluginLifecycleResultDto>,
                                                         Alka::type<PluginLoaderConfigDto>,
                                                         Alka::type<Event::DllLoadInfo>);

struct CloverntModule {};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CloverntModule> : Module<"clovernt"> {
    static constexpr auto doc = "CloverNT plugin runtime API.";
    static constexpr auto members =
            std::tuple_cat(CloverNT::Core::Bindings::kCoreModuleMembers, CloverNT::Core::Bindings::kNtModuleMembers);
};
