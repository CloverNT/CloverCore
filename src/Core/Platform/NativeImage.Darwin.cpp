#include <CloverNT/Core/Platform/NativeImage.hpp>

#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <mach-o/fat.h>
#include <mach-o/fixup-chains.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace CloverNT::Core::Platform {

namespace {

    [[nodiscard]] auto asciiLower(const std::string_view text) -> std::string {
        std::string out;
        out.reserve(text.size());
        for (const char ch: text) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
        return out;
    }

    [[nodiscard]] bool isManagedUnresolvedError(const std::string_view err) noexcept {
        const auto lower = asciiLower(err);
        if (!lower.contains("symbol not found") && !lower.contains("undefined symbol")) {
            return false;
        }
        return err.contains("2v8") || err.contains("4node") || err.contains("5cppgc") || err.contains("12v8_inspector") ||
               err.contains("_uv_") || err.contains("_napi_") || err.contains("_node_");
    }

    [[nodiscard]] bool shouldWeakenSymbol(std::string_view sym) noexcept {
        if (!sym.empty() && sym.front() == '_') {
            sym.remove_prefix(1);
        }
        if (sym.starts_with("uv_") || sym.starts_with("napi_") || sym.starts_with("node_api_") ||
            sym.starts_with("node_")) {
            return true;
        }
        if (sym.starts_with("_Z")) {
            return sym.contains("2v8") || sym.contains("4node") || sym.contains("5cppgc") ||
                   sym.contains("12v8_inspector");
        }
        return false;
    }

    [[nodiscard]] bool skipLeb128(const std::span<std::uint8_t> buf, std::size_t& cursor) noexcept {
        while (cursor < buf.size()) {
            if ((buf[cursor++] & 0x80u) == 0) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] auto weakenBindStream(const std::span<std::uint8_t> stream) noexcept -> std::size_t {
        std::size_t modified = 0;
        std::size_t i        = 0;
        while (i < stream.size()) {
            const std::size_t  opPos  = i++;
            const std::uint8_t byte   = stream[opPos];
            const std::uint8_t opcode = byte & BIND_OPCODE_MASK;
            const std::uint8_t imm    = byte & BIND_IMMEDIATE_MASK;

            switch (opcode) {
            case BIND_OPCODE_DONE:
            case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM:
            case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM:
            case BIND_OPCODE_SET_TYPE_IMM:
            case BIND_OPCODE_DO_BIND:
            case BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED:
                break;
            case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB:
            case BIND_OPCODE_SET_ADDEND_SLEB:
            case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            case BIND_OPCODE_ADD_ADDR_ULEB:
            case BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB:
                if (!skipLeb128(stream, i)) {
                    return modified;
                }
                break;
            case BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB:
                if (!skipLeb128(stream, i) || !skipLeb128(stream, i)) {
                    return modified;
                }
                break;
            case BIND_OPCODE_THREADED:
                if (imm == BIND_SUBOPCODE_THREADED_SET_BIND_ORDINAL_TABLE_SIZE_ULEB && !skipLeb128(stream, i)) {
                    return modified;
                }
                break;
            case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM: {
                const std::size_t strStart = i;
                while (i < stream.size() && stream[i] != 0) {
                    ++i;
                }
                if (i >= stream.size()) {
                    return modified;
                }
                const std::string_view rawSym(reinterpret_cast<const char*>(stream.data() + strStart), i - strStart);
                ++i;
                if (shouldWeakenSymbol(rawSym) && (stream[opPos] & BIND_SYMBOL_FLAGS_WEAK_IMPORT) == 0) {
                    stream[opPos] = static_cast<std::uint8_t>(stream[opPos] | BIND_SYMBOL_FLAGS_WEAK_IMPORT);
                    ++modified;
                }
                break;
            }
            default:
                return modified;
            }
        }
        return modified;
    }

    [[nodiscard]] auto weakenChainedFixups(const std::span<std::uint8_t> fixups) noexcept -> std::size_t {
        if (fixups.size() < sizeof(dyld_chained_fixups_header)) {
            return 0;
        }
        dyld_chained_fixups_header hdr{};
        std::memcpy(&hdr, fixups.data(), sizeof(hdr));
        if (hdr.symbols_format != 0 || hdr.imports_count == 0 || hdr.imports_offset >= fixups.size() ||
            hdr.symbols_offset >= fixups.size()) {
            return 0;
        }
        const auto* const symbolsBase = reinterpret_cast<const char*>(fixups.data() + hdr.symbols_offset);
        const std::size_t symbolsCap  = fixups.size() - hdr.symbols_offset;
        std::size_t       modified    = 0;

        const auto checkSym = [&](const std::uint64_t nameOff) noexcept -> bool {
            if (nameOff >= symbolsCap) {
                return false;
            }
            const char* const p   = symbolsBase + nameOff;
            const std::size_t rem = symbolsCap - static_cast<std::size_t>(nameOff);
            return shouldWeakenSymbol({p, ::strnlen(p, rem)});
        };

        if (hdr.imports_format == DYLD_CHAINED_IMPORT || hdr.imports_format == DYLD_CHAINED_IMPORT_ADDEND) {
            const std::size_t stride = hdr.imports_format == DYLD_CHAINED_IMPORT ? 4u : 8u;
            if (fixups.size() - hdr.imports_offset < static_cast<std::size_t>(hdr.imports_count) * stride) {
                return 0;
            }
            for (std::uint32_t idx = 0; idx < hdr.imports_count; ++idx) {
                const std::size_t off = hdr.imports_offset + static_cast<std::size_t>(idx) * stride;
                std::uint32_t     raw = 0;
                std::memcpy(&raw, fixups.data() + off, sizeof(raw));
                if ((raw & 0x100u) == 0 && checkSym(raw >> 9u)) {
                    raw |= 0x100u;
                    std::memcpy(fixups.data() + off, &raw, sizeof(raw));
                    ++modified;
                }
            }
        } else if (hdr.imports_format == DYLD_CHAINED_IMPORT_ADDEND64) {
            constexpr std::size_t kStride = 16u;
            if (fixups.size() - hdr.imports_offset < static_cast<std::size_t>(hdr.imports_count) * kStride) {
                return 0;
            }
            for (std::uint32_t idx = 0; idx < hdr.imports_count; ++idx) {
                const std::size_t off = hdr.imports_offset + static_cast<std::size_t>(idx) * kStride;
                std::uint64_t     raw = 0;
                std::memcpy(&raw, fixups.data() + off, sizeof(raw));
                if ((raw & 0x10000ULL) == 0 && checkSym(raw >> 32u)) {
                    raw |= 0x10000ULL;
                    std::memcpy(fixups.data() + off, &raw, sizeof(raw));
                    ++modified;
                }
            }
        }
        return modified;
    }

    [[nodiscard]] auto weakenMachOSlice(const std::span<std::uint8_t> slice) noexcept -> std::size_t {
        if (slice.size() < sizeof(mach_header_64)) {
            return 0;
        }
        mach_header_64 mh{};
        std::memcpy(&mh, slice.data(), sizeof(mh));
        if (mh.magic != MH_MAGIC_64 || sizeof(mach_header_64) + mh.sizeofcmds > slice.size()) {
            return 0;
        }

        std::size_t modified = 0;
        std::size_t cmdOff   = sizeof(mach_header_64);
        for (std::uint32_t c = 0; c < mh.ncmds; ++c) {
            if (cmdOff + sizeof(load_command) > sizeof(mach_header_64) + mh.sizeofcmds) {
                break;
            }
            load_command lc{};
            std::memcpy(&lc, slice.data() + cmdOff, sizeof(lc));
            if (lc.cmdsize < sizeof(load_command) || cmdOff + lc.cmdsize > sizeof(mach_header_64) + mh.sizeofcmds) {
                break;
            }

            if (lc.cmd == LC_SYMTAB && lc.cmdsize >= sizeof(symtab_command)) {
                symtab_command symCmd{};
                std::memcpy(&symCmd, slice.data() + cmdOff, sizeof(symCmd));
                const std::size_t symBytes = static_cast<std::size_t>(symCmd.nsyms) * sizeof(nlist_64);
                if (symCmd.symoff <= slice.size() && slice.size() - symCmd.symoff >= symBytes &&
                    symCmd.stroff <= slice.size() && slice.size() - symCmd.stroff >= symCmd.strsize) {
                    const auto* const strtab = reinterpret_cast<const char*>(slice.data() + symCmd.stroff);
                    for (std::uint32_t i = 0; i < symCmd.nsyms; ++i) {
                        const std::size_t entryOff = static_cast<std::size_t>(symCmd.symoff) + i * sizeof(nlist_64);
                        nlist_64          nl{};
                        std::memcpy(&nl, slice.data() + entryOff, sizeof(nl));
                        const bool isUndefExt = (nl.n_type & N_STAB) == 0 && (nl.n_type & N_TYPE) == N_UNDF &&
                                                (nl.n_type & N_EXT) != 0 && nl.n_value == 0;
                        if (!isUndefExt || nl.n_un.n_strx == 0 || nl.n_un.n_strx >= symCmd.strsize) {
                            continue;
                        }
                        const char* const raw = strtab + nl.n_un.n_strx;
                        const std::size_t cap = symCmd.strsize - nl.n_un.n_strx;
                        if (!shouldWeakenSymbol({raw, ::strnlen(raw, cap)}) || (nl.n_desc & N_WEAK_REF) != 0) {
                            continue;
                        }
                        nl.n_desc = static_cast<std::uint16_t>(nl.n_desc | N_WEAK_REF);
                        std::memcpy(slice.data() + entryOff, &nl, sizeof(nl));
                        ++modified;
                    }
                }
            } else if ((lc.cmd == LC_DYLD_INFO || lc.cmd == LC_DYLD_INFO_ONLY) &&
                       lc.cmdsize >= sizeof(dyld_info_command)) {
                dyld_info_command di{};
                std::memcpy(&di, slice.data() + cmdOff, sizeof(di));
                if (di.bind_off != 0 && di.bind_size != 0 && di.bind_off <= slice.size() &&
                    slice.size() - di.bind_off >= di.bind_size) {
                    modified += weakenBindStream(slice.subspan(di.bind_off, di.bind_size));
                }
                if (di.lazy_bind_off != 0 && di.lazy_bind_size != 0 && di.lazy_bind_off <= slice.size() &&
                    slice.size() - di.lazy_bind_off >= di.lazy_bind_size) {
                    modified += weakenBindStream(slice.subspan(di.lazy_bind_off, di.lazy_bind_size));
                }
            } else if (lc.cmd == LC_DYLD_CHAINED_FIXUPS && lc.cmdsize >= sizeof(linkedit_data_command)) {
                linkedit_data_command led{};
                std::memcpy(&led, slice.data() + cmdOff, sizeof(led));
                if (led.dataoff != 0 && led.datasize != 0 && led.dataoff <= slice.size() &&
                    slice.size() - led.dataoff >= led.datasize) {
                    modified += weakenChainedFixups(slice.subspan(led.dataoff, led.datasize));
                }
            }
            cmdOff += lc.cmdsize;
        }
        return modified;
    }

    [[nodiscard]] auto weakenMachOBuffer(std::vector<std::uint8_t>& image) noexcept -> std::size_t {
        if (image.size() < sizeof(std::uint32_t)) {
            return 0;
        }
        std::uint32_t magic = 0;
        std::memcpy(&magic, image.data(), sizeof(magic));
        if (magic == MH_MAGIC_64) {
            return weakenMachOSlice(std::span(image));
        }
        if ((magic == FAT_MAGIC || magic == FAT_CIGAM) && image.size() >= sizeof(fat_header)) {
            fat_header fh{};
            std::memcpy(&fh, image.data(), sizeof(fh));
            const std::uint32_t nArch = magic == FAT_CIGAM ? std::byteswap(fh.nfat_arch) : fh.nfat_arch;
            if (sizeof(fat_header) + static_cast<std::size_t>(nArch) * sizeof(fat_arch) > image.size()) {
                return 0;
            }
            std::size_t total = 0;
            for (std::uint32_t i = 0; i < nArch; ++i) {
                fat_arch fa{};
                std::memcpy(&fa, image.data() + sizeof(fat_header) + i * sizeof(fat_arch), sizeof(fa));
                const auto off  = static_cast<std::size_t>(magic == FAT_CIGAM ? std::byteswap(fa.offset) : fa.offset);
                const auto size = static_cast<std::size_t>(magic == FAT_CIGAM ? std::byteswap(fa.size) : fa.size);
                if (off <= image.size() && image.size() - off >= size) {
                    total += weakenMachOSlice(std::span(image).subspan(off, size));
                }
            }
            return total;
        }
        return 0;
    }

    bool adhocSignQuiet(std::filesystem::path const& filePath) noexcept {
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

    [[nodiscard]] bool ownedByRunningProcess(std::filesystem::path const& directory) noexcept {
        const auto name = directory.filename().string();
        pid_t      pid  = 0;
        if (const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), pid);
            error != std::errc{} || end != name.data() + name.size() || pid <= 0 || pid == ::getpid()) {
            return false;
        }
        return ::kill(pid, 0) == 0 || errno == EPERM;
    }

    [[nodiscard]] auto imageRoot() -> Expected<std::filesystem::path> {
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
                if (!ownedByRunningProcess(it->path())) {
                    std::error_code removeEc;
                    std::filesystem::remove_all(it->path(), removeEc);
                }
            }
            root = base / std::to_string(::getpid());
        });
        if (failure) {
            return unexpected(makeError(ErrorCategory::Plugin,
                                        CommonErrorCode::OperationFailed,
                                        "cannot locate temp directory: " + failure.message()));
        }
        return root;
    }

} // namespace

auto loadNativeImage(Utils::DynamicLibrary&       library,
                     const std::string_view       pluginName,
                     std::filesystem::path const& entryPath,
                     std::filesystem::path const& pluginDirectory) -> Expected<std::filesystem::path> {
    auto direct = library.load(entryPath, pluginDirectory);
    if (direct) {
        return std::filesystem::path{};
    }
    if (!isManagedUnresolvedError(direct.error().message)) {
        return unexpected(direct.error());
    }

    std::ifstream in(entryPath, std::ios::binary | std::ios::ate);
    if (!in) {
        return unexpected(direct.error());
    }
    const auto fileSize = in.tellg();
    if (fileSize <= 0) {
        return unexpected(direct.error());
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        return unexpected(direct.error());
    }
    in.close();

    if (weakenMachOBuffer(bytes) == 0) {
        return unexpected(direct.error());
    }

    auto root = imageRoot();
    if (!root) {
        return unexpected(direct.error());
    }
    static std::atomic<std::uint64_t> sequence{0};
    const auto stageDir = *root / (std::string(pluginName) + "-" + std::to_string(++sequence));
    std::error_code ec;
    std::filesystem::create_directories(stageDir, ec);
    if (ec) {
        return unexpected(direct.error());
    }

    const auto stagedFile = stageDir / entryPath.filename();
    {
        std::ofstream out(stagedFile, std::ios::binary | std::ios::trunc);
        if (!out ||
            !out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) ||
            !out.flush()) {
            std::filesystem::remove_all(stageDir, ec);
            return unexpected(direct.error());
        }
    }
    (void) adhocSignQuiet(stagedFile);

    if (auto retried = library.load(stagedFile, pluginDirectory); !retried) {
        std::filesystem::remove_all(stageDir, ec);
        return unexpected(retried.error());
    }
    return stageDir;
}

void discardNativeImage(std::filesystem::path const& stagedPath) noexcept {
    if (stagedPath.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove_all(stagedPath, ec);
}

} // namespace CloverNT::Core::Platform
