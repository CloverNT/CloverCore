#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/LibraryEntrypoint.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Bootstrap.hpp>
#include <CloverNT/Core/Platform/NodeBootstrapHook.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <exception>
#include <memory>

namespace CloverNT::Core {
namespace {

    auto GetLogger() -> Logger& {
        return CoreLogger();
    }

    auto BootstrapHook() -> std::unique_ptr<Platform::NodeBootstrapHook>& {
        static std::unique_ptr<Platform::NodeBootstrapHook> hook;
        return hook;
    }

} // namespace

static void Load(ModuleHandle) {
    try {
        Host::RegisterHostModule(
                Utils::System::GetModuleHandleOf(reinterpret_cast<const void*>(&CloverPluginsDirectory)));
        Shim::Initialize();
        if (const auto initRes = Bootstrap::InitializeCoreRuntime(); !initRes) {
            GetLogger().fatal("Failed to initialize core runtime: {}", initRes.error().message);
            return;
        }

        auto& hook = BootstrapHook();
        hook       = std::make_unique<Platform::NodeBootstrapHook>(Platform::NodeBootstrapHook::Callbacks{
                .onEnvironmentReady =
                        [](const Platform::EnvironmentContext& environment) {
                            if (const auto enabled = Bootstrap::AttachNodeEnvironment(environment); !enabled) {
                                GetLogger().fatal("Failed to enable subsystems for the Node environment: {}",
                                                  enabled.error().message);
                            }
                        },
                .onEnvironmentDestroyed =
                        [] {
                            GetLogger().info("Unloading CloverCore...");
                            if (const auto destroyed = Bootstrap::ShutdownCoreRuntime(); !destroyed) {
                                GetLogger().error("Failed to unload core subsystems on environment teardown: {}",
                                                  destroyed.error().message);
                            }
                        },
        });
        hook->arm();
    } catch (const Exception& e) {
        GetLogger().fatal("Failed to load core: {}", e.describe());
    } catch (std::exception const& exception) {
        GetLogger().fatal("Failed to load core: {}", exception.what());
    } catch (...) {
        GetLogger().fatal("Failed to load core: unknown exception");
    }
}

static void Unload(ModuleHandle, const UnloadReason reason) {
    if (reason == UnloadReason::ProcessTerminating) {
        Utils::System::Detail::MarkProcessTerminating();
        Bootstrap::StopNodeBridge();
        return;
    }
    try {
        if (reason == UnloadReason::DynamicUnload) {
            BootstrapHook().reset();
        }
        if (const auto destroyed = Bootstrap::ShutdownCoreRuntime(); !destroyed) {
            GetLogger().fatal("Failed to unload core: {}", destroyed.error().message);
        }
    } catch (const Exception& e) {
        GetLogger().fatal("Failed to unload core: {}", e.describe());
    } catch (std::exception const& exception) {
        GetLogger().fatal("Failed to unload core: {}", exception.what());
    } catch (...) {
        GetLogger().fatal("Failed to unload core: unknown exception");
    }
}

} // namespace CloverNT::Core

CloverNT_LIBRARY_ENTRYPOINT(CloverNT::Core, Load, Unload);
