#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Platform/BinaryFormat.hpp>
#include <CloverNT/Core/Platform/NativeImage.hpp>

#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace CloverNT::Core::Platform {

namespace {

    [[nodiscard]] bool IsManagedUnresolvedError(const std::string_view err) noexcept {
        const auto lower = Utils::AsciiLower(err);
        if (!lower.contains("symbol not found") && !lower.contains("undefined symbol")) {
            return false;
        }
        return err.contains("2v8") || err.contains("4node") || err.contains("5cppgc") ||
               err.contains("12v8_inspector") || err.contains("_uv_") || err.contains("_napi_") ||
               err.contains("_node_");
    }

    bool AdhocSignQuiet(std::filesystem::path const& filePath) noexcept {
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

    [[nodiscard]] bool OwnedByRunningProcess(std::filesystem::path const& directory) noexcept {
        const auto name = directory.filename().string();
        pid_t      pid  = 0;
        if (const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), pid);
            error != std::errc{} || end != name.data() + name.size() || pid <= 0 || pid == ::getpid()) {
            return false;
        }
        return ::kill(pid, 0) == 0 || errno == EPERM;
    }

    [[nodiscard]] auto ImageRoot() -> Expected<std::filesystem::path> {
        static std::once_flag        once;
        static std::filesystem::path root;
        static std::error_code       failure;
        std::call_once(once, [] {
            const auto temp = std::filesystem::temp_directory_path(failure);
            if (failure) {
                return;
            }
            const auto      base = temp / "CloverNT" / "images";
            std::error_code ec;
            for (std::filesystem::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
                if (!OwnedByRunningProcess(it->path())) {
                    std::error_code removeEc;
                    std::filesystem::remove_all(it->path(), removeEc);
                }
            }
            root = base / std::to_string(::getpid());
        });
        if (failure) {
            return Unexpected(MakeError(ErrorCategory::Plugin,
                                        CommonErrorCode::OperationFailed,
                                        "cannot locate temp directory: " + failure.message()));
        }
        return root;
    }

} // namespace

auto LoadNativeImage(Utils::DynamicLibrary&       library,
                     const std::string_view       pluginName,
                     std::filesystem::path const& entryPath,
                     std::filesystem::path const& pluginDirectory) -> Expected<std::filesystem::path> {
    auto direct = library.load(entryPath, pluginDirectory);
    if (direct) {
        return std::filesystem::path{};
    }
    if (!IsManagedUnresolvedError(direct.error().message)) {
        return Unexpected(direct.error());
    }

    std::ifstream in(entryPath, std::ios::binary | std::ios::ate);
    if (!in) {
        return Unexpected(direct.error());
    }
    const auto fileSize = in.tellg();
    if (fileSize <= 0) {
        return Unexpected(direct.error());
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        return Unexpected(direct.error());
    }
    in.close();

    const auto weakened = BinaryFormat::WeakenMachOBuffer(std::span{bytes});
    if (!weakened.ok || weakened.modifiedCount == 0) {
        return Unexpected(direct.error());
    }

    auto root = ImageRoot();
    if (!root) {
        return Unexpected(direct.error());
    }
    static std::atomic<std::uint64_t> sequence{0};
    const auto                        stageDir = *root / (std::string(pluginName) + "-" + std::to_string(++sequence));
    std::error_code                   ec;
    std::filesystem::create_directories(stageDir, ec);
    if (ec) {
        return Unexpected(direct.error());
    }

    const auto stagedFile = stageDir / entryPath.filename();
    {
        std::ofstream out(stagedFile, std::ios::binary | std::ios::trunc);
        if (!out ||
            !out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) ||
            !out.flush()) {
            std::filesystem::remove_all(stageDir, ec);
            return Unexpected(direct.error());
        }
    }
    (void) AdhocSignQuiet(stagedFile);

    if (auto retried = library.load(stagedFile, pluginDirectory); !retried) {
        std::filesystem::remove_all(stageDir, ec);
        return Unexpected(retried.error());
    }
    return stageDir;
}

void DiscardNativeImage(std::filesystem::path const& stagedPath) noexcept {
    if (stagedPath.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove_all(stagedPath, ec);
}

auto StageRendererNativeImage(std::string_view,
                              std::filesystem::path const& rendererEntryPath,
                              std::filesystem::path const&) -> Expected<StagedRendererImage> {
    std::error_code ec;
    auto            canonical = std::filesystem::weakly_canonical(rendererEntryPath, ec);
    return StagedRendererImage{
            .entryPath      = (!ec && !canonical.empty()) ? std::move(canonical) : rendererEntryPath,
            .imageDirectory = {},
    };
}

void DiscardRendererNativeImage(std::filesystem::path const&) noexcept {}

} // namespace CloverNT::Core::Platform
