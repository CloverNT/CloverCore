#pragma once

#include <CloverNT/Core/Bindings/BridgeBinding.hpp>
#include <CloverNT/Core/Bindings/CommandBinding.hpp>
#include <CloverNT/Core/Bindings/EventBinding.hpp>
#include <CloverNT/Core/Bindings/JsHookBinding.hpp>
#include <CloverNT/Core/Bindings/PacketBinding.hpp>
#include <CloverNT/Core/Bindings/RuntimeBinding.hpp>
#include <CloverNT/Core/Bindings/StorageBinding.hpp>
#include <CloverNT/Core/Nt/Bindings/NtModuleBindings.hpp>

#include <tuple>

namespace CloverNT::Core::Bindings {

inline constexpr auto kCoreModuleMembers = Alka::members(Alka::enumType<LogLevel>(),
                                                         Alka::enumType<Event::EventPriority>(),
                                                         Alka::type<Host::EnvironmentInfo>,
                                                         Alka::type<JsLogger>,
                                                         Alka::type<PluginManagerApi>,
                                                         Alka::type<EventsApi>,
                                                         Alka::type<CommandParamSchemaDto>,
                                                         Alka::type<CommandFlagSchemaDto>,
                                                         Alka::type<CommandOverloadMetaDto>,
                                                         Alka::type<CommandMetaDto>,
                                                         Alka::type<CommandOriginInputDto>,
                                                         Alka::type<CommandOutputEntryDto>,
                                                         Alka::type<CommandExecutionResultDto>,
                                                         Alka::type<CommandCompletionDto>,
                                                         Alka::type<CommandErrorReplyConfigDto>,
                                                         Alka::type<CommandConfigDto>,
                                                         Alka::type<CommandOverloadInputDto>,
                                                         Alka::type<JsCommandOutput>,
                                                         Alka::type<CommandsApi>,
                                                         Alka::type<BridgeExposeOptionsDto>,
                                                         Alka::type<BridgeHandleOptionsDto>,
                                                         Alka::type<BridgeStreamOptionsDto>,
                                                         Alka::type<BridgeSharedMemoryOptionsDto>,
                                                         Alka::type<BridgePeerApi>,
                                                         Alka::type<BridgeApi>,
                                                         Alka::type<JsHookStatusDto>,
                                                         Alka::type<JsHookFunctionDto>,
                                                         Alka::type<JsHookInspectDto>,
                                                         Alka::type<JsHookOptionsDto>,
                                                         Alka::type<JsHookHandleApi>,
                                                         Alka::type<JsHookApi>,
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
