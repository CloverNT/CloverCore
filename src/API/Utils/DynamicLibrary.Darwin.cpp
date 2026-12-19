#include <CloverNT/API/Utils/DynamicLibrary.hpp>

#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>

#include <dlfcn.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

extern char** environ;

namespace CloverNT::Utils {

namespace {

    [[nodiscard]] auto asciiLower(const std::string_view text) -> std::string {
        std::string out;
        out.reserve(text.size());
        for (const char ch: text) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
        return out;
    }

    void stripQuarantine(std::filesystem::path const& filePath) noexcept {
        (void) ::removexattr(filePath.c_str(), "com.apple.quarantine", XATTR_NOFOLLOW);
        (void) ::removexattr(filePath.c_str(), "com.apple.provenance", XATTR_NOFOLLOW);
    }

    bool adhocSignQuiet(std::filesystem::path const& filePath) noexcept {
        stripQuarantine(filePath);
        posix_spawn_file_actions_t actions{};
        if (::posix_spawn_file_actions_init(&actions) != 0) {
            return false;
        }
        const int devNull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devNull >= 0) {
            (void) ::posix_spawn_file_actions_adddup2(&actions, devNull, STDIN_FILENO);
            (void) ::posix_spawn_file_actions_adddup2(&actions, devNull, STDOUT_FILENO);
            (void) ::posix_spawn_file_actions_adddup2(&actions, devNull, STDERR_FILENO);
        }
        std::string targetArg = filePath.string();
        char        arg0[]    = "codesign";
        char        arg1[]    = "--force";
        char        arg2[]    = "--sign";
        char        arg3[]    = "-";
        char        arg4[]    = "--timestamp=none";
        char* const argv[]    = {arg0, arg1, arg2, arg3, arg4, targetArg.data(), nullptr};

        pid_t     pid      = -1;
        const int spawnErr = ::posix_spawn(&pid, "/usr/bin/codesign", &actions, nullptr, argv, environ);
        (void) ::posix_spawn_file_actions_destroy(&actions);
        if (devNull >= 0) {
            ::close(devNull);
        }
        if (spawnErr != 0 || pid <= 0) {
            return false;
        }
        int status = 0;
        return ::waitpid(pid, &status, 0) != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

    void preparePluginDirectory(std::filesystem::path const& mainDylib, const bool adhocSign) noexcept {
        stripQuarantine(mainDylib);
        std::error_code ec;
        const auto      parent = mainDylib.parent_path();
        if (!parent.empty() && std::filesystem::is_directory(parent, ec) && !ec) {
            for (const auto& entry: std::filesystem::directory_iterator(parent, ec)) {
                if (ec || entry.is_symlink(ec) || !entry.is_regular_file(ec)) {
                    continue;
                }
                const auto ext = asciiLower(entry.path().extension().string());
                if (ext == ".dylib" || ext == ".so") {
                    stripQuarantine(entry.path());
                    if (adhocSign && entry.path() != mainDylib) {
                        (void) adhocSignQuiet(entry.path());
                    }
                }
            }
        }
        if (adhocSign) {
            (void) adhocSignQuiet(mainDylib);
        }
    }

    [[nodiscard]] bool isManagedUnresolvedError(const std::string_view err) noexcept {
        const auto lower = asciiLower(err);
        if (!lower.contains("symbol not found") && !lower.contains("undefined symbol")) {
            return false;
        }
        return err.contains("2v8") || err.contains("4node") || err.contains("5cppgc") || err.contains("12v8_inspector") ||
               err.contains("_uv_") || err.contains("_napi_") || err.contains("_node_");
    }

    [[nodiscard]] bool isCodeSignatureError(const std::string_view err) noexcept {
        const auto lower = asciiLower(err);
        return lower.contains("code signature") || lower.contains("not valid for use in process") ||
               lower.contains("mapping process and mapped file");
    }

} // namespace

auto DynamicLibrary::load(std::filesystem::path const& path, std::filesystem::path const& searchDirectory)
        -> Expected<void> {
    (void) searchDirectory;
    if (mHandle != nullptr) {
        return unexpected(
                ErrorCategory::DynamicLibrary, CommonErrorCode::AlreadyLoaded, "dynamic library is already loaded");
    }

    preparePluginDirectory(path, false);
    auto* handle = ::dlopen(path.c_str(), RTLD_NOW);
    if (handle == nullptr) {
        const char* firstMsg = ::dlerror();
        std::string err      = firstMsg != nullptr ? std::string(firstMsg) : std::string("dlopen failed");

        if (isCodeSignatureError(err)) {
            preparePluginDirectory(path, true);
            handle = ::dlopen(path.c_str(), RTLD_NOW);
            if (handle != nullptr) {
                mHandle = handle;
                return {};
            }
            if (const char* retryMsg = ::dlerror(); retryMsg != nullptr) {
                err = retryMsg;
            }
        }

        if (isManagedUnresolvedError(err)) {
            if (void* const lazyHandle = ::dlopen(path.c_str(), RTLD_LAZY); lazyHandle != nullptr) {
                mHandle = lazyHandle;
                return {};
            }
        }
        return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::OperationFailed, err);
    }
    mHandle = handle;
    return {};
}

auto DynamicLibrary::close() -> Expected<void> {
    if (mHandle == nullptr) {
        return {};
    }
    if (::dlclose(mHandle) != 0) {
        if (auto const* message = ::dlerror(); message != nullptr) {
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
    ::dlerror();
    auto* address = ::dlsym(mHandle, std::string(name).c_str());
    if (auto const* message = ::dlerror(); message != nullptr) {
        return unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::NotFound, message);
    }
    return address;
}

} // namespace CloverNT::Utils
