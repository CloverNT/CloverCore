#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Renderer/RendererAgent.hpp>

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>

extern "C" BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        if (CloverNT::Core::Renderer::RendererAgent::IsRendererProcess()) {
            CloverNT::Core::Renderer::RendererAgent::Instance().start();
        }
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (lpvReserved == nullptr) {
            CloverNT::Core::Renderer::RendererAgent::Instance().stop();
        }
    }
    return TRUE;
}
#else
namespace {
__attribute__((constructor)) void OnCloverRendererLoad() {
    if (CloverNT::Core::Renderer::RendererAgent::IsRendererProcess()) {
        CloverNT::Core::Renderer::RendererAgent::Instance().start();
    }
}

__attribute__((destructor)) void OnCloverRendererUnload() {
    CloverNT::Core::Renderer::RendererAgent::Instance().stop();
}
} // namespace
#endif
