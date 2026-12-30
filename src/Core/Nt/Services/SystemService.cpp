#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>
#include <CloverNT/Nt/Services/SystemService.hpp>
#include <CloverNT/Runtime/Host.h>

#include <filesystem>
#include <format>
#include <utility>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <Windows.h>
#else
    #include <sys/utsname.h>
    #include <unistd.h>
#endif

namespace CloverNT::Nt {

using namespace Core::Nt;

auto SystemService::getVersionInfo() const -> VersionInfo {
    const auto env = Host::GetEnvironment();
    return VersionInfo{
            .appName         = "CloverNT",
            .appVersion      = CLOVERNT_VERSION_FULL,
            .protocolVersion = CloverQQVersion(),
            .runtimeMode     = env.mode,
            .qqVersion       = env.qqVersion,
            .buildId         = env.buildId,
    };
}

auto SystemService::getStatus() const -> RuntimeStatusInfo {
    const auto self = NtStore::instance().getSelfAccount();
    const auto env  = Host::GetEnvironment();
    return RuntimeStatusInfo{
            .online           = Client().auth().isOnline(),
            .good             = Client().isReady(),
            .mode             = env.mode,
            .phase            = Host::GetPhase(),
            .selfUin          = self.uin,
            .selfUid          = self.uid,
            .messagesReceived = NtStore::instance().messagesReceived(),
            .messagesSent     = NtStore::instance().messagesSent(),
            .lastMessageTime  = NtStore::instance().lastMessageTime(),
            .uptimeMs         = NtStore::instance().uptimeMs(),
    };
}

auto SystemService::getDeviceInfo() const -> DeviceInfo {
    const auto  env = Host::GetEnvironment();
    std::string devName;
    std::string osVer;
    using GetCfgFn = CloverBool(CloverNT_KERNEL_CALL*)(CloverHeadlessConfigSnapshot*);
    if (const auto fn = reinterpret_cast<GetCfgFn>(Host::ResolveHostSymbol("CloverHostGetHeadlessConfig"))) {
        CloverHeadlessConfigSnapshot snap{};
        if (fn(&snap) != 0) {
            if (snap.hostName != nullptr && snap.hostName[0] != '\0') {
                devName = snap.hostName;
            }
            if (snap.osVersion != nullptr && snap.osVersion[0] != '\0') {
                osVer = snap.osVersion;
            }
        }
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    if (devName.empty()) {
        wchar_t wbuf[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD   wlen = MAX_COMPUTERNAME_LENGTH + 1;
        if (GetComputerNameW(wbuf, &wlen) != 0 && wlen > 0) {
            const int u8Len =
                    WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
            if (u8Len > 0) {
                devName.resize(static_cast<std::size_t>(u8Len));
                WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(wlen), devName.data(), u8Len, nullptr, nullptr);
            }
        }
    }
    if (osVer.empty()) {
        struct NtOsVersionInfoW {
            ULONG dwOSVersionInfoSize;
            ULONG dwMajorVersion;
            ULONG dwMinorVersion;
            ULONG dwBuildNumber;
            ULONG dwPlatformId;
            WCHAR szCSDVersion[128];
        };
        using RtlGetVersionFn = LONG(WINAPI*)(NtOsVersionInfoW*);
        if (auto* const ntdll = GetModuleHandleW(L"ntdll.dll")) {
            if (const auto rtlGetVer = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))) {
                NtOsVersionInfoW osv{};
                osv.dwOSVersionInfoSize = sizeof(osv);
                if (rtlGetVer(&osv) == 0) {
                    osVer = std::format("Windows {}.{}.{}", osv.dwMajorVersion, osv.dwMinorVersion, osv.dwBuildNumber);
                }
            }
        }
    }
#else
    struct utsname uts{};
    const bool     hasUts = (uname(&uts) == 0);
    if (devName.empty()) {
        if (hasUts && uts.nodename[0] != '\0') {
            devName = uts.nodename;
        } else {
            char hbuf[256]{};
            if (gethostname(hbuf, sizeof(hbuf) - 1) == 0 && hbuf[0] != '\0') {
                devName = hbuf;
            }
        }
    }
    if (osVer.empty() && hasUts && uts.sysname[0] != '\0') {
        osVer = uts.release[0] != '\0' ? std::format("{} {}", uts.sysname, uts.release) : std::string{uts.sysname};
    }
#endif

    if (devName.empty()) {
        devName = "CloverNT";
    }
    if (osVer.empty()) {
        osVer = env.platform;
    }

    return DeviceInfo{
            .platform      = env.platform,
            .arch          = env.arch,
            .deviceName    = std::move(devName),
            .osVersion     = std::move(osVer),
            .kernelVersion = env.qqVersion,
    };
}

bool SystemService::canSendImage() const noexcept {
    return Client().isReady();
}

bool SystemService::canSendRecord() const noexcept {
    return Client().isReady();
}

auto SystemService::getServerTimeMs() const -> Async::Future<std::int64_t> {
    auto res = co_await CallKernel<std::int64_t>(
            "MSFService",
            "getServerTime",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                auto t = ToInt64(ctx, val, 0);
                if (t > 0 && t < 10'000'000'000LL) {
                    t *= 1000LL;
                }
                return t;
            },
            false);
    if (res && *res > 0) {
        co_return *res;
    }
    co_return NowEpochMillis();
}

auto SystemService::getMsfStatus() const -> Async::Future<std::int32_t> {
    const auto res = co_await CallKernel<std::int32_t>(
            "MSFService",
            "getMsfStatus",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val.IsEmpty() || (!val->IsNumber() && !val->IsBigInt())) {
                    return std::int32_t{-1};
                }
                return ToInt32(ctx, val, -1);
            },
            false);
    if (res && *res >= 0) {
        co_return *res;
    }
    // 0=kConnecting, 1=kConnected, 2=kDisconnected, 3=kClosed
    co_return Client().auth().isOnline() ? 1 : 2;
}

auto SystemService::computeFileMd5(std::string filePath) const -> Async::Future<std::string> {
    return NtSubsystem::IoPool().submit([filePath = std::move(filePath)]() -> Expected<std::string> {
        if (!filePath.empty() && !filePath.starts_with("http://") && !filePath.starts_with("https://") &&
            !filePath.starts_with("base64://") && !filePath.starts_with("data:") && !filePath.starts_with("file://")) {
            const auto direct = Utf8ToPath(filePath);
            if (std::error_code ec;
                std::filesystem::exists(direct, ec) && std::filesystem::is_regular_file(direct, ec)) {
                return Md5FileHex(direct);
            }
        }
        auto resolved = ResolveMediaResource(filePath, "bin");
        if (!resolved) {
            return Unexpected(resolved.error());
        }
        return std::move(resolved->md5Hex);
    });
}

auto SystemService::computeFileSha1(std::string filePath) const -> Async::Future<std::string> {
    return NtSubsystem::IoPool().submit([filePath = std::move(filePath)]() -> Expected<std::string> {
        if (!filePath.empty() && !filePath.starts_with("http://") && !filePath.starts_with("https://") &&
            !filePath.starts_with("base64://") && !filePath.starts_with("data:") && !filePath.starts_with("file://")) {
            const auto direct = Utf8ToPath(filePath);
            if (std::error_code ec;
                std::filesystem::exists(direct, ec) && std::filesystem::is_regular_file(direct, ec)) {
                return Sha1FileHex(direct);
            }
        }
        auto resolved = ResolveMediaResource(filePath, "bin");
        if (!resolved) {
            return Unexpected(resolved.error());
        }
        return std::move(resolved->sha1Hex);
    });
}

auto SystemService::trimWorkingSet() const -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                if (const auto util = NtSessionBridge::instance().wrapperUtil(iso, ctx); !util.IsEmpty()) {
#if defined(CloverNT_SYSTEM_WINDOWS)
                    const auto pid = static_cast<std::uint32_t>(GetCurrentProcessId());
#else
                    const auto pid = static_cast<std::uint32_t>(getpid());
#endif
                    v8::Local<v8::Value> args[1] = {v8::Integer::NewFromUnsigned(iso, pid)};
                    (void) CallMethod(ctx, util, "emptyWorkingSet", args);
                }
                p.resolve();
            });
}

auto SystemService::callOidb(const std::uint32_t       cmd,
                             const std::uint32_t       serviceType,
                             std::vector<std::uint8_t> body,
                             const std::uint32_t       timeoutMs) const -> Async::Future<std::vector<std::uint8_t>> {
    return Protocol::CallOidb(cmd, serviceType, std::move(body), timeoutMs);
}

auto SystemService::sendMsfRequest(std::string               command,
                                   std::vector<std::uint8_t> body,
                                   const std::uint32_t timeoutMs) const -> Async::Future<std::vector<std::uint8_t>> {
    return Protocol::SendRawSso(std::move(command), std::move(body), timeoutMs);
}

} // namespace CloverNT::Nt
