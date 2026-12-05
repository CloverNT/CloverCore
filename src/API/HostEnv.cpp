#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/PluginOwner.hpp>
#include <CloverNT/Core/Utils/System.hpp>
#include <CloverNT/Runtime/Host.h>
#include <CloverNT/Runtime/Kernel.h>

#include <cctype>
#include <string>
#include <string_view>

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

auto resolveHostSymbol(const char* name) noexcept -> void* {
    if (name == nullptr || name[0] == '\0') {
        return nullptr;
    }
#if defined(_WIN32)
    if (HMODULE loaderDll = ::GetModuleHandleW(L"CloverLoader.dll"); loaderDll != nullptr) {
        if (auto* const fn = ::GetProcAddress(loaderDll, name); fn != nullptr) {
            return reinterpret_cast<void*>(fn);
        }
    }
    if (HMODULE hostExe = ::GetModuleHandleW(nullptr); hostExe != nullptr) {
        if (auto* const fn = ::GetProcAddress(hostExe, name); fn != nullptr) {
            return reinterpret_cast<void*>(fn);
        }
    }
    return nullptr;
#else
    return ::dlsym(RTLD_DEFAULT, name);
#endif
}

namespace {

    template <class FnPtr>
    [[nodiscard]] auto hostFn(const char* name) noexcept -> FnPtr {
        return reinterpret_cast<FnPtr>(resolveHostSymbol(name));
    }

    [[nodiscard]] auto safeStr(const char* ptr) -> std::string {
        return ptr != nullptr ? std::string{ptr} : std::string{};
    }

    [[nodiscard]] auto callHostStr(const char* symbol) -> std::string {
        using StrFn                              = const char*(CloverNT_KERNEL_CALL*) ();
        static thread_local const char* sLastSym = nullptr;
        (void) sLastSym;
        if (const auto fn = hostFn<StrFn>(symbol); fn != nullptr) {
            return safeStr(fn());
        }
        return {};
    }

    [[nodiscard]] constexpr auto currentArchName() noexcept -> std::string_view {
#if defined(CloverNT_ARCH_ARM64)
        return "arm64";
#else
        return "x64";
#endif
    }

    [[nodiscard]] auto sanitizePluginFolderName(const std::string_view raw) -> std::string {
        const auto  logical = Plugin::Detail::logicalNameOf(raw);
        std::string out;
        out.reserve(logical.size());
        for (const char ch: logical) {
            if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
                ch == '|') {
                out.push_back('_');
            } else {
                out.push_back(ch);
            }
        }
        return out.empty() ? "default" : out;
    }

    [[nodiscard]] auto isReservedDataRootName(const std::string_view folder) noexcept -> bool {
        std::string lower;
        lower.reserve(folder.size());
        for (const char ch: folder) {
            lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
        return lower == "nt" || lower == "env" || lower == "downloads" || lower == "temp_media" || lower == "plugins";
    }

} // namespace

auto runtimeMode() noexcept -> RuntimeMode {
    using GetModeFn      = std::uint32_t(CloverNT_KERNEL_CALL*)();
    static const auto fn = hostFn<GetModeFn>("CloverHostGetMode");
    if (fn != nullptr) {
        return fn() == CLOVER_HOST_MODE_HEADLESS ? RuntimeMode::Headless : RuntimeMode::Desktop;
    }
#if defined(CloverNT_HEADLESS_MODE)
    return RuntimeMode::Headless;
#else
    return RuntimeMode::Desktop;
#endif
}

auto runtimeModeName() noexcept -> std::string_view {
    return runtimeMode() == RuntimeMode::Headless ? "headless" : "desktop";
}

bool isHeadless() noexcept {
    return runtimeMode() == RuntimeMode::Headless;
}

bool hasUI() noexcept {
    return (capabilities() & CLOVER_HOST_CAP_UI) != 0;
}

auto capabilities() noexcept -> std::uint32_t {
    using GetCapsFn      = std::uint32_t(CloverNT_KERNEL_CALL*)();
    static const auto fn = hostFn<GetCapsFn>("CloverHostGetCapabilities");
    if (fn != nullptr) {
        return fn();
    }
#if defined(CloverNT_HEADLESS_MODE)
    return CLOVER_HOST_CAP_VIRTUAL_ENV | CLOVER_HOST_CAP_PACKET_API;
#else
    return CLOVER_HOST_CAP_UI | CLOVER_HOST_CAP_API_GUARD | CLOVER_HOST_CAP_PACKET_API;
#endif
}

bool eventLogEnabled() noexcept {
    using GetEvLogFn     = CloverBool(CloverNT_KERNEL_CALL*)();
    static const auto fn = hostFn<GetEvLogFn>("CloverHostGetEventLogEnabled");
    return fn != nullptr && fn() != 0;
}

auto phase() -> std::string {
    if (auto s = callHostStr("CloverHostGetPhase"); !s.empty()) {
        return s;
    }
    return "ready";
}

void setPhase(const std::string_view newPhase) noexcept {
    using SetPhaseFn     = void(CloverNT_KERNEL_CALL*)(const char*);
    static const auto fn = hostFn<SetPhaseFn>("CloverHostSetPhase");
    if (fn != nullptr) {
        const std::string copy{newPhase};
        fn(copy.c_str());
    }
}

auto appId() -> std::string {
    return callHostStr("CloverHostGetAppId");
}

auto qua() -> std::string {
    return callHostStr("CloverHostGetQua");
}

auto configDirectory() -> std::filesystem::path {
    if (const auto raw = callHostStr("CloverHostGetConfigDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    const auto plugins = pluginsDirectory();
    if (!plugins.empty()) {
        return plugins.parent_path() / "config";
    }
    return dataDirectory().parent_path() / "config";
}

auto dataDirectory() -> std::filesystem::path {
    if (const auto raw = callHostStr("CloverHostGetDataDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    const auto plugins = pluginsDirectory();
    if (!plugins.empty()) {
        return plugins.parent_path() / "data";
    }
    return std::filesystem::current_path() / "data";
}

auto logsDirectory() -> std::filesystem::path {
    if (const auto raw = callHostStr("CloverHostGetLogsDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    return dataDirectory().parent_path() / "logs";
}

auto pluginsDirectory() -> std::filesystem::path {
    if (const auto raw = callHostStr("CloverPluginsDirectory"); !raw.empty()) {
        return std::filesystem::path{raw};
    }
    return {};
}

auto pluginConfigDirectory(const std::string_view pluginName) -> std::filesystem::path {
    return configDirectory() / sanitizePluginFolderName(pluginName);
}

auto pluginDataDirectory(const std::string_view pluginName) -> std::filesystem::path {
    auto folder = sanitizePluginFolderName(pluginName);
    if (isReservedDataRootName(folder)) {
        folder.insert(0, "plugin_");
    }
    return dataDirectory() / folder;
}

auto environment(const std::string_view coreDirOverride) -> EnvironmentInfo {
    std::string coreDirStr{coreDirOverride};
    if (coreDirStr.empty()) {
        if (const auto mod = Core::Utils::System::GetCurrentModuleHandle(); mod != nullptr) {
            coreDirStr = Utils::System::GetModuleDirectory(mod).string();
        }
    }
    return EnvironmentInfo{
            .mode        = std::string{runtimeModeName()},
            .hasUI       = hasUI(),
            .platform    = std::string{Utils::System::GetCurrentPlatformName()},
            .arch        = std::string{currentArchName()},
            .qqVersion   = callHostStr("CloverQQVersion"),
            .buildId     = callHostStr("CloverHostGetBuildId"),
            .appId       = appId(),
            .qua         = qua(),
            .coreDir     = std::move(coreDirStr),
            .pluginsDir  = pluginsDirectory().string(),
            .configDir   = configDirectory().string(),
            .dataDir     = dataDirectory().string(),
            .logsDir     = logsDirectory().string(),
            .appDir      = callHostStr("CloverHostGetAppDirectory"),
            .nodeVersion = callHostStr("CloverHostGetNodeVersion"),
            .uvVersion   = callHostStr("CloverHostGetUvVersion"),
    };
}

} // namespace CloverNT::Host
