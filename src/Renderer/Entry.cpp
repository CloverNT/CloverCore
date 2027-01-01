#include <CloverNT/API/LibraryEntrypoint.hpp>
#include <CloverNT/Core/Renderer/RendererAgent.hpp>
#include <CloverNT/Core/Utils/System.hpp>

namespace CloverNT::Core::Renderer {

static void Load(ModuleHandle) {
    Utils::System::InitializeProcessShutdownProbe();
    if (RendererAgent::ShouldActivateInCurrentProcess()) {
        RendererAgent::Instance().start();
    }
}

static void Unload(ModuleHandle, const UnloadReason reason) {
    if (reason == UnloadReason::ProcessTerminating || reason == UnloadReason::ProcessExit) {
        Utils::System::MarkProcessTerminating();
    }
    RendererAgent::StopIfStarted(reason);
}

} // namespace CloverNT::Core::Renderer

CloverNT_LIBRARY_ENTRYPOINT(CloverNT::Core::Renderer, Load, Unload);
