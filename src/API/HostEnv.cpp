#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Runtime/Host.h>
#include <CloverNT/Runtime/Kernel.h>

#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <dlfcn.h>
#endif

namespace CloverNT::Host {

namespace {

    struct HostSymbolCache {
        std::atomic<ModuleHandle> hostModule{nullptr};
        std::shared_mutex         mutex;
        Utils::StringMap<void*>   symbols;
    };

    auto GetSymbolCache() -> HostSymbolCache& {
        static HostSymbolCache cache;
        return cache;
    }

    [[nodiscard]] auto ResolveHostSymbolUncached(const char* const name) noexcept -> void* {
        const auto registered = GetSymbolCache().hostModule.load(std::memory_order_acquire);
#if defined(_WIN32)
        const auto addrModule = static_cast<HMODULE>(registered);
        if (addrModule != nullptr) {
            if (auto* const fn = ::GetProcAddress(addrModule, name); fn != nullptr) {
                return reinterpret_cast<void*>(fn);
            }
        }
        if (const HMODULE loaderDll = ::GetModuleHandleW(L"CloverLoader.dll");
            loaderDll != nullptr && loaderDll != addrModule) {
            if (auto* const fn = ::GetProcAddress(loaderDll, name); fn != nullptr) {
                return reinterpret_cast<void*>(fn);
            }
        }
        if (const HMODULE hostExe = ::GetModuleHandleW(nullptr); hostExe != nullptr && hostExe != addrModule) {
            if (auto* const fn = ::GetProcAddress(hostExe, name); fn != nullptr) {
                return reinterpret_cast<void*>(fn);
            }
        }
        return nullptr;
#else
        if (void* const fn = ::dlsym(RTLD_DEFAULT, name); fn != nullptr) {
            return fn;
        }
        if (registered != nullptr) {
            Dl_info info{};
            if (::dladdr(registered, &info) != 0 && info.dli_fname != nullptr) {
                if (void* const handle = ::dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NOW); handle != nullptr) {
                    void* const fn = ::dlsym(handle, name);
                    ::dlclose(handle);
                    if (fn != nullptr) {
                        return fn;
                    }
                }
            }
        }
    #if defined(CloverNT_SYSTEM_MACOS)
        constexpr const char* kLoaderDsoName = "libCloverLoader.dylib";
    #else
        constexpr const char* kLoaderDsoName = "libCloverLoader.so";
    #endif
        if (void* const handle = ::dlopen(kLoaderDsoName, RTLD_NOLOAD | RTLD_NOW); handle != nullptr) {
            void* const fn = ::dlsym(handle, name);
            ::dlclose(handle);
            if (fn != nullptr) {
                return fn;
            }
        }
        return nullptr;
#endif
    }

} // namespace

void RegisterHostModule(const ModuleHandle module) noexcept {
    if (module == nullptr) {
        return;
    }
    auto& [hostModule, mutex, symbols] = GetSymbolCache();
    hostModule.store(module, std::memory_order_release);
    std::unique_lock writeLock(mutex);
    symbols.clear();
}

auto ResolveHostSymbol(const char* name) noexcept -> void* {
    if (name == nullptr || name[0] == '\0') {
        return nullptr;
    }
    try {
        auto&                  cache = GetSymbolCache();
        const std::string_view key{name};
        {
            std::shared_lock readLock(cache.mutex);
            if (const auto it = cache.symbols.find(key); it != cache.symbols.end()) {
                return it->second;
            }
        }
        void* const resolved = ResolveHostSymbolUncached(name);
        if (resolved != nullptr) {
            std::unique_lock writeLock(cache.mutex);
            cache.symbols.emplace(std::string{key}, resolved);
        }
        return resolved;
    } catch (...) {
        return ResolveHostSymbolUncached(name);
    }
}

namespace {

    template <class FnPtr>
    [[nodiscard]] auto GetHostFn(const char* name) noexcept -> FnPtr {
        return reinterpret_cast<FnPtr>(ResolveHostSymbol(name));
    }

    [[nodiscard]] auto SafeStr(const char* ptr) -> std::string {
        return ptr != nullptr ? std::string{ptr} : std::string{};
    }

    [[nodiscard]] auto CallHostStr(const char* symbol) -> std::string {
        using StrFn = const char*(CloverNT_KERNEL_CALL*) ();
        if (const auto fn = GetHostFn<StrFn>(symbol); fn != nullptr) {
            return SafeStr(fn());
        }
        return {};
    }

    [[nodiscard]] constexpr auto GetCurrentArchName() noexcept -> std::string_view {
#if defined(CloverNT_ARCH_ARM64)
        return "arm64";
#else
        return "x64";
#endif
    }

    [[nodiscard]] auto SanitizePluginFolderName(const std::string_view raw) -> std::string {
        return Utils::SanitizePathComponent(Plugin::Detail::LogicalNameOf(raw), "default");
    }

    [[nodiscard]] auto IsReservedDataRootName(const std::string_view folder) noexcept -> bool {
        return Utils::IequalsAscii(folder, "nt") || Utils::IequalsAscii(folder, "env") ||
               Utils::IequalsAscii(folder, "downloads") || Utils::IequalsAscii(folder, "temp_media") ||
               Utils::IequalsAscii(folder, "plugins");
    }

} // namespace

auto GetRuntimeMode() noexcept -> RuntimeMode {
    using GetModeFn      = std::uint32_t(CloverNT_KERNEL_CALL*)();
    static const auto fn = GetHostFn<GetModeFn>("CloverHostGetMode");
    if (fn != nullptr) {
        return fn() == CLOVER_HOST_MODE_HEADLESS ? RuntimeMode::Headless : RuntimeMode::Desktop;
    }
#if defined(CloverNT_HEADLESS_MODE)
    return RuntimeMode::Headless;
#else
    return RuntimeMode::Desktop;
#endif
}

auto GetRuntimeModeName() noexcept -> std::string_view {
    return GetRuntimeMode() == RuntimeMode::Headless ? "headless" : "desktop";
}

bool IsHeadless() noexcept {
    return GetRuntimeMode() == RuntimeMode::Headless;
}

bool HasUI() noexcept {
    return (GetCapabilities() & CLOVER_HOST_CAP_UI) != 0;
}

auto GetCapabilities() noexcept -> std::uint32_t {
    using GetCapsFn      = std::uint32_t(CloverNT_KERNEL_CALL*)();
    static const auto fn = GetHostFn<GetCapsFn>("CloverHostGetCapabilities");
    if (fn != nullptr) {
        return fn();
    }
#if defined(CloverNT_HEADLESS_MODE)
    return CLOVER_HOST_CAP_VIRTUAL_ENV | CLOVER_HOST_CAP_PACKET_API;
#else
    return CLOVER_HOST_CAP_UI | CLOVER_HOST_CAP_API_GUARD | CLOVER_HOST_CAP_PACKET_API;
#endif
}

bool IsEventLogEnabled() noexcept {
    using GetEvLogFn     = CloverBool(CloverNT_KERNEL_CALL*)();
    static const auto fn = GetHostFn<GetEvLogFn>("CloverHostGetEventLogEnabled");
    return fn != nullptr && fn() != 0;
}

auto GetPhase() -> std::string {
    if (auto s = CallHostStr("CloverHostGetPhase"); !s.empty()) {
        return s;
    }
    return "ready";
}

void SetPhase(const std::string_view newPhase) noexcept {
    using SetPhaseFn     = void(CloverNT_KERNEL_CALL*)(const char*);
    static const auto fn = GetHostFn<SetPhaseFn>("CloverHostSetPhase");
    if (fn != nullptr) {
        const std::string copy{newPhase};
        fn(copy.c_str());
    }
}

auto GetAppId() -> std::string {
    return CallHostStr("CloverHostGetAppId");
}

auto GetQua() -> std::string {
    return CallHostStr("CloverHostGetQua");
}

auto GetConfigDirectory() -> std::filesystem::path {
    if (const auto raw = CallHostStr("CloverHostGetConfigDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    if (const auto plugins = GetPluginsDirectory(); !plugins.empty()) {
        return plugins.parent_path() / "config";
    }
    return GetDataDirectory().parent_path() / "config";
}

auto GetDataDirectory() -> std::filesystem::path {
    if (const auto raw = CallHostStr("CloverHostGetDataDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    if (const auto plugins = GetPluginsDirectory(); !plugins.empty()) {
        return plugins.parent_path() / "data";
    }
    return std::filesystem::current_path() / "data";
}

auto GetLogsDirectory() -> std::filesystem::path {
    if (const auto raw = CallHostStr("CloverHostGetLogsDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    return GetDataDirectory().parent_path() / "logs";
}

auto GetPluginsDirectory() -> std::filesystem::path {
    if (const auto raw = CallHostStr("CloverPluginsDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    return {};
}

auto GetPluginConfigDirectory(const std::string_view pluginName) -> std::filesystem::path {
    return GetConfigDirectory() / SanitizePluginFolderName(pluginName);
}

auto GetPluginDataDirectory(const std::string_view pluginName) -> std::filesystem::path {
    auto folder = SanitizePluginFolderName(pluginName);
    if (IsReservedDataRootName(folder)) {
        folder.insert(0, "plugin_");
    }
    return GetDataDirectory() / folder;
}

auto GetEnvironment(const std::string_view coreDirOverride) -> EnvironmentInfo {
    std::string coreDirStr{coreDirOverride};
    if (coreDirStr.empty()) {
        if (const auto mod = Utils::System::GetCurrentModuleHandle(); mod != nullptr) {
            coreDirStr = Utils::System::GetModuleDirectory(mod).string();
        }
    }
    return EnvironmentInfo{
            .mode        = std::string{GetRuntimeModeName()},
            .hasUI       = HasUI(),
            .platform    = std::string{Utils::System::GetCurrentPlatformName()},
            .arch        = std::string{GetCurrentArchName()},
            .qqVersion   = CallHostStr("CloverQQVersion"),
            .buildId     = CallHostStr("CloverHostGetBuildId"),
            .appId       = GetAppId(),
            .qua         = GetQua(),
            .coreDir     = std::move(coreDirStr),
            .pluginsDir  = GetPluginsDirectory().string(),
            .configDir   = GetConfigDirectory().string(),
            .dataDir     = GetDataDirectory().string(),
            .logsDir     = GetLogsDirectory().string(),
            .appDir      = CallHostStr("CloverHostGetAppDirectory"),
            .nodeVersion = CallHostStr("CloverHostGetNodeVersion"),
            .uvVersion   = CallHostStr("CloverHostGetUvVersion"),
    };
}

} // namespace CloverNT::Host
