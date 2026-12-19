#pragma once
#include <cstdint>
#include <utility>

namespace CloverNT {

enum class UnloadReason : std::uint8_t {
    DynamicUnload,
    ProcessExit,
    ProcessTerminating,
};

namespace Detail {

    template <typename Fn, typename Handle>
    void invokeUnload(Fn&& fn, Handle handle, const UnloadReason reason) {
        if constexpr (requires { fn(handle, reason); }) {
            fn(handle, reason);
        } else if (reason != UnloadReason::ProcessTerminating) {
            fn(handle);
        }
    }

} // namespace Detail

} // namespace CloverNT

#ifdef CloverNT_SYSTEM_WINDOWS
    #define CloverNT_EXPORT __declspec(dllexport)
    #define CloverNT_IMPORT __declspec(dllimport)
    #include <Windows.h>
    #if defined(CloverNT_KERNEL_EXPORTS)
        #include <Mortis/Inject.hpp>
        #define CloverNT_RESTORE_AFTER_INJECT() (void) Mortis::ImportTableInjector::RestoreAfterWith()
    #else
        #define CloverNT_RESTORE_AFTER_INJECT() ((void) 0)
    #endif
using ModuleHandle = HMODULE;

    #define CloverNT_PLUGIN_DSO_ATEXIT()

    #define LIBRARY_ENTRYPOINT(NAMESPACE, LOAD_FUNC, UNLOAD_FUNC)                                                      \
        extern "C" BOOL WINAPI DllMain(HINSTANCE hModule, DWORD reason, LPVOID reserved) {                             \
            switch (reason) {                                                                                          \
            case DLL_PROCESS_ATTACH:                                                                                   \
                CloverNT_RESTORE_AFTER_INJECT();                                                                       \
                DisableThreadLibraryCalls(hModule);                                                                    \
                NAMESPACE::LOAD_FUNC(hModule);                                                                         \
                break;                                                                                                 \
            case DLL_PROCESS_DETACH:                                                                                   \
                ::CloverNT::Detail::invokeUnload(&NAMESPACE::UNLOAD_FUNC,                                              \
                                                 hModule,                                                              \
                                                 reserved != nullptr ? ::CloverNT::UnloadReason::ProcessTerminating    \
                                                                     : ::CloverNT::UnloadReason::DynamicUnload);       \
                break;                                                                                                 \
            case DLL_THREAD_ATTACH:                                                                                    \
            case DLL_THREAD_DETACH:                                                                                    \
                break;                                                                                                 \
            default:                                                                                                   \
                break;                                                                                                 \
            }                                                                                                          \
            return TRUE;                                                                                               \
        }


#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    #define CloverNT_EXPORT __attribute__((visibility("default")))
    #define CloverNT_IMPORT
    #include <atomic>
    #include <cstddef>
    #include <cstdlib>
    #include <dlfcn.h>
    #include <pthread.h>
    #if defined(CloverNT_SYSTEM_LINUX)
        #include <sys/syscall.h>
    #endif
    #include <unistd.h>
using ModuleHandle = void*;

    #if defined(CloverNT_SYSTEM_MACOS)
        #define CloverNT_PRELOAD_ENV "DYLD_INSERT_LIBRARIES"
        #define CloverNT_THREAD_ATEXIT_SYM "__cxa_thread_atexit"
    #else
        #define CloverNT_PRELOAD_ENV "LD_PRELOAD"
        #define CloverNT_THREAD_ATEXIT_SYM "__cxa_thread_atexit_impl"
    #endif

    #if defined(CloverNT_KERNEL_EXPORTS)
        #if defined(CloverNT_SYSTEM_MACOS)
            #define CloverNT_RESTORE_AFTER_INJECT()                                                                    \
                do {                                                                                                   \
                    (void) ::unsetenv("DYLD_INSERT_LIBRARIES");                                                        \
                    (void) ::unsetenv("DYLD_FALLBACK_LIBRARY_PATH");                                                   \
                    (void) ::unsetenv("DYLD_LIBRARY_PATH");                                                            \
                } while (false)
        #else
            #define CloverNT_RESTORE_AFTER_INJECT() (void) ::unsetenv(CloverNT_PRELOAD_ENV)
        #endif
    #else
        #define CloverNT_RESTORE_AFTER_INJECT() ((void) 0)
    #endif

    #if defined(CloverNT_KERNEL_EXPORTS) || defined(CloverNT_CORE_BUILD)
        #define CloverNT_ALWAYS_PINNED_DSO true
    #else
        #define CloverNT_ALWAYS_PINNED_DSO false
    #endif

namespace CloverNT::Detail {

inline bool isRawPluginLoadScope() noexcept {
    using QueryFn = bool (*)() noexcept;
    if (void* const sym = ::dlsym(RTLD_DEFAULT, "__clovernt_is_raw_plugin_load"); sym != nullptr) {
        return reinterpret_cast<QueryFn>(sym)();
    }
    return false;
}

inline bool cloverIsOwnerThread([[maybe_unused]] const pid_t owner) noexcept {
#if defined(CloverNT_SYSTEM_MACOS)
    return ::pthread_main_np() != 0;
#else
    return ::syscall(SYS_gettid) == owner;
#endif
}

struct CxaAtExitNode {
    void (*dtor)(void*);
    void* arg;
};

struct DsoAtExitTable {
    std::atomic_flag lock = ATOMIC_FLAG_INIT;
    CxaAtExitNode*   nodes{nullptr};
    std::size_t      count{0};
    std::size_t      capacity{0};

    int record(void (*const dtor)(void*), void* const arg) noexcept {
        if (dtor == nullptr) {
            return 0;
        }
        while (lock.test_and_set(std::memory_order_acquire)) {}
        if (count == capacity) {
            const std::size_t nextCap = capacity == 0 ? 64 : capacity * 2;
            auto* const       next = static_cast<CxaAtExitNode*>(std::realloc(nodes, nextCap * sizeof(CxaAtExitNode)));
            if (next == nullptr) {
                lock.clear(std::memory_order_release);
                return -1;
            }
            nodes    = next;
            capacity = nextCap;
        }
        nodes[count++] = CxaAtExitNode{.dtor = dtor, .arg = arg};
        lock.clear(std::memory_order_release);
        return 0;
    }

    void drainLifo() noexcept {
        for (;;) {
            while (lock.test_and_set(std::memory_order_acquire)) {}
            if (count == 0) {
                std::free(nodes);
                nodes    = nullptr;
                capacity = 0;
                lock.clear(std::memory_order_release);
                break;
            }
            const auto [dtor, arg] = nodes[--count];
            lock.clear(std::memory_order_release);
            if (dtor != nullptr) {
                dtor(arg);
            }
        }
    }
};

} // namespace CloverNT::Detail

extern "C" __attribute__((visibility("hidden"))) void* __dso_handle; // NOLINT(*-reserved-identifier)

    #define CloverNT_PLUGIN_DSO_ATEXIT()                                                                               \
        namespace {                                                                                                    \
            constinit ::CloverNT::Detail::DsoAtExitTable gCloverPluginAtExit{};                                        \
            constinit ::std::atomic<bool>                gCloverPluginExiting{false};                                  \
            void                                         cloverMarkPluginProcessExit(void*) noexcept {                 \
                gCloverPluginExiting.store(true, ::std::memory_order_release);                                         \
            }                                                                                                          \
        }                                                                                                              \
        extern "C" __attribute__((visibility("hidden"), used)) int __cxa_atexit(                                       \
                void (*const dtor)(void*), void* const arg, void*) noexcept {                                          \
            return gCloverPluginAtExit.record(dtor, arg);                                                              \
        }                                                                                                              \
        __attribute__((constructor)) static void cloverInitPluginDso() {                                               \
            gCloverPluginExiting.store(false, ::std::memory_order_release);                                            \
            using LibcCxaAtExitFn = int (*)(void (*)(void*), void*, void*);                                            \
            if (void* const sym = ::dlsym(RTLD_DEFAULT, "__cxa_atexit"); sym != nullptr) {                             \
                (void) reinterpret_cast<LibcCxaAtExitFn>(sym)(&cloverMarkPluginProcessExit, nullptr, &__dso_handle);   \
            }                                                                                                          \
        }                                                                                                              \
        __attribute__((destructor)) static void cloverFiniPluginDso() {                                                \
            if (!gCloverPluginExiting.load(::std::memory_order_acquire)) {                                             \
                gCloverPluginAtExit.drainLifo();                                                                       \
            }                                                                                                          \
        }

    #define LIBRARY_ENTRYPOINT(NAMESPACE, LOAD_FUNC, UNLOAD_FUNC)                                                      \
        namespace {                                                                                                    \
            constinit ::CloverNT::Detail::DsoAtExitTable gCloverDsoAtExit{};                                           \
            constinit ::std::atomic<bool>                gCloverDetached{false};                                       \
            constinit bool                               gCloverPinnedDso{false};                                      \
            constinit pid_t                              gCloverOwnerPid{0};                                           \
                                                                                                                       \
            void cloverRunProcessExit(void*) noexcept {                                                                \
                if (gCloverDetached.exchange(true, ::std::memory_order_acq_rel)) {                                     \
                    return;                                                                                            \
                }                                                                                                      \
                const bool forked = gCloverOwnerPid != 0 && ::getpid() != gCloverOwnerPid;                             \
                ::CloverNT::Detail::invokeUnload(&NAMESPACE::UNLOAD_FUNC,                                              \
                                                 nullptr,                                                              \
                                                 forked ? ::CloverNT::UnloadReason::ProcessTerminating                 \
                                                        : ::CloverNT::UnloadReason::ProcessExit);                      \
            }                                                                                                          \
        }                                                                                                              \
        extern "C" __attribute__((visibility("hidden"), used)) int __cxa_atexit(                                       \
                void (*const dtor)(void*), void* const arg, void*) noexcept {                                          \
            return gCloverDsoAtExit.record(dtor, arg);                                                                 \
        }                                                                                                              \
        __attribute__((constructor)) static void loadLibrary() {                                                       \
            CloverNT_RESTORE_AFTER_INJECT();                                                                           \
            gCloverOwnerPid  = ::getpid();                                                                             \
            gCloverPinnedDso = CloverNT_ALWAYS_PINNED_DSO || ::CloverNT::Detail::isRawPluginLoadScope();               \
            gCloverDetached.store(false, ::std::memory_order_release);                                                 \
            if (gCloverPinnedDso && ::CloverNT::Detail::cloverIsOwnerThread(gCloverOwnerPid)) {                        \
                using TlsAtExitFn = int (*)(void (*)(void*), void*, void*);                                            \
                if (void* const sym = ::dlsym(RTLD_DEFAULT, CloverNT_THREAD_ATEXIT_SYM); sym != nullptr) {             \
                    (void) reinterpret_cast<TlsAtExitFn>(sym)(&cloverRunProcessExit, nullptr, &__dso_handle);          \
                }                                                                                                      \
            }                                                                                                          \
            using LibcCxaAtExitFn = int (*)(void (*)(void*), void*, void*);                                            \
            if (void* const sym = ::dlsym(RTLD_DEFAULT, "__cxa_atexit"); sym != nullptr) {                             \
                (void) reinterpret_cast<LibcCxaAtExitFn>(sym)(&cloverRunProcessExit, nullptr, &__dso_handle);          \
            }                                                                                                          \
            NAMESPACE::LOAD_FUNC(nullptr);                                                                             \
        }                                                                                                              \
        __attribute__((destructor)) static void unloadLibrary() {                                                      \
            if (gCloverPinnedDso) {                                                                                    \
                cloverRunProcessExit(nullptr);                                                                         \
                return;                                                                                                \
            }                                                                                                          \
            if (gCloverDetached.exchange(true, ::std::memory_order_acq_rel)) {                                         \
                return;                                                                                                \
            }                                                                                                          \
            ::CloverNT::Detail::invokeUnload(                                                                          \
                    &NAMESPACE::UNLOAD_FUNC, nullptr, ::CloverNT::UnloadReason::DynamicUnload);                        \
            gCloverDsoAtExit.drainLifo();                                                                              \
        }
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
