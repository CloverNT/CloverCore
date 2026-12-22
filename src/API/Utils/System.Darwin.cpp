#include <CloverNT/API/Utils/System.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

namespace CloverNT::Utils::System::Detail {

namespace {
    std::atomic<bool> gProcessTerminating{false};
} // namespace

void InitializeProcessShutdownProbe() noexcept {}

void MarkProcessTerminating() noexcept {
    gProcessTerminating.store(true, std::memory_order_release);
}

bool IsProcessShuttingDown() noexcept {
    return gProcessTerminating.load(std::memory_order_acquire);
}

} // namespace CloverNT::Utils::System::Detail

namespace CloverNT::Utils::System {

namespace {

    [[nodiscard]] auto ToAbsolutePath(const char* const rawPath) -> std::filesystem::path {
        if (rawPath == nullptr || rawPath[0] == '\0') {
            return {};
        }
        std::error_code ec;
        auto            absolute = std::filesystem::absolute(std::filesystem::path(rawPath), ec);
        return ec ? std::filesystem::path(rawPath) : absolute;
    }

} // namespace

auto GetCurrentPlatform() noexcept -> Platform {
    return Platform::MacOS;
}

auto GetCurrentPlatformName() noexcept -> std::string_view {
    return "macos";
}

auto GetCurrentTimeWithMs() noexcept -> TimeWithMs {
    timespec    now{};
    std::time_t seconds      = 0;
    int         milliseconds = 0;

    if (clock_gettime(CLOCK_REALTIME, &now) == 0) {
        seconds      = now.tv_sec;
        milliseconds = static_cast<int>(now.tv_nsec / 1'000'000);
    } else {
        seconds = std::time(nullptr);
    }

    std::tm localTime{};
    if (seconds == static_cast<std::time_t>(-1) || localtime_r(&seconds, &localTime) == nullptr) {
        return {};
    }

    return TimeWithMs{
            .hour        = static_cast<std::uint16_t>(localTime.tm_hour),
            .minute      = static_cast<std::uint16_t>(localTime.tm_min),
            .second      = static_cast<std::uint16_t>(localTime.tm_sec),
            .millisecond = static_cast<std::uint16_t>(milliseconds),
    };
}

auto GetCurrentModuleHandle() noexcept -> ModuleHandle {
    static int anchor = 0;
    Dl_info    info{};
    return ::dladdr(&anchor, &info) != 0 ? info.dli_fbase : nullptr;
}

auto GetModuleHandleOf(const void* address) noexcept -> ModuleHandle {
    if (address == nullptr) {
        return nullptr;
    }
    Dl_info info{};
    return ::dladdr(address, &info) != 0 ? info.dli_fbase : nullptr;
}

auto GetModuleFilePath(const ModuleHandle module) -> std::filesystem::path {
    if (module == nullptr) {
        std::uint32_t size = 0;
        ::_NSGetExecutablePath(nullptr, &size);
        if (size == 0) {
            return {};
        }
        std::string buffer(size, '\0');
        if (::_NSGetExecutablePath(buffer.data(), &size) != 0) {
            return {};
        }
        buffer.resize(std::strlen(buffer.c_str()));
        std::error_code ec;
        auto            canonical = std::filesystem::canonical(buffer, ec);
        return ec ? std::filesystem::path(std::move(buffer)) : canonical;
    }

    const std::uint32_t count = ::_dyld_image_count();
    for (std::uint32_t i = 0; i < count; ++i) {
        if (::_dyld_get_image_header(i) == module) {
            return ToAbsolutePath(::_dyld_get_image_name(i));
        }
    }

    Dl_info info{};
    if (::dladdr(module, &info) != 0 && info.dli_fname != nullptr) {
        return ToAbsolutePath(info.dli_fname);
    }

    for (std::uint32_t idx = count; idx > 0; --idx) {
        const char* const name = ::_dyld_get_image_name(idx - 1);
        if (name == nullptr || name[0] == '\0') {
            continue;
        }
        void* const probe = ::dlopen(name, RTLD_NOLOAD);
        if (probe == nullptr) {
            continue;
        }
        (void) ::dlclose(probe);
        if ((reinterpret_cast<std::uintptr_t>(probe) & ~std::uintptr_t{1}) ==
            (reinterpret_cast<std::uintptr_t>(module) & ~std::uintptr_t{1})) {
            return ToAbsolutePath(name);
        }
    }
    return {};
}

auto GetModuleDirectory(const ModuleHandle module) -> std::filesystem::path {
    if (module != nullptr) {
        if (const auto modPath = GetModuleFilePath(module); !modPath.empty()) {
            return modPath.parent_path();
        }
    }

    Dl_info info{};
    if (const auto* address = module != nullptr ? module : reinterpret_cast<void*>(&GetModuleDirectory);
        ::dladdr(address, &info) != 0 && info.dli_fname != nullptr) {
        if (const auto abs = ToAbsolutePath(info.dli_fname); !abs.empty()) {
            return abs.parent_path();
        }
    }

    std::error_code ec;
    auto            current = std::filesystem::current_path(ec);
    return ec ? std::filesystem::path{"."} : current;
}

} // namespace CloverNT::Utils::System
