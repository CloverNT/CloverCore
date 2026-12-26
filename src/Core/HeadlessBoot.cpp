#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Bootstrap.hpp>
#include <CloverNT/Core/HeadlessConsoleBridge.hpp>
#include <CloverNT/Core/JsHost/Lifecycle.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <mutex>
#include <string>

namespace CloverNT::Core::Nt {
[[nodiscard]] auto StartHeadlessSession() -> Expected<void>;
void               StopHeadlessSession() noexcept;
} // namespace CloverNT::Core::Nt

namespace CloverNT::Core::Headless {
namespace {

    std::mutex gBootMutex;
    bool       gCoreInitialized = false;
    bool       gNodeAttached    = false;

    auto GetLogger() -> Logger& {
        return CoreLogger();
    }

    auto InitializeImpl() -> Expected<void> {
        std::lock_guard lock(gBootMutex);
        if (gCoreInitialized) {
            return {};
        }
        if (auto res = Bootstrap::InitializeCoreRuntime(); !res) {
            return res;
        }
        gCoreInitialized = true;
        return {};
    }

} // namespace
} // namespace CloverNT::Core::Headless

#if defined(__GNUC__) || defined(__clang__)
    #define CLOVERCORE_HEADLESS_EXPORT extern "C" CloverNT_EXPORT
#else
    #define CLOVERCORE_HEADLESS_EXPORT extern "C" __declspec(dllexport)
#endif

CLOVERCORE_HEADLESS_EXPORT std::int32_t CloverNT_KERNEL_CALL CloverCoreInitialize(void) {
    try {
        if (const auto res = CloverNT::Core::Headless::InitializeImpl(); !res) {
            CloverNT::Core::Headless::GetLogger().fatal("CloverCoreInitialize failed: {}", res.error().message);
            return 0;
        }
        return 1;
    } catch (const CloverNT::Exception& ex) {
        CloverNT::Core::Headless::GetLogger().fatal("CloverCoreInitialize faulted: {}", ex.describe());
        return 0;
    } catch (const std::exception& ex) {
        CloverNT::Core::Headless::GetLogger().fatal("CloverCoreInitialize faulted: {}", ex.what());
        return 0;
    } catch (...) {
        CloverNT::Core::Headless::GetLogger().fatal("CloverCoreInitialize faulted with unknown exception");
        return 0;
    }
}

CLOVERCORE_HEADLESS_EXPORT std::int32_t CloverNT_KERNEL_CALL CloverCoreAttachNode(void*       nodeEnv,
                                                                                  void*       v8Isolate,
                                                                                  const char* coreDirUtf8) {
    try {
        if (CloverCoreInitialize() == 0) {
            return 0;
        }
        auto* const env     = static_cast<node::Environment*>(nodeEnv);
        auto* const isolate = static_cast<v8::Isolate*>(v8Isolate);
        if (isolate == nullptr) {
            return 0;
        }

        const v8::Isolate::Scope isolateScope(isolate);
        const v8::HandleScope    handleScope(isolate);
        const auto               context = isolate->GetCurrentContext();
        if (context.IsEmpty()) {
            return 0;
        }
        const v8::Context::Scope contextScope(context);

        std::filesystem::path coreDir = (coreDirUtf8 != nullptr && coreDirUtf8[0] != '\0')
                                                ? std::filesystem::path{std::string{coreDirUtf8}}
                                                : CloverNT::Utils::System::GetModuleDirectory(
                                                          CloverNT::Utils::System::GetCurrentModuleHandle());

        const CloverNT::Core::Platform::EnvironmentContext envCtx{
                .env     = env,
                .isolate = isolate,
                .context = context,
                .require = {},
                .coreDir = std::move(coreDir),
        };

        if (const auto enabled = CloverNT::Core::Bootstrap::AttachNodeEnvironment(envCtx); !enabled) {
            CloverNT::Core::Headless::GetLogger().error("Failed to enable CloverCore subsystems: {}",
                                                        enabled.error().message);
            return 0;
        }

        {
            std::lock_guard lock(CloverNT::Core::Headless::gBootMutex);
            CloverNT::Core::Headless::gNodeAttached = true;
        }
        CloverNT::Core::HeadlessConsoleBridge::Attach();
        return 1;
    } catch (const std::exception& ex) {
        CloverNT::Core::Headless::GetLogger().error("CloverCoreAttachNode faulted: {}", ex.what());
        return 0;
    } catch (...) {
        CloverNT::Core::Headless::GetLogger().error("CloverCoreAttachNode faulted with unknown exception");
        return 0;
    }
}

CLOVERCORE_HEADLESS_EXPORT std::int32_t CloverNT_KERNEL_CALL CloverCoreStartHeadless(void) {
    try {
        CloverNT::Host::SetPhase("loading-plugins");
        if (auto pr = CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                              .getSubsystem<CloverNT::Core::Plugin::PluginRuntime>()) {
            pr->driveQueuedJsPlugins();
        }
        if (const auto started = CloverNT::Core::Nt::StartHeadlessSession(); !started) {
            CloverNT::Core::Headless::GetLogger().error("Headless NT session startup failed: {}",
                                                        started.error().message);
            return 0;
        }
        return 1;
    } catch (const std::exception& ex) {
        CloverNT::Core::Headless::GetLogger().error("CloverCoreStartHeadless faulted: {}", ex.what());
        return 0;
    } catch (...) {
        CloverNT::Core::Headless::GetLogger().error("CloverCoreStartHeadless faulted with unknown exception");
        return 0;
    }
}

CLOVERCORE_HEADLESS_EXPORT void CloverNT_KERNEL_CALL CloverCoreDetachNode(void) {
    try {
        {
            std::lock_guard lock(CloverNT::Core::Headless::gBootMutex);
            if (!CloverNT::Core::Headless::gNodeAttached) {
                return;
            }
            CloverNT::Core::Headless::gNodeAttached = false;
        }

        CloverNT::Core::HeadlessConsoleBridge::Detach();
        CloverNT::Core::Nt::StopHeadlessSession();
        CloverNT::Core::Bootstrap::StopNodeBridge();
        CloverNT::Core::JsHost::CloverContext::setShuttingDown(true);

        if (const auto pr = CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                    .getSubsystem<CloverNT::Core::Plugin::PluginRuntime>()) {
            (void) pr->unloadForProcessExit();
            pr->detachJsEnvironment();
        }

        CloverNT::Core::JsHost::CloverContext::setShuttingDown(false);
        CloverNT::Core::Platform::NodeEnvironment::clear();
        CloverNT::Logger::flushAll();
    } catch (const std::exception& ex) {
        CloverNT::Core::Headless::GetLogger().error("CloverCoreDetachNode faulted: {}", ex.what());
    } catch (...) {
        CloverNT::Core::Headless::GetLogger().error("CloverCoreDetachNode faulted with unknown exception");
    }
}

CLOVERCORE_HEADLESS_EXPORT void CloverNT_KERNEL_CALL CloverCoreShutdown(void) {
    try {
        CloverCoreDetachNode();
        {
            std::lock_guard lock(CloverNT::Core::Headless::gBootMutex);
            if (!CloverNT::Core::Headless::gCoreInitialized) {
                return;
            }
            CloverNT::Core::Headless::gCoreInitialized = false;
        }
        (void) CloverNT::Core::Bootstrap::ShutdownCoreRuntime();
    } catch (...) {}
}
