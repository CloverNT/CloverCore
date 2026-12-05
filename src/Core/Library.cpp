#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/Core/Bootstrap.hpp>
#include <CloverNT/Core/Nt/Services/NtServiceBackend.hpp>
#include <CloverNT/Core/Platform/NodeEnvironmentGate.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <exception>
#include <memory>

namespace CloverNT::Core {
namespace {

    auto logger() -> Logger& {
        return coreLogger();
    }

    auto environmentGate() -> std::unique_ptr<Platform::NodeEnvironmentGate>& {
        static std::unique_ptr<Platform::NodeEnvironmentGate> gate;
        return gate;
    }

} // namespace

void Load(const ModuleHandle) {
    try {
        Shim::initialize();
        if (const auto initRes = Bootstrap::initializeCoreRuntime(); !initRes) {
            logger().fatal("Failed to initialize core runtime: {}", initRes.error().message);
            return;
        }

        auto& gate = environmentGate();
        gate       = std::make_unique<Platform::NodeEnvironmentGate>(Platform::NodeEnvironmentGate::Callbacks{
                .onEnvironmentReady =
                        [](const Platform::EnvironmentContext& environment) {
                            if (const auto enabled = Bootstrap::attachNodeEnvironment(environment); !enabled) {
                                logger().fatal("Failed to enable modules for the Node environment: {}",
                                               enabled.error().message);
                            }
                        },
                .onEnvironmentDestroyed =
                        [] {
                            logger().info("Unloading CloverCore...");
                            if (const auto destroyed = Bootstrap::shutdownCoreRuntime(); !destroyed) {
                                logger().error("Failed to unload core modules on environment teardown: {}",
                                               destroyed.error().message);
                            }
                        },
        });
        gate->arm();
    } catch (const Exception& e) {
        logger().fatal("Failed to load core: {}", e.describe());
    } catch (std::exception const& exception) {
        logger().fatal("Failed to load core: {}", exception.what());
    } catch (...) {
        logger().fatal("Failed to load core: unknown exception");
    }
}

void Unload(const ModuleHandle, const UnloadReason reason) {
    if (reason == UnloadReason::ProcessTerminating) {
        Utils::System::markProcessTerminating();
        Bootstrap::stopNodeBridge();
        NtEngine::setServiceBackend(nullptr);
        return;
    }
    try {
        if (reason == UnloadReason::DynamicUnload) {
            environmentGate().reset();
        }
        if (const auto destroyed = Bootstrap::shutdownCoreRuntime(); !destroyed) {
            logger().fatal("Failed to unload core: {}", destroyed.error().message);
        }
    } catch (const Exception& e) {
        logger().fatal("Failed to unload core: {}", e.describe());
    } catch (std::exception const& exception) {
        logger().fatal("Failed to unload core: {}", exception.what());
    } catch (...) {
        logger().fatal("Failed to unload core: unknown exception");
    }
}

} // namespace CloverNT::Core

LIBRARY_ENTRYPOINT(CloverNT::Core, Load, Unload);
