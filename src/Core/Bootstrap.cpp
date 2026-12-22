#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Bootstrap.hpp>
#include <CloverNT/Core/JsHost/JsRuntime.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Platform/DllEventSource.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

namespace CloverNT::Core::Bootstrap {
namespace {

    auto RegisterCoreSubsystems(Subsystems::SubsystemManager& manager) -> Expected<void> {
        if (auto r = manager.registerSubsystem<Subsystems::EventRuntime>("EventRuntime", "CloverNT event bus."); !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Subsystems::BridgeRuntime>(
                    "BridgeRuntime",
                    "Manage CloverNT cross-language bridge, streams, and shared memory.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Subsystems::HookRuntime>(
                    "HookRuntime",
                    "Manage CloverNT memory hooks and patches.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Nt::NtSubsystem>(
                    "NtSubsystem",
                    "QQNT session bridge, event router, callback correlator, packet adapter, and async IO pool.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime, Subsystems::BridgeRuntime>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Plugin::PluginRuntime>(
                    "PluginRuntime",
                    "Load and unload CloverNT native, JS/TS plugins.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime,
                                              Subsystems::BridgeRuntime,
                                              Subsystems::HookRuntime,
                                              Nt::NtSubsystem>());
            !r) {
            return r;
        }
        return {};
    }

    auto EnableCoreRuntimes(Subsystems::SubsystemManager& manager) -> Expected<void> {
        if (auto r = manager.enableSubsystem<Subsystems::EventRuntime>(); !r) {
            return r;
        }
        if (auto r = manager.enableSubsystem<Subsystems::BridgeRuntime>(); !r) {
            return r;
        }
        if (auto r = manager.enableSubsystem<Subsystems::HookRuntime>(); !r) {
            return r;
        }
        return manager.enableSubsystem<Nt::NtSubsystem>();
    }

} // namespace

auto InitializeCoreRuntime() -> Expected<void> {
    Utils::System::InitializeProcessShutdownProbe();
    (void) CoreLogger();
    JsHost::JsRuntime::ensureStaticPools();

    auto& manager     = Subsystems::SubsystemManager::getInstance();
    auto  initialized = manager.initialize();
    if (!initialized) {
        return Unexpected(initialized.error());
    }
    if (*initialized) {
        if (auto r = RegisterCoreSubsystems(manager); !r) {
            return r;
        }
    }
    if (auto r = manager.loadAll(); !r) {
        return r;
    }
    if (auto r = EnableCoreRuntimes(manager); !r) {
        return r;
    }

    Platform::StartDllEventSource();
    return {};
}

auto AttachNodeEnvironment(const Platform::EnvironmentContext& environment) -> Expected<void> {
    Platform::NodeEnvironment::publish(environment);
    JsHost::InstallReflectBufferAllocator(environment.isolate);
    if (auto* const ntSub = Nt::NtSubsystem::Current(); ntSub != nullptr) {
        ntSub->onNodeEnvironmentAttached();
    }
    return Subsystems::SubsystemManager::getInstance().enableAll();
}

void StopNodeBridge() noexcept {
    if (auto* const ntSub = Nt::NtSubsystem::Current(); ntSub != nullptr) {
        ntSub->onNodeEnvironmentDetaching();
    }
    Platform::NodeEnvironment::markStopped();
}

auto ShutdownCoreRuntime() -> Expected<void> {
    StopNodeBridge();
    Platform::StopDllEventSource();
    auto destroyed = Subsystems::SubsystemManager::getInstance().destroy();
    Platform::NodeEnvironment::clear();
    Logger::flushAll();
    return destroyed;
}

} // namespace CloverNT::Core::Bootstrap
