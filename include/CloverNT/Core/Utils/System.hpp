#pragma once

#include <CloverNT/API/Macros.hpp>

#include <atomic>

#ifdef CloverNT_SYSTEM_WINDOWS
// __ImageBase is a linker-provided pseudo-symbol; its name is fixed by the toolchain and cannot be renamed.
// NOLINTNEXTLINE(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
extern "C" char __ImageBase;
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    #include <dlfcn.h>
#endif

namespace CloverNT::Core::Utils::System {

namespace Detail {

    inline auto processTerminatingFlag() noexcept -> std::atomic<bool>& {
        static std::atomic<bool> flag{false};
        return flag;
    }

#ifdef CloverNT_SYSTEM_WINDOWS
    using RtlDllShutdownInProgressFn = BOOLEAN(NTAPI*)();

    inline auto rtlDllShutdownInProgressFn() noexcept -> RtlDllShutdownInProgressFn {
        static const RtlDllShutdownInProgressFn fn = []() noexcept -> RtlDllShutdownInProgressFn {
            if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
                if (auto* const proc = GetProcAddress(ntdll, "RtlDllShutdownInProgress")) {
                    return reinterpret_cast<RtlDllShutdownInProgressFn>(reinterpret_cast<void*>(proc));
                }
            }
            return nullptr;
        }();
        return fn;
    }
#endif

} // namespace Detail

inline void initializeProcessShutdownProbe() noexcept {
#ifdef CloverNT_SYSTEM_WINDOWS
    (void) Detail::rtlDllShutdownInProgressFn();
#endif
}

inline void markProcessTerminating() noexcept {
    Detail::processTerminatingFlag().store(true, std::memory_order_release);
}

[[nodiscard]] inline bool isProcessShuttingDown() noexcept {
    if (Detail::processTerminatingFlag().load(std::memory_order_acquire)) {
        return true;
    }
#ifdef CloverNT_SYSTEM_WINDOWS
    if (const auto fn = Detail::rtlDllShutdownInProgressFn(); fn != nullptr && fn() != 0) {
        return true;
    }
#endif
    return false;
}

[[nodiscard]] inline ModuleHandle GetCurrentModuleHandle() noexcept {
#ifdef CloverNT_SYSTEM_WINDOWS
    return reinterpret_cast<ModuleHandle>(&__ImageBase);
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    static int anchor = 0;
    Dl_info    info{};
    return ::dladdr(&anchor, &info) != 0 ? info.dli_fbase : nullptr;
#endif
}

[[nodiscard]] inline ModuleHandle GetModuleHandleOf(const void* address) noexcept {
#ifdef CloverNT_SYSTEM_WINDOWS
    HMODULE module = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<LPCWSTR>(address),
                              &module) != 0
                   ? module
                   : nullptr;
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    Dl_info info{};
    return ::dladdr(address, &info) != 0 ? info.dli_fbase : nullptr;
#endif
}

} // namespace CloverNT::Core::Utils::System
