#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

namespace {

#pragma pack(push, 1)
struct Elf64Ehdr {
    [[maybe_unused]] std::uint8_t  e_ident[16];
    [[maybe_unused]] std::uint16_t e_type;
    [[maybe_unused]] std::uint16_t e_machine;
    [[maybe_unused]] std::uint32_t e_version;
    [[maybe_unused]] std::uint64_t e_entry;
    [[maybe_unused]] std::uint64_t e_phoff;
    [[maybe_unused]] std::uint64_t e_shoff;
    [[maybe_unused]] std::uint32_t e_flags;
    [[maybe_unused]] std::uint16_t e_ehsize;
    [[maybe_unused]] std::uint16_t e_phentsize;
    [[maybe_unused]] std::uint16_t e_phnum;
    [[maybe_unused]] std::uint16_t e_shentsize;
    [[maybe_unused]] std::uint16_t e_shnum;
    [[maybe_unused]] std::uint16_t e_shstrndx;
};

struct Elf64Shdr {
    [[maybe_unused]] std::uint32_t sh_name;
    [[maybe_unused]] std::uint32_t sh_type;
    [[maybe_unused]] std::uint64_t sh_flags;
    [[maybe_unused]] std::uint64_t sh_addr;
    [[maybe_unused]] std::uint64_t sh_offset;
    [[maybe_unused]] std::uint64_t sh_size;
    [[maybe_unused]] std::uint32_t sh_link;
    [[maybe_unused]] std::uint32_t sh_info;
    [[maybe_unused]] std::uint64_t sh_addralign;
    [[maybe_unused]] std::uint64_t sh_entsize;
};

struct Elf64Sym {
    [[maybe_unused]] std::uint32_t st_name;
    [[maybe_unused]] std::uint8_t  st_info;
    [[maybe_unused]] std::uint8_t  st_other;
    [[maybe_unused]] std::uint16_t st_shndx;
    [[maybe_unused]] std::uint64_t st_value;
    [[maybe_unused]] std::uint64_t st_size;
};

struct MachHeader64 {
    std::uint32_t magic;
    std::uint32_t cputype;
    std::uint32_t cpusubtype;
    std::uint32_t filetype;
    std::uint32_t ncmds;
    std::uint32_t sizeofcmds;
    std::uint32_t flags;
    std::uint32_t reserved;
};

struct LoadCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
};

struct SymtabCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint32_t symoff;
    std::uint32_t nsyms;
    std::uint32_t stroff;
    std::uint32_t strsize;
};

struct Nlist64 {
    std::uint32_t n_strx;
    std::uint8_t  n_type;
    std::uint8_t  n_sect;
    std::uint16_t n_desc;
    std::uint64_t n_value;
};

struct DyldInfoCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint32_t rebase_off;
    std::uint32_t rebase_size;
    std::uint32_t bind_off;
    std::uint32_t bind_size;
    std::uint32_t weak_bind_off;
    std::uint32_t weak_bind_size;
    std::uint32_t lazy_bind_off;
    std::uint32_t lazy_bind_size;
    std::uint32_t export_off;
    std::uint32_t export_size;
};

struct LinkeditDataCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint32_t dataoff;
    std::uint32_t datasize;
};

struct DyldChainedFixupsHeader {
    std::uint32_t fixups_version;
    std::uint32_t starts_offset;
    std::uint32_t imports_offset;
    std::uint32_t symbols_offset;
    std::uint32_t imports_count;
    std::uint32_t imports_format;
    std::uint32_t symbols_format;
};

struct FatHeader {
    std::uint32_t magic;
    std::uint32_t nfat_arch;
};

struct FatArch {
    std::uint32_t cputype;
    std::uint32_t cpusubtype;
    std::uint32_t offset;
    std::uint32_t size;
    std::uint32_t align;
};

struct FatArch64 {
    std::uint32_t cputype;
    std::uint32_t cpusubtype;
    std::uint64_t offset;
    std::uint64_t size;
    std::uint32_t align;
    std::uint32_t reserved;
};
#pragma pack(pop)

constexpr std::uint32_t kShtDynsym = 11;
constexpr std::uint16_t kShnUndef  = 0;
constexpr std::uint8_t  kStbGlobal = 1;
constexpr std::uint8_t  kStbWeak   = 2;

constexpr std::uint32_t kMhMagic64             = 0xFEEDFACFu;
constexpr std::uint32_t kFatMagic              = 0xCAFEBABEu;
constexpr std::uint32_t kFatCigam              = 0xBEBAFECAu;
constexpr std::uint32_t kFatMagic64            = 0xCAFEBABFu;
constexpr std::uint32_t kFatCigam64            = 0xBFBAFECAu;
constexpr std::uint32_t kLcSymtab              = 0x00000002u;
constexpr std::uint32_t kLcDyldInfo            = 0x00000022u;
constexpr std::uint32_t kLcDyldInfoOnly        = 0x80000022u;
constexpr std::uint32_t kLcDyldChainedFixups   = 0x80000034u;
constexpr std::uint8_t  kMachONStab            = 0xE0u;
constexpr std::uint8_t  kMachONType            = 0x0Eu;
constexpr std::uint8_t  kMachONUndf            = 0x00u;
constexpr std::uint8_t  kMachONExt             = 0x01u;
constexpr std::uint16_t kMachONWeakRef         = 0x0040u;
constexpr std::uint8_t  kBindOpcodeMask        = 0xF0u;
constexpr std::uint8_t  kBindImmediateMask     = 0x0Fu;
constexpr std::uint8_t  kBindSymbolWeakImport  = 0x01u;
constexpr std::uint32_t kChainedImport         = 1u;
constexpr std::uint32_t kChainedImportAddend   = 2u;
constexpr std::uint32_t kChainedImportAddend64 = 3u;

[[nodiscard]] bool shouldWeakenSymbol(const std::string_view sym) noexcept {
    if (sym.starts_with("uv_") || sym.starts_with("napi_") || sym.starts_with("node_api_") ||
        sym.starts_with("node_")) {
        return true;
    }
    if (sym.starts_with("_Z")) {
        return sym.contains("2v8") || sym.contains("4node") || sym.contains("5cppgc") || sym.contains("12v8_inspector");
    }
    return false;
}

[[nodiscard]] auto stripMachOUnderscore(std::string_view sym) noexcept -> std::string_view {
    if (!sym.empty() && sym.front() == '_') {
        sym.remove_prefix(1);
    }
    return sym;
}

[[nodiscard]] bool skipLeb128(const std::span<std::uint8_t> buf, std::size_t& cursor) noexcept {
    while (cursor < buf.size()) {
        if ((buf[cursor++] & 0x80u) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] auto weakenMachOBindStream(const std::span<std::uint8_t> stream) noexcept -> std::size_t {
    std::size_t modified = 0;
    std::size_t i        = 0;
    while (i < stream.size()) {
        const std::size_t  opPos  = i++;
        const std::uint8_t byte   = stream[opPos];
        const std::uint8_t opcode = byte & kBindOpcodeMask;
        const std::uint8_t imm    = byte & kBindImmediateMask;

        switch (opcode) {
        case 0x00u: // BIND_OPCODE_DONE
        case 0x10u: // BIND_OPCODE_SET_DYLIB_ORDINAL_IMM
        case 0x30u: // BIND_OPCODE_SET_DYLIB_SPECIAL_IMM
        case 0x50u: // BIND_OPCODE_SET_TYPE_IMM
        case 0x90u: // BIND_OPCODE_DO_BIND
        case 0xB0u: // BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED
            break;
        case 0x20u: // BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB
        case 0x60u: // BIND_OPCODE_SET_ADDEND_SLEB
        case 0x70u: // BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB
        case 0x80u: // BIND_OPCODE_ADD_ADDR_ULEB
        case 0xA0u: // BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB
            if (!skipLeb128(stream, i)) {
                return modified;
            }
            break;
        case 0xC0u: // BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB
            if (!skipLeb128(stream, i) || !skipLeb128(stream, i)) {
                return modified;
            }
            break;
        case 0xD0u: // BIND_OPCODE_THREADED
            if (imm == 0x00u && !skipLeb128(stream, i)) {
                return modified;
            }
            break;
        case 0x40u: { // BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM
            const std::size_t strStart = i;
            while (i < stream.size() && stream[i] != 0) {
                ++i;
            }
            if (i >= stream.size()) {
                return modified;
            }
            const std::string_view rawSym(reinterpret_cast<const char*>(stream.data() + strStart), i - strStart);
            ++i; // consume NUL
            if (shouldWeakenSymbol(stripMachOUnderscore(rawSym)) && (stream[opPos] & kBindSymbolWeakImport) == 0) {
                stream[opPos] = static_cast<std::uint8_t>(stream[opPos] | kBindSymbolWeakImport);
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

[[nodiscard]] auto weakenMachOChainedFixups(const std::span<std::uint8_t> fixups) noexcept -> std::size_t {
    if (fixups.size() < sizeof(DyldChainedFixupsHeader)) {
        return 0;
    }
    DyldChainedFixupsHeader hdr{};
    std::memcpy(&hdr, fixups.data(), sizeof(hdr));
    if (hdr.symbols_format != 0 || hdr.imports_count == 0 || hdr.imports_offset >= fixups.size() ||
        hdr.symbols_offset >= fixups.size()) {
        return 0;
    }

    const auto* const symbolsBase = reinterpret_cast<const char*>(fixups.data() + hdr.symbols_offset);
    const std::size_t symbolsCap  = fixups.size() - hdr.symbols_offset;
    std::size_t       modified    = 0;

    const auto shouldWeakenAtNameOff = [&](const std::uint64_t nameOff) noexcept -> bool {
        if (nameOff >= symbolsCap) {
            return false;
        }
        const char* const      p   = symbolsBase + nameOff;
        const std::size_t      rem = symbolsCap - static_cast<std::size_t>(nameOff);
        const std::string_view raw(p, ::strnlen(p, rem));
        return shouldWeakenSymbol(stripMachOUnderscore(raw));
    };

    if (hdr.imports_format == kChainedImport || hdr.imports_format == kChainedImportAddend) {
        const std::size_t stride = hdr.imports_format == kChainedImport ? 4u : 8u;
        if (fixups.size() - hdr.imports_offset < static_cast<std::size_t>(hdr.imports_count) * stride) {
            return 0;
        }
        for (std::uint32_t idx = 0; idx < hdr.imports_count; ++idx) {
            const std::size_t off = hdr.imports_offset + static_cast<std::size_t>(idx) * stride;
            std::uint32_t     raw = 0;
            std::memcpy(&raw, fixups.data() + off, sizeof(raw));
            const std::uint32_t nameOff = raw >> 9u;
            if ((raw & 0x100u) == 0 && shouldWeakenAtNameOff(nameOff)) {
                raw |= 0x100u;
                std::memcpy(fixups.data() + off, &raw, sizeof(raw));
                ++modified;
            }
        }
    } else if (hdr.imports_format == kChainedImportAddend64) {
        constexpr std::size_t kStride = 16u;
        if (fixups.size() - hdr.imports_offset < static_cast<std::size_t>(hdr.imports_count) * kStride) {
            return 0;
        }
        for (std::uint32_t idx = 0; idx < hdr.imports_count; ++idx) {
            const std::size_t off = hdr.imports_offset + static_cast<std::size_t>(idx) * kStride;
            std::uint64_t     raw = 0;
            std::memcpy(&raw, fixups.data() + off, sizeof(raw));
            const std::uint64_t nameOff = raw >> 32u;
            if ((raw & 0x10000ULL) == 0 && shouldWeakenAtNameOff(nameOff)) {
                raw |= 0x10000ULL;
                std::memcpy(fixups.data() + off, &raw, sizeof(raw));
                ++modified;
            }
        }
    }

    return modified;
}

[[nodiscard]] int weakenMachO64Slice(const std::span<std::uint8_t> slice,
                                     const char* const             path,
                                     std::size_t&                  outModified) {
    if (slice.size() < sizeof(MachHeader64)) {
        std::cerr << "CloverWeakenSym: Mach-O slice too small in " << path << "\n";
        return 1;
    }
    MachHeader64 mh{};
    std::memcpy(&mh, slice.data(), sizeof(mh));
    if (mh.magic != kMhMagic64) {
        std::cerr << "CloverWeakenSym: unsupported Mach-O slice magic in " << path << "\n";
        return 1;
    }
    if (sizeof(MachHeader64) + mh.sizeofcmds > slice.size()) {
        std::cerr << "CloverWeakenSym: truncated Mach-O load commands in " << path << "\n";
        return 1;
    }

    std::size_t cmdOff = sizeof(MachHeader64);
    for (std::uint32_t c = 0; c < mh.ncmds; ++c) {
        if (cmdOff + sizeof(LoadCommand) > sizeof(MachHeader64) + mh.sizeofcmds) {
            std::cerr << "CloverWeakenSym: malformed Mach-O load command table in " << path << "\n";
            return 1;
        }
        LoadCommand lc{};
        std::memcpy(&lc, slice.data() + cmdOff, sizeof(lc));
        if (lc.cmdsize < sizeof(LoadCommand) || cmdOff + lc.cmdsize > sizeof(MachHeader64) + mh.sizeofcmds) {
            std::cerr << "CloverWeakenSym: invalid Mach-O cmdsize in " << path << "\n";
            return 1;
        }

        if (lc.cmd == kLcSymtab && lc.cmdsize >= sizeof(SymtabCommand)) {
            SymtabCommand symCmd{};
            std::memcpy(&symCmd, slice.data() + cmdOff, sizeof(symCmd));
            const std::size_t symBytes = static_cast<std::size_t>(symCmd.nsyms) * sizeof(Nlist64);
            if (symCmd.symoff > slice.size() || slice.size() - symCmd.symoff < symBytes ||
                symCmd.stroff > slice.size() || slice.size() - symCmd.stroff < symCmd.strsize) {
                std::cerr << "CloverWeakenSym: out-of-bounds Mach-O LC_SYMTAB in " << path << "\n";
                return 1;
            }
            const auto* const strtab = reinterpret_cast<const char*>(slice.data() + symCmd.stroff);
            for (std::uint32_t i = 0; i < symCmd.nsyms; ++i) {
                const std::size_t entryOff = static_cast<std::size_t>(symCmd.symoff) + i * sizeof(Nlist64);
                Nlist64           nl{};
                std::memcpy(&nl, slice.data() + entryOff, sizeof(nl));
                const bool isUndefExt = (nl.n_type & kMachONStab) == 0 && (nl.n_type & kMachONType) == kMachONUndf &&
                                        (nl.n_type & kMachONExt) != 0 && nl.n_value == 0;
                if (!isUndefExt || nl.n_strx == 0 || nl.n_strx >= symCmd.strsize) {
                    continue;
                }
                const char* const      raw  = strtab + nl.n_strx;
                const std::size_t      cap  = symCmd.strsize - nl.n_strx;
                const std::string_view name = stripMachOUnderscore({raw, ::strnlen(raw, cap)});
                if (!shouldWeakenSymbol(name) || (nl.n_desc & kMachONWeakRef) != 0) {
                    continue;
                }
                nl.n_desc = static_cast<std::uint16_t>(nl.n_desc | kMachONWeakRef);
                std::memcpy(slice.data() + entryOff, &nl, sizeof(nl));
                ++outModified;
            }
        } else if ((lc.cmd == kLcDyldInfo || lc.cmd == kLcDyldInfoOnly) && lc.cmdsize >= sizeof(DyldInfoCommand)) {
            DyldInfoCommand di{};
            std::memcpy(&di, slice.data() + cmdOff, sizeof(di));
            if (di.bind_off != 0 && di.bind_size != 0) {
                if (di.bind_off > slice.size() || slice.size() - di.bind_off < di.bind_size) {
                    std::cerr << "CloverWeakenSym: out-of-bounds Mach-O bind info in " << path << "\n";
                    return 1;
                }
                outModified += weakenMachOBindStream(slice.subspan(di.bind_off, di.bind_size));
            }
            if (di.lazy_bind_off != 0 && di.lazy_bind_size != 0) {
                if (di.lazy_bind_off > slice.size() || slice.size() - di.lazy_bind_off < di.lazy_bind_size) {
                    std::cerr << "CloverWeakenSym: out-of-bounds Mach-O lazy_bind info in " << path << "\n";
                    return 1;
                }
                outModified += weakenMachOBindStream(slice.subspan(di.lazy_bind_off, di.lazy_bind_size));
            }
        } else if (lc.cmd == kLcDyldChainedFixups && lc.cmdsize >= sizeof(LinkeditDataCommand)) {
            LinkeditDataCommand led{};
            std::memcpy(&led, slice.data() + cmdOff, sizeof(led));
            if (led.dataoff != 0 && led.datasize != 0) {
                if (led.dataoff > slice.size() || slice.size() - led.dataoff < led.datasize) {
                    std::cerr << "CloverWeakenSym: out-of-bounds Mach-O chained fixups in " << path << "\n";
                    return 1;
                }
                outModified += weakenMachOChainedFixups(slice.subspan(led.dataoff, led.datasize));
            }
        }

        cmdOff += lc.cmdsize;
    }

    return 0;
}

[[nodiscard]] auto toHostBigEndian32(const std::uint32_t v) noexcept -> std::uint32_t {
    if constexpr (std::endian::native == std::endian::little) {
        return std::byteswap(v);
    }
    return v;
}

[[nodiscard]] auto toHostBigEndian64(const std::uint64_t v) noexcept -> std::uint64_t {
    if constexpr (std::endian::native == std::endian::little) {
        return std::byteswap(v);
    }
    return v;
}

[[nodiscard]] int weakenElf64(std::vector<std::uint8_t>& image, const char* const path, std::size_t& outModified) {
    if (image.size() < sizeof(Elf64Ehdr)) {
        std::cerr << "CloverWeakenSym: ELF file too small: " << path << "\n";
        return 1;
    }
    Elf64Ehdr ehdr{};
    std::memcpy(&ehdr, image.data(), sizeof(ehdr));
    if (ehdr.e_ident[4] != 2 /*ELFCLASS64*/ || ehdr.e_ident[5] != 1 /*ELFDATA2LSB*/) {
        std::cerr << "CloverWeakenSym: unsupported ELF header in " << path << "\n";
        return 1;
    }

    if (ehdr.e_shoff == 0 || ehdr.e_shnum == 0 || ehdr.e_shentsize != sizeof(Elf64Shdr)) {
        return 0;
    }
    const std::size_t shTableBytes = static_cast<std::size_t>(ehdr.e_shnum) * sizeof(Elf64Shdr);
    if (ehdr.e_shoff > image.size() || image.size() - ehdr.e_shoff < shTableBytes) {
        std::cerr << "CloverWeakenSym: truncated section header table in " << path << "\n";
        return 1;
    }

    std::vector<Elf64Shdr> shdrs(ehdr.e_shnum);
    std::memcpy(shdrs.data(), image.data() + ehdr.e_shoff, shTableBytes);

    for (const auto& sh: shdrs) {
        if (sh.sh_type != kShtDynsym || sh.sh_entsize != sizeof(Elf64Sym) || sh.sh_link >= shdrs.size()) {
            continue;
        }
        const auto& strSh = shdrs[sh.sh_link];
        if (sh.sh_offset > image.size() || image.size() - sh.sh_offset < sh.sh_size || strSh.sh_offset > image.size() ||
            image.size() - strSh.sh_offset < strSh.sh_size) {
            std::cerr << "CloverWeakenSym: out-of-bounds dynsym/dynstr in " << path << "\n";
            return 1;
        }

        const auto symCount = sh.sh_size / sizeof(Elf64Sym);
        auto       strtab   = reinterpret_cast<const char*>(image.data() + strSh.sh_offset);
        const auto strSize  = static_cast<std::size_t>(strSh.sh_size);

        for (std::size_t i = sh.sh_info; i < symCount; ++i) {
            const std::size_t symOff = static_cast<std::size_t>(sh.sh_offset) + i * sizeof(Elf64Sym);
            Elf64Sym          sym{};
            std::memcpy(&sym, image.data() + symOff, sizeof(sym));

            if (sym.st_shndx != kShnUndef || sym.st_info >> 4u != kStbGlobal || sym.st_name >= strSize) {
                continue;
            }
            const char*       rawName = strtab + sym.st_name;
            const std::size_t maxLen  = strSize - sym.st_name;
            if (const std::string_view name(rawName, ::strnlen(rawName, maxLen)); !shouldWeakenSymbol(name)) {
                continue;
            }

            sym.st_info = static_cast<std::uint8_t>((kStbWeak << 4u) | (sym.st_info & 0x0fu));
            std::memcpy(image.data() + symOff, &sym, sizeof(sym));
            ++outModified;
        }
    }
    return 0;
}

} // namespace

int main(const int argc, char** const argv) {
    if (argc != 2) {
        std::cerr << "usage: CloverWeakenSym <elf-or-macho-shared-object>\n";
        return 1;
    }

    const char* const path = argv[1];
    std::ifstream     in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        std::cerr << "CloverWeakenSym: cannot open " << path << "\n";
        return 1;
    }
    const auto fileSize = in.tellg();
    if (fileSize < 16) {
        std::cerr << "CloverWeakenSym: file too small: " << path << "\n";
        return 1;
    }

    std::vector<std::uint8_t> image(static_cast<std::size_t>(fileSize));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(image.data()), static_cast<std::streamsize>(image.size()))) {
        std::cerr << "CloverWeakenSym: failed to read " << path << "\n";
        return 1;
    }
    in.close();

    std::uint32_t magic = 0;
    std::memcpy(&magic, image.data(), sizeof(magic));

    std::size_t modifiedCount = 0;
    int         rc            = 0;

    if (image[0] == 0x7Fu && image[1] == 'E' && image[2] == 'L' && image[3] == 'F') {
        rc = weakenElf64(image, path, modifiedCount);
    } else if (magic == kMhMagic64) {
        rc = weakenMachO64Slice(std::span(image), path, modifiedCount);
    } else if (magic == kFatMagic || magic == kFatCigam) {
        if (image.size() < sizeof(FatHeader)) {
            std::cerr << "CloverWeakenSym: truncated Fat Mach-O header in " << path << "\n";
            return 1;
        }
        FatHeader fh{};
        std::memcpy(&fh, image.data(), sizeof(fh));
        const std::uint32_t nArch = magic == kFatCigam ? std::byteswap(fh.nfat_arch) : fh.nfat_arch;
        if (sizeof(FatHeader) + static_cast<std::size_t>(nArch) * sizeof(FatArch) > image.size()) {
            std::cerr << "CloverWeakenSym: truncated Fat Mach-O arch table in " << path << "\n";
            return 1;
        }
        for (std::uint32_t i = 0; i < nArch && rc == 0; ++i) {
            FatArch fa{};
            std::memcpy(&fa, image.data() + sizeof(FatHeader) + i * sizeof(FatArch), sizeof(fa));
            const auto off  = static_cast<std::size_t>(toHostBigEndian32(fa.offset));
            const auto size = static_cast<std::size_t>(toHostBigEndian32(fa.size));
            if (off > image.size() || image.size() - off < size) {
                std::cerr << "CloverWeakenSym: out-of-bounds Fat Mach-O slice in " << path << "\n";
                return 1;
            }
            rc = weakenMachO64Slice(std::span(image).subspan(off, size), path, modifiedCount);
        }
    } else if (magic == kFatMagic64 || magic == kFatCigam64) {
        if (image.size() < sizeof(FatHeader)) {
            std::cerr << "CloverWeakenSym: truncated Fat64 Mach-O header in " << path << "\n";
            return 1;
        }
        FatHeader fh{};
        std::memcpy(&fh, image.data(), sizeof(fh));
        const std::uint32_t nArch = magic == kFatCigam64 ? std::byteswap(fh.nfat_arch) : fh.nfat_arch;
        if (sizeof(FatHeader) + static_cast<std::size_t>(nArch) * sizeof(FatArch64) > image.size()) {
            std::cerr << "CloverWeakenSym: truncated Fat64 Mach-O arch table in " << path << "\n";
            return 1;
        }
        for (std::uint32_t i = 0; i < nArch && rc == 0; ++i) {
            FatArch64 fa{};
            std::memcpy(&fa, image.data() + sizeof(FatHeader) + i * sizeof(FatArch64), sizeof(fa));
            const auto off  = static_cast<std::size_t>(toHostBigEndian64(fa.offset));
            const auto size = static_cast<std::size_t>(toHostBigEndian64(fa.size));
            if (off > image.size() || image.size() - off < size) {
                std::cerr << "CloverWeakenSym: out-of-bounds Fat64 Mach-O slice in " << path << "\n";
                return 1;
            }
            rc = weakenMachO64Slice(std::span(image).subspan(off, size), path, modifiedCount);
        }
    } else {
        std::cerr << "CloverWeakenSym: unsupported binary format in " << path << "\n";
        return 1;
    }

    if (rc != 0) {
        return rc;
    }
    if (modifiedCount == 0) {
        return 0;
    }

    if (std::ofstream out(path, std::ios::binary | std::ios::trunc);
        !out || !out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size())) ||
        !out.flush()) {
        std::cerr << "CloverWeakenSym: failed to write updated binary to " << path << "\n";
        return 1;
    }
    return 0;
}
