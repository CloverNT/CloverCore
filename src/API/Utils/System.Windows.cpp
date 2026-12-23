#include <CloverNT/API/Utils/System.hpp>

#include <atomic>
#include <cstddef>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <Windows.h>

// __ImageBase is a linker-provided pseudo-symbol; its name is fixed by the toolchain.
// NOLINTNEXTLINE(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
extern "C" char                               __ImageBase;
extern "C" __declspec(dllimport) DWORD WINAPI K32GetMappedFileNameW(HANDLE, LPVOID, LPWSTR, DWORD);

namespace CloverNT::Detail {

void DisableThreadLibraryCalls(const ModuleHandle module) noexcept {
    if (module != nullptr) {
        (void) ::DisableThreadLibraryCalls(static_cast<HMODULE>(module));
    }
}

} // namespace CloverNT::Detail

namespace CloverNT::Utils::System::Detail {

namespace {

    std::atomic gProcessTerminating{false};

    using RtlDllShutdownInProgressFn = BOOLEAN(NTAPI*)();

    auto GetRtlDllShutdownInProgressFn() noexcept -> RtlDllShutdownInProgressFn {
        static const RtlDllShutdownInProgressFn fn = []() noexcept -> RtlDllShutdownInProgressFn {
            if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
                if (auto* const proc = ::GetProcAddress(ntdll, "RtlDllShutdownInProgress")) {
                    return reinterpret_cast<RtlDllShutdownInProgressFn>(reinterpret_cast<void*>(proc));
                }
            }
            return nullptr;
        }();
        return fn;
    }

} // namespace

void InitializeProcessShutdownProbe() noexcept {
    (void) GetRtlDllShutdownInProgressFn();
}

void MarkProcessTerminating() noexcept {
    gProcessTerminating.store(true, std::memory_order_release);
}

bool IsProcessShuttingDown() noexcept {
    if (gProcessTerminating.load(std::memory_order_acquire)) {
        return true;
    }
    if (const auto fn = GetRtlDllShutdownInProgressFn(); fn != nullptr && fn() != 0) {
        return true;
    }
    return false;
}

} // namespace CloverNT::Utils::System::Detail

namespace CloverNT::Utils::System {

namespace {

    constexpr std::size_t kNtPathCeiling = 0x8000; // ~32767 wide chars

    template <typename Fill>
    auto GrowToFit(Fill&& fill) -> std::wstring {
        std::wstring buffer(MAX_PATH, L'\0');
        for (;;) {
            const DWORD len = fill(buffer.data(), static_cast<DWORD>(buffer.size()));
            if (len == 0) {
                return {};
            }
            if (len < buffer.size() || buffer.size() >= kNtPathCeiling) {
                buffer.resize(len <= buffer.size() ? len : buffer.size());
                return buffer;
            }
            buffer.resize(buffer.size() * 2);
        }
    }

    auto DeviceToDrive(const std::wstring& devicePath) -> std::wstring {
        wchar_t drives[512]{};
        if (const DWORD count = ::GetLogicalDriveStringsW(std::size(drives) - 1, drives);
            count == 0) {
            return {};
        }
        for (const wchar_t* p = drives; *p != L'\0'; p += std::wcslen(p) + 1) {
            const wchar_t letter[3] = {p[0], L':', L'\0'};
            std::wstring  target(MAX_PATH, L'\0');
            DWORD         n = 0;
            for (;;) {
                n = ::QueryDosDeviceW(letter, target.data(), static_cast<DWORD>(target.size()));
                if (n != 0 || ::GetLastError() != ERROR_INSUFFICIENT_BUFFER || target.size() >= kNtPathCeiling) {
                    break;
                }
                target.resize(target.size() * 2);
            }
            if (n == 0) {
                continue;
            }
            const std::wstring device(target.c_str());
            if (devicePath.size() > device.size() &&
                _wcsnicmp(devicePath.c_str(), device.c_str(), device.size()) == 0 &&
                devicePath[device.size()] == L'\\') {
                return std::wstring(letter) + devicePath.substr(device.size());
            }
        }
        return {};
    }

} // namespace

auto GetCurrentPlatform() noexcept -> Platform {
    return Platform::Windows;
}

auto GetCurrentPlatformName() noexcept -> std::string_view {
    return "windows";
}

auto GetCurrentTimeWithMs() noexcept -> TimeWithMs {
    SYSTEMTIME localTime{};
    ::GetLocalTime(&localTime);
    return TimeWithMs{
            .hour        = localTime.wHour,
            .minute      = localTime.wMinute,
            .second      = localTime.wSecond,
            .millisecond = localTime.wMilliseconds,
    };
}

auto GetCurrentModuleHandle() noexcept -> ModuleHandle {
    return &__ImageBase;
}

auto GetModuleHandleOf(const void* address) noexcept -> ModuleHandle {
    if (address == nullptr) {
        return nullptr;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(address, &mbi, sizeof(mbi)) != 0 && mbi.Type == MEM_IMAGE && mbi.AllocationBase != nullptr) {
        return mbi.AllocationBase;
    }
    HMODULE module = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                static_cast<LPCWSTR>(address),
                                &module) != 0
                   ? static_cast<ModuleHandle>(module)
                   : nullptr;
}

auto GetModuleFilePath(const ModuleHandle module) -> std::filesystem::path {
    const auto hMod = static_cast<HMODULE>(module);
    if (auto name = GrowToFit([hMod](wchar_t* buf, const DWORD cap) { return ::GetModuleFileNameW(hMod, buf, cap); });
        !name.empty()) {
        return {std::move(name)};
    }

    if (module != nullptr) {
        if (auto mapped = GrowToFit([module](wchar_t* buf, const DWORD cap) {
                return K32GetMappedFileNameW(::GetCurrentProcess(), module, buf, cap);
            });
            !mapped.empty()) {
            if (auto dos = DeviceToDrive(mapped); !dos.empty()) {
                return {std::move(dos)};
            }
        }
    }
    return {};
}

auto GetModuleDirectory(const ModuleHandle module) -> std::filesystem::path {
    if (const auto full = GetModuleFilePath(module); !full.empty()) {
        return full.parent_path();
    }
    return std::filesystem::current_path();
}

} // namespace CloverNT::Utils::System
