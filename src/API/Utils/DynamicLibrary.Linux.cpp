#include <CloverNT/API/Utils/DynamicLibrary.hpp>

#include <filesystem>
#include <string>
#include <string_view>

#include <dlfcn.h>

namespace CloverNT::Utils {

auto DynamicLibrary::load(std::filesystem::path const& path, std::filesystem::path const& searchDirectory)
        -> Expected<void> {
    (void) searchDirectory;
    if (mHandle != nullptr) {
        return unexpected(
                ErrorCategory::DynamicLibrary, CommonErrorCode::AlreadyLoaded, "dynamic library is already loaded");
    }

    const auto handle = dlopen(path.c_str(), RTLD_NOW);
    if (handle == nullptr) {
        if (auto const* message = dlerror(); message != nullptr) {
            const std::string err(message);
            if (err.contains("undefined symbol:") && (err.contains("2v8") || err.contains("4node") ||
                                                      err.contains("5cppgc") || err.contains("12v8_inspector"))) {
                if (void* const lazyHandle = dlopen(path.c_str(), RTLD_LAZY); lazyHandle != nullptr) {
                    mHandle = lazyHandle;
                    return {};
                }
            }
            return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::OperationFailed, err);
        }
        return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::OperationFailed, "dlopen failed");
    }
    mHandle = handle;
    return {};
}

auto DynamicLibrary::close() -> Expected<void> {
    if (mHandle == nullptr) {
        return {};
    }
    if (dlclose(mHandle) != 0) {
        if (auto const* message = dlerror(); message != nullptr) {
            return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::OperationFailed, message);
        }
        return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::OperationFailed, "dlclose failed");
    }
    mHandle = nullptr;
    return {};
}

auto DynamicLibrary::getSymbolAddress(const std::string_view name) const -> Expected<void*> {
    if (mHandle == nullptr) {
        return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::NotLoaded, "dynamic library is not loaded");
    }
    dlerror();
    auto* address = dlsym(mHandle, std::string(name).c_str());
    if (auto const* message = dlerror(); message != nullptr) {
        return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::NotFound, message);
    }
    return address;
}

} // namespace CloverNT::Utils
