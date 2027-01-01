#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Platform/NativeImage.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>

#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include <Windows.h>
#include <aclapi.h>
#include <sddl.h>

namespace CloverNT::Core::Platform {
namespace {

    auto GetLogger() -> Logger& {
        return CoreLogger();
    }

    [[nodiscard]] auto ImageError(const std::string&    message,
                                  const CommonErrorCode code = CommonErrorCode::OperationFailed)
            -> std::unexpected<Error> {
        return Unexpected(MakeError(ErrorCategory::Plugin, code, message));
    }

    [[nodiscard]] bool OwnedByRunningProcess(std::filesystem::path const& directory) {
        const auto name = directory.filename().string();
        DWORD      pid  = 0;
        if (const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), pid);
            error != std::errc{} || end != name.data() + name.size() || pid == GetCurrentProcessId()) {
            return false;
        }
        auto* const process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (process == nullptr) {
            return GetLastError() == ERROR_ACCESS_DENIED;
        }
        const bool running = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
        CloseHandle(process);
        return running;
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
            root = base / std::to_string(GetCurrentProcessId());
        });
        if (failure) {
            return ImageError("cannot locate the temp directory: " + failure.message());
        }
        return root;
    }

    [[nodiscard]] auto RendererImageRoot() -> Expected<std::filesystem::path> {
        static std::once_flag        once;
        static std::filesystem::path root;
        static std::error_code       failure;
        std::call_once(once, [] {
            const auto temp = std::filesystem::temp_directory_path(failure);
            if (failure) {
                return;
            }
            const auto      base = temp / "CloverNT" / "renderer-images";
            std::error_code ec;
            for (std::filesystem::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
                if (!OwnedByRunningProcess(it->path())) {
                    std::error_code removeEc;
                    std::filesystem::remove_all(it->path(), removeEc);
                }
            }
            root = base / std::to_string(GetCurrentProcessId());
        });
        if (failure) {
            return ImageError("cannot locate the temp directory: " + failure.message());
        }
        return root;
    }

    [[nodiscard]] auto CurrentUserSidString() -> std::wstring {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            return {};
        }
        DWORD needed = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
        std::wstring out;
        if (needed > 0) {
            std::vector<std::uint8_t> buf(needed);
            if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
                const auto* tu     = reinterpret_cast<const TOKEN_USER*>(buf.data());
                LPWSTR      sidStr = nullptr;
                if (tu != nullptr && tu->User.Sid != nullptr && ConvertSidToStringSidW(tu->User.Sid, &sidStr)) {
                    out = sidStr;
                    LocalFree(sidStr);
                }
            }
        }
        CloseHandle(tok);
        return out;
    }

    void ApplySandboxReadExecAcl(std::filesystem::path const& targetPath) noexcept {
        try {
            const std::wstring userSid = CurrentUserSidString();
            std::wstring       sddl    = L"D:";
            if (!userSid.empty()) {
                sddl += L"(A;OICI;GA;;;" + userSid + L")";
            }
            sddl += L"(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)(A;OICI;GRGX;;;RC)(A;OICI;GRGX;;;AC)(A;OICI;GRGX;;;S-1-15-2-1)"
                    L"(A;OICI;GRGX;;;AU)";

            PSECURITY_DESCRIPTOR sd = nullptr;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
                return;
            }
            BOOL daclPresent   = FALSE;
            BOOL daclDefaulted = FALSE;
            PACL dacl          = nullptr;
            if (GetSecurityDescriptorDacl(sd, &daclPresent, &dacl, &daclDefaulted) && daclPresent && dacl != nullptr) {
                std::wstring widePath = targetPath.wstring();
                (void) SetNamedSecurityInfoW(
                        widePath.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, dacl, nullptr);
            }
            LocalFree(sd);
        } catch (...) {}
    }

    [[nodiscard]] auto ReadImage(std::filesystem::path const& path) -> Expected<std::vector<char>> {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) {
            return ImageError("cannot open " + path.string(), CommonErrorCode::NotFound);
        }
        const auto endPos = in.tellg();
        if (endPos < 0) {
            return ImageError("cannot determine size of " + path.string());
        }
        std::vector<char> bytes(endPos);
        in.seekg(0);
        if (!bytes.empty() && !in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
            return ImageError("cannot read " + path.string());
        }
        return bytes;
    }

    [[nodiscard]] auto WriteImage(std::filesystem::path const& path, std::span<const char> bytes) -> Expected<void> {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out || !out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())) || !out.flush()) {
            return ImageError("cannot write " + path.string());
        }
        return {};
    }

    [[nodiscard]] auto ImportedModules(std::span<const char> image) -> std::vector<std::string> {
        std::vector<std::string> names;
        const auto               read = [&]<class T>(const std::size_t offset, T& out) {
            if (offset > image.size() || image.size() - offset < sizeof(T)) {
                return false;
            }
            std::memcpy(&out, image.data() + offset, sizeof(T));
            return true;
        };

        IMAGE_DOS_HEADER dos{};
        if (!read(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
            return names;
        }
        const auto       ntOffset = static_cast<std::size_t>(dos.e_lfanew);
        IMAGE_NT_HEADERS nt{};
        if (!read(ntOffset, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
            nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC) {
            return names;
        }
        const auto& directory = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (directory.VirtualAddress == 0) {
            return names;
        }

        std::vector<IMAGE_SECTION_HEADER> sections(nt.FileHeader.NumberOfSections);
        const auto                        sectionOffset =
                ntOffset + offsetof(IMAGE_NT_HEADERS, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
        for (std::size_t i = 0; i < sections.size(); ++i) {
            if (!read(sectionOffset + i * sizeof(IMAGE_SECTION_HEADER), sections[i])) {
                return names;
            }
        }
        const auto fileOffset = [&](const DWORD rva) -> std::optional<std::size_t> {
            for (auto const& section: sections) {
                if (rva >= section.VirtualAddress && rva - section.VirtualAddress < section.SizeOfRawData) {
                    return static_cast<std::size_t>(rva - section.VirtualAddress) + section.PointerToRawData;
                }
            }
            return std::nullopt;
        };

        auto descriptorOffset = fileOffset(directory.VirtualAddress);
        for (IMAGE_IMPORT_DESCRIPTOR descriptor{};
             descriptorOffset && read(*descriptorOffset, descriptor) && descriptor.Name != 0;
             *descriptorOffset += sizeof(descriptor)) {
            if (const auto nameOffset = fileOffset(descriptor.Name); nameOffset && *nameOffset < image.size()) {
                const char* name = image.data() + *nameOffset;
                names.emplace_back(name, strnlen(name, image.size() - *nameOffset));
            }
        }
        return names;
    }

    [[nodiscard]] auto StageSiblingImports(std::vector<std::string> const& initialImports,
                                           std::filesystem::path const&    entryDirectory,
                                           std::filesystem::path const&    pluginDirectory,
                                           std::filesystem::path const&    stagingDirectory) -> Expected<void> {
        std::unordered_set<std::string> visited;
        std::deque                      queue(initialImports.begin(), initialImports.end());

        while (!queue.empty()) {
            std::string dllName = std::move(queue.front());
            queue.pop_front();
            if (dllName.empty() || !visited.emplace(Utils::AsciiLower(dllName)).second) {
                continue;
            }

            const auto file = std::filesystem::path(dllName).filename();
            if (GetModuleHandleW(file.c_str()) != nullptr) {
                continue;
            }

            std::error_code       ec;
            std::filesystem::path sourcePath = entryDirectory / file;
            if (!std::filesystem::is_regular_file(sourcePath, ec)) {
                sourcePath = pluginDirectory / file;
                if (!std::filesystem::is_regular_file(sourcePath, ec)) {
                    continue;
                }
            }

            auto bytes = ReadImage(sourcePath);
            if (!bytes) {
                return Unexpected(bytes.error());
            }
            if (auto written = WriteImage(stagingDirectory / file, *bytes); !written) {
                return written;
            }

            for (auto& dep: ImportedModules(*bytes)) {
                queue.push_back(std::move(dep));
            }
        }
        return {};
    }

} // namespace

auto LoadNativeImage(Utils::DynamicLibrary&       library,
                     const std::string_view       pluginName,
                     std::filesystem::path const& entryPath,
                     std::filesystem::path const& pluginDirectory) -> Expected<std::filesystem::path> {
    auto root = ImageRoot();
    if (!root) {
        return Unexpected(root.error());
    }
    static std::atomic<std::uint64_t> sequence{0};
    auto                              directory = *root / (std::string(pluginName) + "-" + std::to_string(++sequence));

    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        return ImageError("cannot create " + directory.string() + ": " + ec.message());
    }

    const auto fail = [&](const Error& error) -> std::unexpected<Error> {
        DiscardNativeImage(directory);
        return Unexpected(error);
    };

    auto bytes = ReadImage(entryPath);
    if (!bytes) {
        return fail(bytes.error());
    }
    const auto image = directory / entryPath.filename();
    if (auto written = WriteImage(image, *bytes); !written) {
        return fail(written.error());
    }
    if (auto staged = StageSiblingImports(ImportedModules(*bytes), entryPath.parent_path(), pluginDirectory, directory);
        !staged) {
        return fail(staged.error());
    }
    if (auto loaded = library.load(image, pluginDirectory); !loaded) {
        return fail(loaded.error());
    }
    return directory;
}

void DiscardNativeImage(std::filesystem::path const& imageDirectory) noexcept {
    if (imageDirectory.empty()) {
        return;
    }
    try {
        if (std::error_code ec; std::filesystem::remove_all(imageDirectory, ec) == static_cast<std::uintmax_t>(-1)) {
            GetLogger().warn("failed to remove plugin image copy {}: {}", imageDirectory.string(), ec.message());
            return;
        }
        std::error_code ec;
        std::filesystem::remove(imageDirectory.parent_path(), ec);
    } catch (...) {}
}

auto StageRendererNativeImage(const std::string_view       pluginName,
                              std::filesystem::path const& rendererEntryPath,
                              std::filesystem::path const& pluginDirectory) -> Expected<StagedRendererImage> {
    auto root = RendererImageRoot();
    if (!root) {
        return Unexpected(root.error());
    }
    static std::atomic<std::uint64_t> sequence{0};
    const auto                        safeName  = Utils::SanitizePathComponent(pluginName, "renderer");
    auto                              directory = *root / (safeName + "-" + std::to_string(++sequence));

    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        return ImageError("cannot create " + directory.string() + ": " + ec.message());
    }

    const auto fail = [&](const Error& error) -> std::unexpected<Error> {
        DiscardRendererNativeImage(directory);
        return Unexpected(error);
    };

    auto bytes = ReadImage(rendererEntryPath);
    if (!bytes) {
        return fail(bytes.error());
    }
    const auto stagedEntry = directory / rendererEntryPath.filename();
    if (auto written = WriteImage(stagedEntry, *bytes); !written) {
        return fail(written.error());
    }
    if (auto staged = StageSiblingImports(
                ImportedModules(*bytes), rendererEntryPath.parent_path(), pluginDirectory, directory);
        !staged) {
        return fail(staged.error());
    }

    ApplySandboxReadExecAcl(root->parent_path());
    ApplySandboxReadExecAcl(*root);
    ApplySandboxReadExecAcl(directory);
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        ApplySandboxReadExecAcl(it->path());
    }

    return StagedRendererImage{
            .entryPath      = stagedEntry,
            .imageDirectory = std::move(directory),
    };
}

void DiscardRendererNativeImage(std::filesystem::path const& imageDirectory) noexcept {
    if (imageDirectory.empty()) {
        return;
    }
    try {
        std::error_code ec;
        std::filesystem::remove_all(imageDirectory, ec);
        std::filesystem::remove(imageDirectory.parent_path(), ec);
    } catch (...) {}
}

} // namespace CloverNT::Core::Platform
