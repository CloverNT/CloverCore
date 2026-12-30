#pragma once

#include <CloverNT/API/Macros.hpp>

#ifdef CloverNT_SYSTEM_WINDOWS
    #if defined(CloverNT_KERNEL_EXPORTS)
        #ifndef WIN32_LEAN_AND_MEAN
            #define WIN32_LEAN_AND_MEAN
        #endif
        #ifndef NOMINMAX
            #define NOMINMAX
        #endif
        #include <Mortis/Inject.hpp>
        #include <Windows.h>
        #define CloverNT_RESTORE_AFTER_INJECT() (void) Mortis::ImportTableInjector::RestoreAfterWith()
    #else
        #define CloverNT_RESTORE_AFTER_INJECT() ((void) 0)
    #endif

struct HINSTANCE__; // NOLINT(*-reserved-identifier)

    #define CloverNT_PLUGIN_DSO_ATEXIT()

    #define CloverNT_LIBRARY_ENTRYPOINT(NAMESPACE, LOAD_FUNC, UNLOAD_FUNC)                                             \
        extern "C" int __stdcall DllMain(struct HINSTANCE__* hModule, unsigned long reason, void* reserved) {          \
            const auto mod = static_cast<::CloverNT::ModuleHandle>(hModule);                                           \
            switch (reason) {                                                                                          \
            case 1UL: /* DLL_PROCESS_ATTACH */                                                                         \
                CloverNT_RESTORE_AFTER_INJECT();                                                                       \
                ::CloverNT::Detail::DisableThreadLibraryCalls(mod);                                                    \
                NAMESPACE::LOAD_FUNC(mod);                                                                             \
                break;                                                                                                 \
            case 0UL: /* DLL_PROCESS_DETACH */                                                                         \
                ::CloverNT::Detail::InvokeUnload(&NAMESPACE::UNLOAD_FUNC,                                              \
                                                 mod,                                                                  \
                                                 reserved != nullptr ? ::CloverNT::UnloadReason::ProcessTerminating    \
                                                                     : ::CloverNT::UnloadReason::DynamicUnload);       \
                break;                                                                                                 \
            default:                                                                                                   \
                break;                                                                                                 \
            }                                                                                                          \
            return 1;                                                                                                  \
        }

#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    #include <atomic>
    #include <cstddef>
    #include <cstdlib>
    #include <dlfcn.h>
    #include <pthread.h>
    #if defined(CloverNT_SYSTEM_LINUX)
        #include <sys/syscall.h>
    #endif
    #include <unistd.h>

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

inline bool IsRawPluginLoadScope() noexcept {
    using QueryFn = bool (*)() noexcept;
    if (void* const sym = ::dlsym(RTLD_DEFAULT, "__clovernt_is_raw_plugin_load"); sym != nullptr) {
        return reinterpret_cast<QueryFn>(sym)();
    }
    return false;
}

inline bool CloverIsOwnerThread([[maybe_unused]] const pid_t owner) noexcept {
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
            void                                         CloverMarkPluginProcessExit(void*) noexcept {                 \
                gCloverPluginExiting.store(true, ::std::memory_order_release);                                         \
            }                                                                                                          \
        }                                                                                                              \
        extern "C" __attribute__((visibility("hidden"), used)) int __cxa_atexit(                                       \
                void (*const dtor)(void*), void* const arg, void*) noexcept {                                          \
            return gCloverPluginAtExit.record(dtor, arg);                                                              \
        }                                                                                                              \
        __attribute__((constructor)) static void CloverInitPluginDso() {                                               \
            gCloverPluginExiting.store(false, ::std::memory_order_release);                                            \
            using LibcCxaAtExitFn = int (*)(void (*)(void*), void*, void*);                                            \
            if (void* const sym = ::dlsym(RTLD_DEFAULT, "__cxa_atexit"); sym != nullptr) {                             \
                (void) reinterpret_cast<LibcCxaAtExitFn>(sym)(&CloverMarkPluginProcessExit, nullptr, &__dso_handle);   \
            }                                                                                                          \
        }                                                                                                              \
        __attribute__((destructor)) static void CloverFiniPluginDso() {                                                \
            if (!gCloverPluginExiting.load(::std::memory_order_acquire)) {                                             \
                gCloverPluginAtExit.drainLifo();                                                                       \
            }                                                                                                          \
        }

    #define CloverNT_LIBRARY_ENTRYPOINT(NAMESPACE, LOAD_FUNC, UNLOAD_FUNC)                                             \
        namespace {                                                                                                    \
            constinit ::CloverNT::Detail::DsoAtExitTable gCloverDsoAtExit{};                                           \
            constinit ::std::atomic<bool>                gCloverDetached{false};                                       \
            constinit bool                               gCloverPinnedDso{false};                                      \
            constinit pid_t                              gCloverOwnerPid{0};                                           \
                                                                                                                       \
            void CloverRunProcessExit(void*) noexcept {                                                                \
                if (gCloverDetached.exchange(true, ::std::memory_order_acq_rel)) {                                     \
                    return;                                                                                            \
                }                                                                                                      \
                const bool forked = gCloverOwnerPid != 0 && ::getpid() != gCloverOwnerPid;                             \
                ::CloverNT::Detail::InvokeUnload(&NAMESPACE::UNLOAD_FUNC,                                              \
                                                 nullptr,                                                              \
                                                 forked ? ::CloverNT::UnloadReason::ProcessTerminating                 \
                                                        : ::CloverNT::UnloadReason::ProcessExit);                      \
            }                                                                                                          \
        }                                                                                                              \
        extern "C" __attribute__((visibility("hidden"), used)) int __cxa_atexit(                                       \
                void (*const dtor)(void*), void* const arg, void*) noexcept {                                          \
            return gCloverDsoAtExit.record(dtor, arg);                                                                 \
        }                                                                                                              \
        __attribute__((constructor)) static void LoadLibraryEntry() {                                                  \
            CloverNT_RESTORE_AFTER_INJECT();                                                                           \
            gCloverOwnerPid  = ::getpid();                                                                             \
            gCloverPinnedDso = CloverNT_ALWAYS_PINNED_DSO || ::CloverNT::Detail::IsRawPluginLoadScope();               \
            gCloverDetached.store(false, ::std::memory_order_release);                                                 \
            if (gCloverPinnedDso && ::CloverNT::Detail::CloverIsOwnerThread(gCloverOwnerPid)) {                        \
                using TlsAtExitFn = int (*)(void (*)(void*), void*, void*);                                            \
                if (void* const sym = ::dlsym(RTLD_DEFAULT, CloverNT_THREAD_ATEXIT_SYM); sym != nullptr) {             \
                    (void) reinterpret_cast<TlsAtExitFn>(sym)(&CloverRunProcessExit, nullptr, &__dso_handle);          \
                }                                                                                                      \
            }                                                                                                          \
            using LibcCxaAtExitFn = int (*)(void (*)(void*), void*, void*);                                            \
            if (void* const sym = ::dlsym(RTLD_DEFAULT, "__cxa_atexit"); sym != nullptr) {                             \
                (void) reinterpret_cast<LibcCxaAtExitFn>(sym)(&CloverRunProcessExit, nullptr, &__dso_handle);          \
            }                                                                                                          \
            NAMESPACE::LOAD_FUNC(nullptr);                                                                             \
        }                                                                                                              \
        __attribute__((destructor)) static void UnloadLibraryEntry() {                                                 \
            if (gCloverPinnedDso) {                                                                                    \
                CloverRunProcessExit(nullptr);                                                                         \
                return;                                                                                                \
            }                                                                                                          \
            if (gCloverDetached.exchange(true, ::std::memory_order_acq_rel)) {                                         \
                return;                                                                                                \
            }                                                                                                          \
            ::CloverNT::Detail::InvokeUnload(                                                                          \
                    &NAMESPACE::UNLOAD_FUNC, nullptr, ::CloverNT::UnloadReason::DynamicUnload);                        \
            gCloverDsoAtExit.drainLifo();                                                                              \
        }
#endif
