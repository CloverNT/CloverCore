#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeV8Binding.hpp>
#include <CloverNT/Core/JsHook/JsHookV8Binding.hpp>
#include <CloverNT/Core/Renderer/RendererAgent.hpp>
#include <CloverNT/Core/Renderer/RendererNativeLibs.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <Mortis/InlineHook.hpp>

#include <QQNT/v8-platform.h>
#include <QQNT/v8.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#elif defined(CloverNT_SYSTEM_MACOS)
    #include <crt_externs.h>
    #include <dlfcn.h>
    #include <mach-o/dyld.h>
    #include <mach-o/loader.h>
    #include <unistd.h>
#else
    #include <cerrno>
    #include <dlfcn.h>
    #include <fcntl.h>
    #include <pthread.h>
    #include <unistd.h>
#endif

namespace CloverNT::Core::Renderer {

namespace {

    constexpr std::size_t kContextCacheLen = 32;

    struct ScopedBoolGuard {
        bool* flag;
        explicit ScopedBoolGuard(bool& f) noexcept : flag(&f) {
            *flag = true;
        }
        ~ScopedBoolGuard() noexcept {
            *flag = false;
        }
    };

    [[nodiscard]] auto ToStdString(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
        if (val.IsEmpty() || val->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, val);
        return *utf8 ? std::string(*utf8, static_cast<std::size_t>(utf8.length())) : std::string{};
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    [[nodiscard]] auto IsQqntDllPath(const wchar_t* const rawPath) noexcept -> bool {
        if (rawPath == nullptr || rawPath[0] == L'\0') {
            return false;
        }
        std::wstring_view wv(rawPath);
        if (const auto pos = wv.find_last_of(L"\\/"); pos != std::wstring_view::npos) {
            wv.remove_prefix(pos + 1);
        }
        auto equalsAsciiICase = [&](const std::wstring_view target) noexcept -> bool {
            if (wv.size() != target.size()) {
                return false;
            }
            for (std::size_t i = 0; i < target.size(); ++i) {
                const wchar_t c = (wv[i] >= L'A' && wv[i] <= L'Z') ? static_cast<wchar_t>(wv[i] - L'A' + L'a') : wv[i];
                if (c != target[i]) {
                    return false;
                }
            }
            return true;
        };
        return equalsAsciiICase(L"qqnt.dll") || equalsAsciiICase(L"qqnt");
    }

    [[nodiscard]] auto ResolveWinProc(const wchar_t* primaryDll, const wchar_t* fallbackDll, const char* name) noexcept
            -> void* {
        for (const wchar_t* dll: {primaryDll, fallbackDll}) {
            if (auto* const mod = GetModuleHandleW(dll); mod != nullptr) {
                if (const auto fn = GetProcAddress(mod, name); fn != nullptr) {
                    return reinterpret_cast<void*>(fn);
                }
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool HasCmdlineToken(const std::wstring_view cmd, const std::wstring_view token) noexcept {
        std::size_t pos = 0;
        while ((pos = cmd.find(token, pos)) != std::wstring_view::npos) {
            const bool leftOk  = pos == 0 || cmd[pos - 1] == L' ' || cmd[pos - 1] == L'\t' || cmd[pos - 1] == L'"';
            const auto end     = pos + token.size();
            const bool rightOk = end == cmd.size() || cmd[end] == L' ' || cmd[end] == L'\t' || cmd[end] == L'"';
            if (leftOk && rightOk) {
                return true;
            }
            pos = end;
        }
        return false;
    }
#elif defined(CloverNT_SYSTEM_MACOS)
    [[nodiscard]] bool MatchesDarwinHostBaseName(const std::string_view baseName) noexcept {
        return ::CloverNT::Utils::IequalsAscii(baseName, "QQNT") ||
               ::CloverNT::Utils::IequalsAscii(baseName, "Electron Framework");
    }

    [[nodiscard]] auto ResolveDarwinImagePath(const mach_header_64* const mh) noexcept -> const char* {
        Dl_info info{};
        if (::dladdr(mh, &info) != 0 && info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
            return info.dli_fname;
        }
        const std::uint32_t count = ::_dyld_image_count();
        for (std::uint32_t i = 0; i < count; ++i) {
            if (reinterpret_cast<const mach_header_64*>(::_dyld_get_image_header(i)) == mh) {
                return ::_dyld_get_image_name(i);
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool MatchesDarwinHostImage(const mach_header_64* const mh) noexcept {
        const char* const rawPath = ResolveDarwinImagePath(mh);
        if (rawPath == nullptr || rawPath[0] == '\0') {
            return false;
        }
        std::string_view leaf{rawPath};
        if (const auto slash = leaf.rfind('/'); slash != std::string_view::npos) {
            leaf.remove_prefix(slash + 1);
        }
        return MatchesDarwinHostBaseName(leaf);
    }

    [[nodiscard]] bool IsDarwinHostRuntimeLoaded() noexcept {
        const std::uint32_t count = ::_dyld_image_count();
        for (std::uint32_t i = 0; i < count; ++i) {
            const char* const rawPath = ::_dyld_get_image_name(i);
            if (rawPath == nullptr) {
                continue;
            }
            std::string_view leaf{rawPath};
            if (const auto slash = leaf.rfind('/'); slash != std::string_view::npos) {
                leaf.remove_prefix(slash + 1);
            }
            if (MatchesDarwinHostBaseName(leaf)) {
                return true;
            }
        }
        return false;
    }
#elif defined(CloverNT_SYSTEM_LINUX)
    enum class LinuxProcessRole : std::uint8_t {
        Other = 0,
        Renderer,
        Zygote,
    };

    [[nodiscard]] auto InspectLinuxCmdline() noexcept -> LinuxProcessRole {
        const int fd = ::open("/proc/self/cmdline", O_RDONLY);
        if (fd < 0) {
            return LinuxProcessRole::Other;
        }

        bool hasRenderer = false;
        bool hasZygote   = false;
        bool excluded    = false;

        char        tok[32]{};
        std::size_t tokLen   = 0;
        bool        overflow = false;

        const auto commitToken = [&]() noexcept {
            if (!overflow && tokLen > 0) {
                const std::string_view arg(tok, tokLen);
                if (arg == "--type=renderer") {
                    hasRenderer = true;
                } else if (arg == "--type=zygote") {
                    hasZygote = true;
                } else if (arg == "--type=gpu-process" || arg == "--type=utility" || arg == "--type=crashpad-handler") {
                    excluded = true;
                }
            }
            tokLen   = 0;
            overflow = false;
        };

        char chunk[4096];
        for (;;) {
            const ssize_t n = ::read(fd, chunk, sizeof(chunk));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (n == 0) {
                break;
            }
            for (ssize_t i = 0; i < n; ++i) {
                if (chunk[i] == '\0') {
                    commitToken();
                    if (excluded) {
                        ::close(fd);
                        return LinuxProcessRole::Other;
                    }
                } else if (tokLen < sizeof(tok)) {
                    tok[tokLen++] = chunk[i];
                } else {
                    overflow = true;
                }
            }
        }
        ::close(fd);
        commitToken();

        if (excluded) {
            return LinuxProcessRole::Other;
        }
        if (hasRenderer) {
            return LinuxProcessRole::Renderer;
        }
        if (hasZygote) {
            return LinuxProcessRole::Zygote;
        }
        return LinuxProcessRole::Other;
    }
#endif

    enum class ContextTrust : std::uint8_t {
        NonWindow = 0,
        PermanentlyUntrusted,
        UntrustedWindow,
        TrustedMainWorld,
    };

    [[nodiscard]] auto ClassifyContext(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) -> ContextTrust {
        if (ctx.IsEmpty()) {
            return ContextTrust::NonWindow;
        }
        const v8::Context::Scope cs(ctx);
        const v8::TryCatch       tc(isolate);
        const auto               global = ctx->Global();
        if (global.IsEmpty()) {
            return ContextTrust::NonWindow;
        }
        v8::Local<v8::Value> winVal;
        if (!global->Get(ctx, v8::String::NewFromUtf8Literal(isolate, "window", v8::NewStringType::kInternalized))
                     .ToLocal(&winVal) ||
            !winVal->StrictEquals(global)) {
            return ContextTrust::NonWindow;
        }
        v8::Local<v8::Value> locVal;
        if (global->Get(ctx, v8::String::NewFromUtf8Literal(isolate, "location", v8::NewStringType::kInternalized))
                    .ToLocal(&locVal) &&
            locVal->IsObject()) {
            v8::Local<v8::Value> protoVal;
            if (locVal.As<v8::Object>()
                        ->Get(ctx,
                              v8::String::NewFromUtf8Literal(isolate, "protocol", v8::NewStringType::kInternalized))
                        .ToLocal(&protoVal) &&
                protoVal->IsString()) {
                const auto proto = ToStdString(isolate, protoVal);
                if (proto == "app:" || proto == "clover:") {
                    return ContextTrust::TrustedMainWorld;
                }
                if (proto == "http:" || proto == "https:" || proto == "devtools:" || proto == "chrome:" ||
                    proto == "chrome-extension:" || proto == "data:" || proto == "blob:" || proto == "file:") {
                    return ContextTrust::PermanentlyUntrusted;
                }
            }
        }
        if (global->HasOwnProperty(
                          ctx,
                          v8::String::NewFromUtf8Literal(isolate, "__clovernt_ipc__", v8::NewStringType::kInternalized))
                    .FromMaybe(false)) {
            return ContextTrust::TrustedMainWorld;
        }
        return ContextTrust::UntrustedWindow;
    }

    std::atomic<RendererAgent*> gAgentInstance{nullptr};

} // namespace

struct RendererAgent::Impl {
    std::atomic<bool>                  started{false};
    std::atomic<bool>                  hostHooked{false};
    std::atomic<bool>                  moduleBound{false};
    std::atomic<bool>                  bridgeRetryAttempted{false};
    std::atomic<bool>                  nativeRendererLibsLoaded{false};
    std::atomic<v8::Platform*>         v8Platform{nullptr};
    std::atomic<v8::Isolate*>          attachedIsolate{nullptr};
    std::shared_ptr<std::atomic<bool>> bridgeClientAlive{std::make_shared<std::atomic<bool>>(true)};
    BridgeIpc::NativeBridgeClient      bridgeClient;
    Subsystems::JsHookRuntime          jsHookRuntime;
    std::atomic<bool>                  jsHookAttachAttempted{false};
    std::shared_ptr<v8::TaskRunner>    foregroundTaskRunner;

#if defined(CloverNT_SYSTEM_LINUX)
    std::atomic<bool>  startedInZygote{false};
    std::atomic<pid_t> startPid{0};
#endif

    std::mutex                                            hookInstallMutex;
    std::mutex                                            bridgeConnectMutex;
    std::once_flag                                        shimBindOnce;
    std::array<v8::Global<v8::Context>, kContextCacheLen> seenContexts;
    std::size_t                                           seenContextsCursor{0};

    using InitPlatformFnSig         = void(v8::Platform*);
    using CompileScriptFnSig        = v8::MaybeLocal<v8::Script>(v8::Local<v8::Context>,
                                                                 v8::ScriptCompiler::Source*,
                                                                 v8::ScriptCompiler::CompileOptions,
                                                                 v8::ScriptCompiler::NoCacheReason);
    using CompileUnboundScriptFnSig = v8::MaybeLocal<v8::UnboundScript>(v8::Isolate*,
                                                                        v8::ScriptCompiler::Source*,
                                                                        v8::ScriptCompiler::CompileOptions,
                                                                        v8::ScriptCompiler::NoCacheReason);
    using CompileStreamedFnSig      = v8::MaybeLocal<v8::Script>(v8::Local<v8::Context>,
                                                                 v8::ScriptCompiler::StreamedSource*,
                                                                 v8::Local<v8::String>,
                                                                 const v8::ScriptOrigin&);
    using CompileModuleFnSig        = v8::MaybeLocal<v8::Module>(v8::Isolate*,
                                                                 v8::ScriptCompiler::Source*,
                                                                 v8::ScriptCompiler::CompileOptions,
                                                                 v8::ScriptCompiler::NoCacheReason);
    using CompileModuleStreamedSig  = v8::MaybeLocal<v8::Module>(v8::Local<v8::Context>,
                                                                 v8::ScriptCompiler::StreamedSource*,
                                                                 v8::Local<v8::String>,
                                                                 const v8::ScriptOrigin&);
    using CompileFunctionFnSig      = v8::MaybeLocal<v8::Function>(v8::Local<v8::Context>,
                                                                   v8::ScriptCompiler::Source*,
                                                                   std::size_t,
                                                                   v8::Local<v8::String>[],
                                                                   std::size_t,
                                                                   v8::Local<v8::Object>[],
                                                                   v8::ScriptCompiler::CompileOptions,
                                                                   v8::ScriptCompiler::NoCacheReason);
#if defined(CloverNT_SYSTEM_WINDOWS)
    using LoadLibraryExWSig = HMODULE                          WINAPI(LPCWSTR, HANDLE, DWORD);
    std::optional<Mortis::InlineHookHandle<LoadLibraryExWSig>> loadLibraryExWHook;
    std::atomic<bool>                                          loadLibraryHookReleased{false};
#endif

    std::optional<Mortis::InlineHookHandle<InitPlatformFnSig>>         initPlatformHook;
    std::optional<Mortis::InlineHookHandle<CompileScriptFnSig>>        compileScriptHook;
    std::optional<Mortis::InlineHookHandle<CompileUnboundScriptFnSig>> compileUnboundScriptHook;
    std::optional<Mortis::InlineHookHandle<CompileStreamedFnSig>>      compileStreamedHook;
    std::optional<Mortis::InlineHookHandle<CompileModuleFnSig>>        compileModuleHook;
    std::optional<Mortis::InlineHookHandle<CompileModuleStreamedSig>>  compileModuleStreamedHook;
    std::optional<Mortis::InlineHookHandle<CompileFunctionFnSig>>      compileFunctionHook;

    static inline std::atomic<Impl*> sSelf{nullptr};

#if defined(CloverNT_SYSTEM_LINUX)
    [[nodiscard]] bool isInZygoteParent() const noexcept {
        return startedInZygote.load(std::memory_order_acquire) &&
               ::getpid() == startPid.load(std::memory_order_acquire);
    }

    static void OnPosixForkChild() noexcept {
        if (auto* const self = sSelf.load(std::memory_order_acquire); self != nullptr) {
            self->attachedIsolate.store(nullptr, std::memory_order_relaxed);
            self->jsHookAttachAttempted.store(false, std::memory_order_relaxed);
            self->bridgeRetryAttempted.store(false, std::memory_order_relaxed);
            self->nativeRendererLibsLoaded.store(false, std::memory_order_relaxed);
            self->seenContextsCursor = 0;
        }
    }
#endif

    void loadNativeRendererLibs() noexcept {
#if defined(CloverNT_SYSTEM_LINUX)
        if (isInZygoteParent()) {
            return;
        }
#endif
        if (nativeRendererLibsLoaded.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        try {
            const auto libs = ReadRendererNativeLibs();
            for (const auto& libPath: libs) {
                if (libPath.empty()) {
                    continue;
                }
                using OptionalEntryFn = void (*)();
#if defined(CloverNT_SYSTEM_WINDOWS)
                const auto wide = libPath.wstring();
                HMODULE    mod  = LoadLibraryExW(wide.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
                if (mod == nullptr) {
                    mod = LoadLibraryW(wide.c_str());
                }
                if (mod != nullptr) {
                    if (auto* fn = reinterpret_cast<OptionalEntryFn>(GetProcAddress(mod, "clovernt_renderer_load"));
                        fn != nullptr) {
                        try {
                            fn();
                        } catch (...) {}
                    }
                }
#else
                const auto rawPath = libPath.string();
                void*      handle  = ::dlopen(rawPath.c_str(), RTLD_NOW | RTLD_LOCAL);
                if (handle != nullptr) {
                    if (auto* fn = reinterpret_cast<OptionalEntryFn>(::dlsym(handle, "clovernt_renderer_load"));
                        fn != nullptr) {
                        try {
                            fn();
                        } catch (...) {}
                    }
                }
#endif
            }
        } catch (...) {}
    }

    [[nodiscard]] bool hasAnyCompileHook() const noexcept {
        return compileScriptHook.has_value() || compileUnboundScriptHook.has_value() ||
               compileStreamedHook.has_value() || compileModuleHook.has_value() ||
               compileModuleStreamedHook.has_value() || compileFunctionHook.has_value();
    }

    [[nodiscard]] bool isContextCached(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) const noexcept {
        if (attachedIsolate.load(std::memory_order_acquire) != isolate) {
            return false;
        }
        const auto raw = JsHook::V8AbiLayout::unwrapData(ctx);
        if (raw == 0) {
            return false;
        }
        for (const auto& g: seenContexts) {
            if (JsHook::V8AbiLayout::readGlobalRaw(g) == raw) {
                return true;
            }
        }
        return false;
    }

    void cacheContext(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) noexcept {
        if (attachedIsolate.load(std::memory_order_acquire) != isolate) {
            return;
        }
        const auto raw = JsHook::V8AbiLayout::unwrapData(ctx);
        if (raw == 0) {
            return;
        }
        for (const auto& g: seenContexts) {
            if (JsHook::V8AbiLayout::readGlobalRaw(g) == raw) {
                return;
            }
        }
        std::size_t slot = kContextCacheLen;
        for (std::size_t i = 0; i < kContextCacheLen; ++i) {
            if (seenContexts[i].IsEmpty()) {
                slot = i;
                break;
            }
        }
        if (slot == kContextCacheLen) {
            slot               = seenContextsCursor;
            seenContextsCursor = (seenContextsCursor + 1) % kContextCacheLen;
        }
        seenContexts[slot].Reset(isolate, ctx);
        seenContexts[slot].SetWeak();
    }

    void tryConnectBridgeNonBlocking() {
        if (bridgeClient.isConnected()) {
            return;
        }
        std::lock_guard lock(bridgeConnectMutex);
        if (!bridgeClient.isConnected()) {
            (void) bridgeClient.connect({}, 0);
        }
    }

    static void DetourInitPlatform(Mortis::OriginalFunction<InitPlatformFnSig>& orig, v8::Platform* platform) {
        if (auto* self = sSelf.load(std::memory_order_acquire); self != nullptr) {
            if (platform != nullptr) {
                self->v8Platform.store(platform, std::memory_order_release);
            }
            if (!self->nativeRendererLibsLoaded.load(std::memory_order_acquire)) {
                self->loadNativeRendererLibs();
            }
        }
        orig(platform);
    }

    void maybeAttachToContext(v8::Isolate* isolate, v8::Local<v8::Context> explicitCtx = {}) {
        if (!started.load(std::memory_order_acquire)) {
            return;
        }
#if defined(CloverNT_SYSTEM_LINUX)
        if (isInZygoteParent()) {
            return;
        }
#endif
        if (!nativeRendererLibsLoaded.load(std::memory_order_acquire)) {
            loadNativeRendererLibs();
        }
        if (!moduleBound.load(std::memory_order_acquire)) {
            bindShim();
            if (!moduleBound.load(std::memory_order_acquire)) {
                return;
            }
        }
        if (isolate == nullptr) {
            isolate = v8::Isolate::GetCurrent();
            if (isolate == nullptr) {
                return;
            }
        }
        if (auto* mainIso = attachedIsolate.load(std::memory_order_acquire); mainIso != nullptr && mainIso != isolate) {
            return;
        }
#if defined(CloverNT_SYSTEM_WINDOWS)
        if (hostHooked.load(std::memory_order_acquire) &&
            !loadLibraryHookReleased.exchange(true, std::memory_order_acq_rel)) {
            std::lock_guard lock(hookInstallMutex);
            loadLibraryExWHook.reset();
        }
#endif

        if (!explicitCtx.IsEmpty() && isContextCached(isolate, explicitCtx)) {
            return;
        }

        const v8::HandleScope hs(isolate);
        const auto            ctx = !explicitCtx.IsEmpty() ? explicitCtx : isolate->GetCurrentContext();
        if (ctx.IsEmpty() || isContextCached(isolate, ctx)) {
            return;
        }
        const auto global = ctx->Global();
        if (global.IsEmpty()) {
            return;
        }

        const auto trust = ClassifyContext(isolate, ctx);
        if (trust == ContextTrust::NonWindow || trust == ContextTrust::PermanentlyUntrusted) {
            cacheContext(isolate, ctx);
            return;
        }
        if (trust != ContextTrust::TrustedMainWorld) {
            return;
        }

        v8::Isolate* expectedIso = nullptr;
        if (!attachedIsolate.compare_exchange_strong(expectedIso, isolate, std::memory_order_acq_rel) &&
            expectedIso != isolate) {
            return;
        }

        const v8::Context::Scope cs(ctx);
        const v8::TryCatch       tc(isolate);

        const auto jhKey =
                v8::String::NewFromUtf8Literal(isolate, "__cloverntNativeJsHook__", v8::NewStringType::kInternalized);
        const auto bridgeKey =
                v8::String::NewFromUtf8Literal(isolate, "__cloverntNativeBridge__", v8::NewStringType::kInternalized);

        bool jsHookInstalled = global->HasOwnProperty(ctx, jhKey).FromMaybe(false);
        bool bridgeInstalled = global->HasOwnProperty(ctx, bridgeKey).FromMaybe(false);

        if (!jsHookInstalled) {
            if (!jsHookAttachAttempted.exchange(true, std::memory_order_acq_rel)) {
                (void) jsHookRuntime.ensureAttached(isolate, ctx, true);
            }
            if (jsHookRuntime.isReady()) {
                if (v8::Local<v8::Object> jhObj;
                    JsHook::CreateJsHookV8Object(isolate, ctx, &jsHookRuntime, "renderer").ToLocal(&jhObj)) {
                    v8::PropertyDescriptor desc(jhObj, false);
                    jsHookInstalled = global->DefineProperty(ctx, jhKey, desc).FromMaybe(false);
                }
            }
        }

        if (!bridgeInstalled) {
            if (!foregroundTaskRunner) {
                if (auto* plat = v8Platform.load(std::memory_order_acquire); plat != nullptr) {
                    foregroundTaskRunner = plat->GetForegroundTaskRunner(isolate);
                }
            }
            if (!bridgeClient.isConnected() && !bridgeRetryAttempted.exchange(true, std::memory_order_acq_rel)) {
                tryConnectBridgeNonBlocking();
            }
            if (foregroundTaskRunner) {
                if (v8::Local<v8::Object> brObj;
                    BridgeIpc::CreateNativeBridgeV8Object(
                            isolate, ctx, &bridgeClient, foregroundTaskRunner, bridgeClientAlive)
                            .ToLocal(&brObj)) {
                    v8::PropertyDescriptor desc(brObj, false);
                    bridgeInstalled = global->DefineProperty(ctx, bridgeKey, desc).FromMaybe(false);
                }
            }
        }

        if (jsHookInstalled && (bridgeInstalled || v8Platform.load(std::memory_order_acquire) == nullptr)) {
            cacheContext(isolate, ctx);
        }
    }

    static void RunGuardedAttach(v8::Isolate* isolate, v8::Local<v8::Context> ctx) noexcept {
        auto* self = sSelf.load(std::memory_order_acquire);
        if (self == nullptr || !self->started.load(std::memory_order_acquire)) {
            return;
        }
        thread_local bool sInAttach = false;
        if (sInAttach) {
            return;
        }
        const ScopedBoolGuard guard(sInAttach);
        try {
            self->maybeAttachToContext(isolate, ctx);
        } catch (...) {}
    }

    static v8::MaybeLocal<v8::Script> DetourCompileScript(Mortis::OriginalFunction<CompileScriptFnSig>& orig,
                                                          v8::Local<v8::Context>                        context,
                                                          v8::ScriptCompiler::Source*                   source,
                                                          v8::ScriptCompiler::CompileOptions            options,
                                                          v8::ScriptCompiler::NoCacheReason             reason) {
        if (!context.IsEmpty()) {
            RunGuardedAttach(nullptr, context);
        }
        return orig(context, source, options, reason);
    }

    static v8::MaybeLocal<v8::UnboundScript>
    DetourCompileUnboundScript(const Mortis::OriginalFunction<CompileUnboundScriptFnSig>& orig,
                               v8::Isolate*                                               isolate,
                               v8::ScriptCompiler::Source*                                source,
                               const v8::ScriptCompiler::CompileOptions                   options,
                               const v8::ScriptCompiler::NoCacheReason                    reason) {
        if (isolate != nullptr) {
            RunGuardedAttach(isolate, {});
        }
        return orig(isolate, source, options, reason);
    }

    static v8::MaybeLocal<v8::Script> DetourCompileStreamed(Mortis::OriginalFunction<CompileStreamedFnSig>& orig,
                                                            v8::Local<v8::Context>                          context,
                                                            v8::ScriptCompiler::StreamedSource*             source,
                                                            v8::Local<v8::String>                           fullSource,
                                                            const v8::ScriptOrigin&                         origin) {
        if (!context.IsEmpty()) {
            RunGuardedAttach(nullptr, context);
        }
        return orig(context, source, fullSource, origin);
    }

    static v8::MaybeLocal<v8::Module> DetourCompileModule(Mortis::OriginalFunction<CompileModuleFnSig>& orig,
                                                          v8::Isolate*                                  isolate,
                                                          v8::ScriptCompiler::Source*                   source,
                                                          v8::ScriptCompiler::CompileOptions            options,
                                                          v8::ScriptCompiler::NoCacheReason             reason) {
        if (isolate != nullptr) {
            RunGuardedAttach(isolate, {});
        }
        return orig(isolate, source, options, reason);
    }

    static v8::MaybeLocal<v8::Module>
    DetourCompileModuleStreamed(Mortis::OriginalFunction<CompileModuleStreamedSig>& orig,
                                v8::Local<v8::Context>                              context,
                                v8::ScriptCompiler::StreamedSource*                 source,
                                v8::Local<v8::String>                               fullSource,
                                const v8::ScriptOrigin&                             origin) {
        if (!context.IsEmpty()) {
            RunGuardedAttach(nullptr, context);
        }
        return orig(context, source, fullSource, origin);
    }

    static v8::MaybeLocal<v8::Function> DetourCompileFunction(Mortis::OriginalFunction<CompileFunctionFnSig>& orig,
                                                              v8::Local<v8::Context>                          context,
                                                              v8::ScriptCompiler::Source*                     source,
                                                              std::size_t                                     argCount,
                                                              v8::Local<v8::String>                           args[],
                                                              std::size_t                                     extCount,
                                                              v8::Local<v8::Object>                           exts[],
                                                              v8::ScriptCompiler::CompileOptions              options,
                                                              v8::ScriptCompiler::NoCacheReason               reason) {
        if (!context.IsEmpty()) {
            RunGuardedAttach(nullptr, context);
        }
        return orig(context, source, argCount, args, extCount, exts, options, reason);
    }

    void installV8Hooks() {
        std::lock_guard lock(hookInstallMutex);
        auto            tryHook = [&]<class Sig>(std::optional<Mortis::InlineHookHandle<Sig>>& slot,
                                                 const std::string_view                        demangled,
                                                 auto                                          detour) {
            if (slot.has_value()) {
                return;
            }
            if (void* p = Shim::Resolve(demangled); p != nullptr) {
                if (auto h = Mortis::InlineHook::Create<Sig>(reinterpret_cast<Mortis::Address>(p), detour, 10)) {
                    slot.emplace(std::move(*h));
                }
            }
        };

        tryHook(initPlatformHook, "v8::V8::InitializePlatform(v8::Platform*)", &DetourInitPlatform);
        tryHook(compileScriptHook,
                "v8::ScriptCompiler::Compile(v8::Local<v8::Context>, v8::ScriptCompiler::Source*, "
                "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                &DetourCompileScript);
        tryHook(compileUnboundScriptHook,
                "v8::ScriptCompiler::CompileUnboundScript(v8::Isolate*, v8::ScriptCompiler::Source*, "
                "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                &DetourCompileUnboundScript);
        tryHook(compileStreamedHook,
                "v8::ScriptCompiler::Compile(v8::Local<v8::Context>, v8::ScriptCompiler::StreamedSource*, "
                "v8::Local<v8::String>, v8::ScriptOrigin const&)",
                &DetourCompileStreamed);
        tryHook(compileModuleHook,
                "v8::ScriptCompiler::CompileModule(v8::Isolate*, v8::ScriptCompiler::Source*, "
                "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                &DetourCompileModule);
        tryHook(compileModuleStreamedHook,
                "v8::ScriptCompiler::CompileModule(v8::Local<v8::Context>, v8::ScriptCompiler::StreamedSource*, "
                "v8::Local<v8::String>, v8::ScriptOrigin const&)",
                &DetourCompileModuleStreamed);
        tryHook(compileFunctionHook,
                "v8::ScriptCompiler::CompileFunction(v8::Local<v8::Context>, v8::ScriptCompiler::Source*, size_t, "
                "v8::Local<v8::String>*, size_t, v8::Local<v8::Object>*, v8::ScriptCompiler::CompileOptions, "
                "v8::ScriptCompiler::NoCacheReason)",
                &DetourCompileFunction);
    }

    void bindShim() {
        std::call_once(shimBindOnce, [this] {
            (void) Shim::BindModule(nullptr,
                                    Shim::BindOptions{
                                            .moduleLabel     = "CloverRenderer",
                                            .installTripwire = false,
                                            .strict          = false,
                                    });
            installV8Hooks();
            moduleBound.store(true, std::memory_order_release);
        });
    }

    void onHostRuntimeLoaded(const bool inDllMain = false) {
        if (!inDllMain && !nativeRendererLibsLoaded.load(std::memory_order_acquire)) {
            loadNativeRendererLibs();
        }
        if (hostHooked.load(std::memory_order_acquire)) {
            return;
        }
        Shim::RefreshExports();
        installV8Hooks();
        if (initPlatformHook.has_value() || hasAnyCompileHook()) {
            hostHooked.store(true, std::memory_order_release);
        }
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    static HMODULE WINAPI DetourLoadLibraryExW(Mortis::OriginalFunction<LoadLibraryExWSig>& orig,
                                               LPCWSTR                                      lpLibFileName,
                                               HANDLE                                       hFile,
                                               DWORD                                        dwFlags) {
        const HMODULE   mod  = orig(lpLibFileName, hFile, dwFlags);
        auto* const     self = sSelf.load(std::memory_order_acquire);
        constexpr DWORD kNonExecFlags =
                LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE;
        if (mod != nullptr && self != nullptr && !self->hostHooked.load(std::memory_order_relaxed) &&
            lpLibFileName != nullptr && (dwFlags & kNonExecFlags) == 0 && IsQqntDllPath(lpLibFileName)) {
            thread_local bool sInQqntHook = false;
            if (!sInQqntHook && self->started.load(std::memory_order_acquire)) {
                const ScopedBoolGuard guard(sInQqntHook);
                try {
                    self->onHostRuntimeLoaded();
                } catch (...) {}
            }
        }
        return mod;
    }
#elif defined(CloverNT_SYSTEM_MACOS)
    static void OnDyldImageAdded(const struct mach_header* const mh, const std::intptr_t) {
        if (mh == nullptr || mh->magic != MH_MAGIC_64) {
            return;
        }
        auto* const self = sSelf.load(std::memory_order_acquire);
        if (self == nullptr || !self->started.load(std::memory_order_acquire) ||
            self->hostHooked.load(std::memory_order_relaxed)) {
            return;
        }
        if (!MatchesDarwinHostImage(reinterpret_cast<const mach_header_64*>(mh))) {
            return;
        }
        thread_local bool sInDyldHook = false;
        if (sInDyldHook) {
            return;
        }
        const ScopedBoolGuard guard(sInDyldHook);
        try {
            self->onHostRuntimeLoaded();
        } catch (...) {}
    }
#endif

    void armHooksDirectly() {
#if defined(CloverNT_SYSTEM_WINDOWS)
        if (GetModuleHandleW(L"QQNT.dll") != nullptr) {
            onHostRuntimeLoaded(/*inDllMain=*/true);
            return;
        }
        if (void* llExW = ResolveWinProc(L"kernelbase.dll", L"kernel32.dll", "LoadLibraryExW"); llExW != nullptr) {
            std::lock_guard lock(hookInstallMutex);
            if (auto h = Mortis::InlineHook::Create<LoadLibraryExWSig>(reinterpret_cast<Mortis::Address>(llExW),
                                                                       &DetourLoadLibraryExW)) {
                loadLibraryExWHook.emplace(std::move(*h));
            }
        }
        if (GetModuleHandleW(L"QQNT.dll") != nullptr) {
            onHostRuntimeLoaded(/*inDllMain=*/true);
        }
#elif defined(CloverNT_SYSTEM_MACOS)
        if (IsDarwinHostRuntimeLoaded()) {
            onHostRuntimeLoaded(/*inDllMain=*/false);
            if (hostHooked.load(std::memory_order_acquire)) {
                return;
            }
        }
        static std::once_flag sDyldRegistered;
        std::call_once(sDyldRegistered, [] { ::_dyld_register_func_for_add_image(&OnDyldImageAdded); });
#else
        onHostRuntimeLoaded(/*inDllMain=*/false);
#endif
    }
};

RendererAgent::RendererAgent() : mImpl(std::make_unique<Impl>()) {
    gAgentInstance.store(this, std::memory_order_release);
}

RendererAgent::~RendererAgent() {
    if (Utils::System::IsProcessShuttingDown()) {
        stop(UnloadReason::ProcessTerminating);
        gAgentInstance.store(nullptr, std::memory_order_release);
        (void) mImpl.release();
        return;
    }
    stop(UnloadReason::DynamicUnload);
    gAgentInstance.store(nullptr, std::memory_order_release);
}

auto RendererAgent::Instance() -> RendererAgent& {
    static RendererAgent agent;
    return agent;
}

void RendererAgent::StopIfStarted(const UnloadReason reason) noexcept {
    if (auto* agent = gAgentInstance.load(std::memory_order_acquire); agent != nullptr) {
        agent->stop(reason);
    }
}

bool RendererAgent::IsRendererProcess() noexcept {
#if defined(CloverNT_SYSTEM_WINDOWS)
    const wchar_t* cmd = GetCommandLineW();
    if (cmd == nullptr) {
        return false;
    }
    const std::wstring_view sv(cmd);
    return HasCmdlineToken(sv, L"--type=renderer") && !HasCmdlineToken(sv, L"--type=gpu-process") &&
           !HasCmdlineToken(sv, L"--type=utility") && !HasCmdlineToken(sv, L"--type=crashpad-handler");
#elif defined(CloverNT_SYSTEM_MACOS)
    const auto* const argcPtr = ::_NSGetArgc();
    const auto* const argvPtr = ::_NSGetArgv();
    if (argcPtr == nullptr || argvPtr == nullptr || *argvPtr == nullptr) {
        return false;
    }
    const int          argc        = *argcPtr;
    char* const* const argv        = *argvPtr;
    bool               hasRenderer = false;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            continue;
        }
        const std::string_view arg(argv[i]);
        if (arg == "--type=renderer") {
            hasRenderer = true;
        } else if (arg == "--type=gpu-process" || arg == "--type=utility" || arg == "--type=crashpad-handler") {
            return false;
        }
    }
    return hasRenderer;
#else
    return InspectLinuxCmdline() == LinuxProcessRole::Renderer;
#endif
}

bool RendererAgent::IsZygoteProcess() noexcept {
#if defined(CloverNT_SYSTEM_LINUX)
    return InspectLinuxCmdline() == LinuxProcessRole::Zygote;
#else
    return false;
#endif
}

bool RendererAgent::ShouldActivateInCurrentProcess() noexcept {
#if defined(CloverNT_SYSTEM_LINUX)
    const auto role = InspectLinuxCmdline();
    return role == LinuxProcessRole::Renderer || role == LinuxProcessRole::Zygote;
#else
    return IsRendererProcess();
#endif
}

void RendererAgent::start() {
    if (mImpl->started.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (mImpl->bridgeClientAlive) {
        mImpl->bridgeClientAlive->store(true, std::memory_order_release);
    }
#if defined(CloverNT_SYSTEM_LINUX)
    mImpl->startedInZygote.store(IsZygoteProcess(), std::memory_order_release);
    mImpl->startPid.store(::getpid(), std::memory_order_release);
    static std::once_flag sAtForkRegistered;
    std::call_once(sAtForkRegistered, [] { (void) ::pthread_atfork(nullptr, nullptr, &Impl::OnPosixForkChild); });
#endif
    Impl::sSelf.store(mImpl.get(), std::memory_order_release);
    mImpl->armHooksDirectly();
}

void RendererAgent::stop(const UnloadReason reason) noexcept {
    if (!mImpl || !mImpl->started.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (mImpl->bridgeClientAlive) {
        mImpl->bridgeClientAlive->store(false, std::memory_order_release);
    }
    auto* expected = mImpl.get();
    Impl::sSelf.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);

    const bool fastShutdown = reason == UnloadReason::ProcessTerminating || reason == UnloadReason::ProcessExit ||
                              Utils::System::IsProcessShuttingDown();
    if (fastShutdown) {
        mImpl->jsHookRuntime.detachIsolate();
        mImpl->attachedIsolate.store(nullptr, std::memory_order_release);
        mImpl->bridgeClient.disconnect();
        return;
    }

    {
        std::lock_guard lock(mImpl->hookInstallMutex);
#if defined(CloverNT_SYSTEM_WINDOWS)
        mImpl->loadLibraryExWHook.reset();
        mImpl->loadLibraryHookReleased.store(false, std::memory_order_release);
#endif
        mImpl->compileFunctionHook.reset();
        mImpl->compileModuleStreamedHook.reset();
        mImpl->compileModuleHook.reset();
        mImpl->compileStreamedHook.reset();
        mImpl->compileUnboundScriptHook.reset();
        mImpl->compileScriptHook.reset();
        mImpl->initPlatformHook.reset();
    }
    mImpl->hostHooked.store(false, std::memory_order_release);
    mImpl->jsHookAttachAttempted.store(false, std::memory_order_release);
    mImpl->bridgeRetryAttempted.store(false, std::memory_order_release);
    mImpl->jsHookRuntime.detachIsolate();
    mImpl->attachedIsolate.store(nullptr, std::memory_order_release);
    for (auto& g: mImpl->seenContexts) {
        g.Reset();
    }
    mImpl->seenContextsCursor = 0;
    mImpl->bridgeClient.disconnect();
    mImpl->foregroundTaskRunner.reset();
}

} // namespace CloverNT::Core::Renderer
