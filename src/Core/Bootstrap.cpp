#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Bootstrap.hpp>
#include <CloverNT/Core/Modules/BridgeRuntime.hpp>
#include <CloverNT/Core/Modules/EventRuntime.hpp>
#include <CloverNT/Core/Modules/HookRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
#include <CloverNT/Core/Modules/PluginRuntime.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntime.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Platform/DllEventSource.hpp>
#include <CloverNT/Core/Platform/PacketBridge.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

namespace CloverNT::Core::Bootstrap {
namespace {

    auto registerCoreModules(Modules::Manager& manager) -> Expected<void> {
        if (auto r = manager.registerModule<Modules::EventRuntime>("EventRuntime", "CloverNT event bus."); !r) {
            return r;
        }
        if (auto r = manager.registerModule<Modules::BridgeRuntime>(
                    "BridgeRuntime", "Manage CloverNT cross-language bridge, streams, and shared memory.");
            !r) {
            return r;
        }
        if (auto r = manager.registerModule<Modules::HookRuntime>("HookRuntime",
                                                                  "Manage CloverNT memory hooks and patches.");
            !r) {
            return r;
        }
        if (auto r = manager.registerModule<Modules::PluginRuntime>("PluginRuntime",
                                                                    "Load and unload CloverNT native, JS/TS plugins.");
            !r) {
            return r;
        }
        return {};
    }

    auto enableCoreRuntimes(Modules::Manager& manager) -> Expected<void> {
        if (auto r = manager.enableModule<Modules::EventRuntime>(); !r) {
            return r;
        }
        if (auto r = manager.enableModule<Modules::BridgeRuntime>(); !r) {
            return r;
        }
        return manager.enableModule<Modules::HookRuntime>();
    }

} // namespace

auto initializeCoreRuntime() -> Expected<void> {
    Utils::System::initializeProcessShutdownProbe();
    (void) coreLogger();
    Modules::JsRuntime::ensureStaticPools();

    auto& manager     = Modules::Manager::getInstance();
    auto  initialized = manager.initialize();
    if (!initialized) {
        return unexpected(initialized.error());
    }
    if (*initialized) {
        if (auto r = registerCoreModules(manager); !r) {
            return r;
        }
    }
    if (auto r = manager.loadAll(); !r) {
        return r;
    }
    if (auto r = enableCoreRuntimes(manager); !r) {
        return r;
    }

    NtEngine::setServiceBackend(&NtEngine::NtEngineServiceBackend::instance());
    Platform::startDllEventSource();
    return {};
}

auto attachNodeEnvironment(const Platform::EnvironmentContext& environment) -> Expected<void> {
    Platform::NodeEnvironment::publish(environment);
    Modules::bridge::installReflectBufferAllocator(environment.isolate);
    Event::startPacketBridge();
    return Modules::Manager::getInstance().enableAll();
}

void stopNodeBridge() noexcept {
    Event::stopPacketBridge();
    Platform::NodeEnvironment::markStopped();
}

auto shutdownCoreRuntime() -> Expected<void> {
    stopNodeBridge();
    NtEngine::setServiceBackend(nullptr);
    Platform::stopDllEventSource();
    auto destroyed = Modules::Manager::getInstance().destroy();
    Platform::NodeEnvironment::clear();
    Logger::flushAll();
    return destroyed;
}

} // namespace CloverNT::Core::Bootstrap
