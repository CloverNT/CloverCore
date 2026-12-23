#pragma once

#include <CloverNT/Core/Bindings/BridgeBinding.hpp>
#include <CloverNT/Core/Bindings/EventBinding.hpp>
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
