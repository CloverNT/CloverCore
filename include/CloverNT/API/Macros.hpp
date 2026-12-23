#pragma once
#include <cstdint>
#include <utility>

#ifdef CloverNT_SYSTEM_WINDOWS
    #define CloverNT_EXPORT __declspec(dllexport)
    #define CloverNT_IMPORT __declspec(dllimport)
    #define CloverNT_TYPE_VISIBLE
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    #define CloverNT_EXPORT __attribute__((visibility("default")))
    #define CloverNT_IMPORT
    #define CloverNT_TYPE_VISIBLE __attribute__((visibility("default")))
#else
    #error "Unsupported platform"
#endif

#if defined(CloverNT_EXPORTS)
    #define CloverNT_API CloverNT_EXPORT
#elif defined(CloverNT_API_STATIC)
    #define CloverNT_API
#else
    #define CloverNT_API CloverNT_IMPORT
#endif

namespace CloverNT {

using ModuleHandle = void*;

enum class UnloadReason : std::uint8_t {
    DynamicUnload,
    ProcessExit,
    ProcessTerminating,
};

namespace Detail {

    template <typename Fn>
    void InvokeUnload(Fn&& fn, const ModuleHandle handle, const UnloadReason reason) {
        if constexpr (requires { fn(handle, reason); }) {
            fn(handle, reason);
        } else if (reason != UnloadReason::ProcessTerminating) {
            fn(handle);
        }
    }

#ifdef CloverNT_SYSTEM_WINDOWS
    CloverNT_API void DisableThreadLibraryCalls(ModuleHandle module) noexcept;
#endif

} // namespace Detail

} // namespace CloverNT
