#include <CloverNT/API/Utils/DynamicLibrary.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <Windows.h>

namespace CloverNT::Utils {
namespace {

    [[nodiscard]] auto MakeWindowsError(std::string message, const DWORD code) -> std::unexpected<Error> {
        return Unexpected(ErrorCategory::DynamicLibrary,
                          std::move(message) + " failed with code " + std::to_string(code),
                          static_cast<std::int32_t>(code),
                          code);
    }

    [[nodiscard]] auto ResolveAbsolutePath(std::filesystem::path const& path) -> std::filesystem::path {
        std::error_code ec;
        auto            absolutePath = std::filesystem::absolute(path, ec);
        return ec ? path : absolutePath;
    }

} // namespace

auto DynamicLibrary::load(std::filesystem::path const& path, std::filesystem::path const& searchDirectory)
        -> Expected<void> {
    if (mHandle != nullptr) {
        return Unexpected(
                ErrorCategory::DynamicLibrary, CommonErrorCode::AlreadyLoaded, "dynamic library is already loaded");
    }

    const auto resolvedPath = ResolveAbsolutePath(path);

    DLL_DIRECTORY_COOKIE cookie{};
    if (!searchDirectory.empty()) {
        const auto resolvedSearchDir = ResolveAbsolutePath(searchDirectory);
        cookie                       = AddDllDirectory(resolvedSearchDir.wstring().c_str());
        if (cookie == nullptr) {
            return MakeWindowsError("AddDllDirectory", GetLastError());
        }
    }

    auto flags = static_cast<DWORD>(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (cookie != nullptr) {
        flags |= LOAD_LIBRARY_SEARCH_USER_DIRS;
    }

    const auto handle   = LoadLibraryExW(resolvedPath.wstring().c_str(), nullptr, flags);
    const auto loadCode = handle == nullptr ? GetLastError() : ERROR_SUCCESS;

    if (cookie != nullptr) {
        RemoveDllDirectory(cookie);
    }

    if (handle == nullptr) {
        return MakeWindowsError("LoadLibraryExW", loadCode);
    }

    mHandle = handle;
    return {};
}

auto DynamicLibrary::close() -> Expected<void> {
    if (mHandle == nullptr) {
        return {};
    }
    if (FreeLibrary(static_cast<HMODULE>(mHandle)) == 0) {
        return MakeWindowsError("FreeLibrary", ::GetLastError());
    }
    mHandle = nullptr;
    return {};
}

auto DynamicLibrary::getSymbolAddress(const std::string_view name) const -> Expected<void*> {
    if (mHandle == nullptr) {
        return Unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::NotLoaded, "dynamic library is not loaded");
    }
    auto* address =
            reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(mHandle), std::string(name).c_str()));
    if (address == nullptr) {
        const auto code = GetLastError();
        return Unexpected(ErrorCategory::DynamicLibrary,
                          "symbol not found: " + std::string(name),
                          static_cast<std::int32_t>(code),
                          code);
    }
    return address;
}

} // namespace CloverNT::Utils
