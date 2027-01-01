#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Platform::BinaryFormat {

#pragma pack(push, 1)
struct Elf64Ehdr {
    std::uint8_t  e_ident[16];
    std::uint16_t e_type;
    std::uint16_t e_machine;
    std::uint32_t e_version;
    std::uint64_t e_entry;
    std::uint64_t e_phoff;
    std::uint64_t e_shoff;
    std::uint32_t e_flags;
    std::uint16_t e_ehsize;
    std::uint16_t e_phentsize;
    std::uint16_t e_phnum;
    std::uint16_t e_shentsize;
    std::uint16_t e_shnum;
    std::uint16_t e_shstrndx;
};

struct Elf64Shdr {
    std::uint32_t sh_name;
    std::uint32_t sh_type;
    std::uint64_t sh_flags;
    std::uint64_t sh_addr;
    std::uint64_t sh_offset;
    std::uint64_t sh_size;
    std::uint32_t sh_link;
    std::uint32_t sh_info;
    std::uint64_t sh_addralign;
    std::uint64_t sh_entsize;
};

struct Elf64Sym {
    std::uint32_t st_name;
    std::uint8_t  st_info;
    std::uint8_t  st_other;
    std::uint16_t st_shndx;
    std::uint64_t st_value;
    std::uint64_t st_size;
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

inline constexpr std::uint32_t kShtDynsym             = 11;
inline constexpr std::uint16_t kShnUndef              = 0;
inline constexpr std::uint8_t  kStbGlobal             = 1;
inline constexpr std::uint8_t  kStbWeak               = 2;
inline constexpr std::uint32_t kMhMagic64             = 0xFEEDFACFu;
inline constexpr std::uint32_t kFatMagic              = 0xCAFEBABEu;
inline constexpr std::uint32_t kFatCigam              = 0xBEBAFECAu;
inline constexpr std::uint32_t kFatMagic64            = 0xCAFEBABFu;
inline constexpr std::uint32_t kFatCigam64            = 0xBFBAFECAu;
inline constexpr std::uint32_t kLcSymtab              = 0x00000002u;
inline constexpr std::uint32_t kLcDyldInfo            = 0x00000022u;
inline constexpr std::uint32_t kLcDyldInfoOnly        = 0x80000022u;
inline constexpr std::uint32_t kLcDyldChainedFixups   = 0x80000034u;
inline constexpr std::uint8_t  kMachONStab            = 0xE0u;
inline constexpr std::uint8_t  kMachONType            = 0x0Eu;
inline constexpr std::uint8_t  kMachONUndf            = 0x00u;
inline constexpr std::uint8_t  kMachONExt             = 0x01u;
inline constexpr std::uint16_t kMachONWeakRef         = 0x0040u;
inline constexpr std::uint8_t  kBindOpcodeMask        = 0xF0u;
inline constexpr std::uint8_t  kBindImmediateMask     = 0x0Fu;
inline constexpr std::uint8_t  kBindSymbolWeakImport  = 0x01u;
inline constexpr std::uint32_t kChainedImport         = 1u;
inline constexpr std::uint32_t kChainedImportAddend   = 2u;
inline constexpr std::uint32_t kChainedImportAddend64 = 3u;

struct WeakenResult {
    bool        ok{true};
    std::size_t modifiedCount{0};
    std::string error;
};

[[nodiscard]] inline auto BoundedStrLen(const char* const ptr, const std::size_t maxLen) noexcept -> std::size_t {
    const void* const nul = std::memchr(ptr, '\0', maxLen);
    return nul != nullptr ? static_cast<std::size_t>(static_cast<const char*>(nul) - ptr) : maxLen;
}

[[nodiscard]] inline bool ShouldWeakenManagedSymbol(const std::string_view sym) noexcept {
    if (sym.starts_with("uv_") || sym.starts_with("napi_") || sym.starts_with("node_api_") ||
        sym.starts_with("node_")) {
        return true;
    }
    if (sym.starts_with("_Z")) {
        return sym.contains("2v8") || sym.contains("4node") || sym.contains("5cppgc") || sym.contains("12v8_inspector");
    }
    return false;
}

[[nodiscard]] inline auto StripMachOUnderscore(std::string_view sym) noexcept -> std::string_view {
    if (!sym.empty() && sym.front() == '_') {
        sym.remove_prefix(1);
    }
    return sym;
}

[[nodiscard]] inline bool SkipLeb128(const std::span<std::uint8_t> buf, std::size_t& cursor) noexcept {
    while (cursor < buf.size()) {
        if ((buf[cursor++] & 0x80u) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline auto ToHostBigEndian32(const std::uint32_t v) noexcept -> std::uint32_t {
    if constexpr (std::endian::native == std::endian::little) {
        return std::byteswap(v);
    }
    return v;
}

[[nodiscard]] inline auto ToHostBigEndian64(const std::uint64_t v) noexcept -> std::uint64_t {
    if constexpr (std::endian::native == std::endian::little) {
        return std::byteswap(v);
    }
    return v;
}

[[nodiscard]] inline auto WeakenMachOBindStream(const std::span<std::uint8_t> stream) noexcept -> std::size_t {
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
            if (!SkipLeb128(stream, i)) {
                return modified;
            }
            break;
        case 0xC0u: // BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB
            if (!SkipLeb128(stream, i) || !SkipLeb128(stream, i)) {
                return modified;
            }
            break;
        case 0xD0u: // BIND_OPCODE_THREADED
            if (imm == 0x00u && !SkipLeb128(stream, i)) {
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
            if (ShouldWeakenManagedSymbol(StripMachOUnderscore(rawSym)) &&
                (stream[opPos] & kBindSymbolWeakImport) == 0) {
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

[[nodiscard]] inline auto WeakenMachOChainedFixups(const std::span<std::uint8_t> fixups) noexcept -> std::size_t {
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
        const std::string_view raw(p, BoundedStrLen(p, rem));
        return ShouldWeakenManagedSymbol(StripMachOUnderscore(raw));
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
            if ((raw & 0x100u) == 0 && shouldWeakenAtNameOff(raw >> 9u)) {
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
            if ((raw & 0x10000ULL) == 0 && shouldWeakenAtNameOff(raw >> 32u)) {
                raw |= 0x10000ULL;
                std::memcpy(fixups.data() + off, &raw, sizeof(raw));
                ++modified;
            }
        }
    }
    return modified;
}

[[nodiscard]] inline auto WeakenMachO64Slice(const std::span<std::uint8_t> slice) -> WeakenResult {
    WeakenResult res{};
    if (slice.size() < sizeof(MachHeader64)) {
        res.ok    = false;
        res.error = "Mach-O slice too small";
        return res;
    }
    MachHeader64 mh{};
    std::memcpy(&mh, slice.data(), sizeof(mh));
    if (mh.magic != kMhMagic64) {
        res.ok    = false;
        res.error = "unsupported Mach-O slice magic";
        return res;
    }
    if (sizeof(MachHeader64) + mh.sizeofcmds > slice.size()) {
        res.ok    = false;
        res.error = "truncated Mach-O load commands";
        return res;
    }

    std::size_t cmdOff = sizeof(MachHeader64);
    for (std::uint32_t c = 0; c < mh.ncmds; ++c) {
        if (cmdOff + sizeof(LoadCommand) > sizeof(MachHeader64) + mh.sizeofcmds) {
            res.ok    = false;
            res.error = "malformed Mach-O load command table";
            return res;
        }
        LoadCommand lc{};
        std::memcpy(&lc, slice.data() + cmdOff, sizeof(lc));
        if (lc.cmdsize < sizeof(LoadCommand) || cmdOff + lc.cmdsize > sizeof(MachHeader64) + mh.sizeofcmds) {
            res.ok    = false;
            res.error = "invalid Mach-O cmdsize";
            return res;
        }

        if (lc.cmd == kLcSymtab && lc.cmdsize >= sizeof(SymtabCommand)) {
            SymtabCommand symCmd{};
            std::memcpy(&symCmd, slice.data() + cmdOff, sizeof(symCmd));
            const std::size_t symBytes = static_cast<std::size_t>(symCmd.nsyms) * sizeof(Nlist64);
            if (symCmd.symoff > slice.size() || slice.size() - symCmd.symoff < symBytes ||
                symCmd.stroff > slice.size() || slice.size() - symCmd.stroff < symCmd.strsize) {
                res.ok    = false;
                res.error = "out-of-bounds Mach-O LC_SYMTAB";
                return res;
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
                const std::string_view name = StripMachOUnderscore({raw, BoundedStrLen(raw, cap)});
                if (!ShouldWeakenManagedSymbol(name) || (nl.n_desc & kMachONWeakRef) != 0) {
                    continue;
                }
                nl.n_desc = static_cast<std::uint16_t>(nl.n_desc | kMachONWeakRef);
                std::memcpy(slice.data() + entryOff, &nl, sizeof(nl));
                ++res.modifiedCount;
            }
        } else if ((lc.cmd == kLcDyldInfo || lc.cmd == kLcDyldInfoOnly) && lc.cmdsize >= sizeof(DyldInfoCommand)) {
            DyldInfoCommand di{};
            std::memcpy(&di, slice.data() + cmdOff, sizeof(di));
            if (di.bind_off != 0 && di.bind_size != 0) {
                if (di.bind_off > slice.size() || slice.size() - di.bind_off < di.bind_size) {
                    res.ok    = false;
                    res.error = "out-of-bounds Mach-O bind info";
                    return res;
                }
                res.modifiedCount += WeakenMachOBindStream(slice.subspan(di.bind_off, di.bind_size));
            }
            if (di.lazy_bind_off != 0 && di.lazy_bind_size != 0) {
                if (di.lazy_bind_off > slice.size() || slice.size() - di.lazy_bind_off < di.lazy_bind_size) {
                    res.ok    = false;
                    res.error = "out-of-bounds Mach-O lazy_bind info";
                    return res;
                }
                res.modifiedCount += WeakenMachOBindStream(slice.subspan(di.lazy_bind_off, di.lazy_bind_size));
            }
        } else if (lc.cmd == kLcDyldChainedFixups && lc.cmdsize >= sizeof(LinkeditDataCommand)) {
            LinkeditDataCommand led{};
            std::memcpy(&led, slice.data() + cmdOff, sizeof(led));
            if (led.dataoff != 0 && led.datasize != 0) {
                if (led.dataoff > slice.size() || slice.size() - led.dataoff < led.datasize) {
                    res.ok    = false;
                    res.error = "out-of-bounds Mach-O chained fixups";
                    return res;
                }
                res.modifiedCount += WeakenMachOChainedFixups(slice.subspan(led.dataoff, led.datasize));
            }
        }
        cmdOff += lc.cmdsize;
    }
    return res;
}

[[nodiscard]] inline auto WeakenMachOBuffer(const std::span<std::uint8_t> image) -> WeakenResult {
    if (image.size() < sizeof(std::uint32_t)) {
        return {.ok = false, .modifiedCount = 0, .error = "Mach-O buffer too small"};
    }
    std::uint32_t magic = 0;
    std::memcpy(&magic, image.data(), sizeof(magic));
    if (magic == kMhMagic64) {
        return WeakenMachO64Slice(image);
    }
    if (magic == kFatMagic || magic == kFatCigam) {
        if (image.size() < sizeof(FatHeader)) {
            return {.ok = false, .modifiedCount = 0, .error = "truncated Fat Mach-O header"};
        }
        FatHeader fh{};
        std::memcpy(&fh, image.data(), sizeof(fh));
        const std::uint32_t nArch = magic == kFatCigam ? std::byteswap(fh.nfat_arch) : fh.nfat_arch;
        if (sizeof(FatHeader) + static_cast<std::size_t>(nArch) * sizeof(FatArch) > image.size()) {
            return {.ok = false, .modifiedCount = 0, .error = "truncated Fat Mach-O arch table"};
        }
        WeakenResult total{};
        for (std::uint32_t i = 0; i < nArch; ++i) {
            FatArch fa{};
            std::memcpy(&fa, image.data() + sizeof(FatHeader) + i * sizeof(FatArch), sizeof(fa));
            const auto off  = static_cast<std::size_t>(ToHostBigEndian32(fa.offset));
            const auto size = static_cast<std::size_t>(ToHostBigEndian32(fa.size));
            if (off > image.size() || image.size() - off < size) {
                return {.ok = false, .modifiedCount = total.modifiedCount, .error = "out-of-bounds Fat Mach-O slice"};
            }
            auto sub = WeakenMachO64Slice(image.subspan(off, size));
            if (!sub.ok) {
                return sub;
            }
            total.modifiedCount += sub.modifiedCount;
        }
        return total;
    }
    if (magic == kFatMagic64 || magic == kFatCigam64) {
        if (image.size() < sizeof(FatHeader)) {
            return {.ok = false, .modifiedCount = 0, .error = "truncated Fat64 Mach-O header"};
        }
        FatHeader fh{};
        std::memcpy(&fh, image.data(), sizeof(fh));
        const std::uint32_t nArch = magic == kFatCigam64 ? std::byteswap(fh.nfat_arch) : fh.nfat_arch;
        if (sizeof(FatHeader) + static_cast<std::size_t>(nArch) * sizeof(FatArch64) > image.size()) {
            return {.ok = false, .modifiedCount = 0, .error = "truncated Fat64 Mach-O arch table"};
        }
        WeakenResult total{};
        for (std::uint32_t i = 0; i < nArch; ++i) {
            FatArch64 fa{};
            std::memcpy(&fa, image.data() + sizeof(FatHeader) + i * sizeof(FatArch64), sizeof(fa));
            const auto off  = ToHostBigEndian64(fa.offset);
            const auto size = ToHostBigEndian64(fa.size);
            if (off > image.size() || image.size() - off < size) {
                return {.ok = false, .modifiedCount = total.modifiedCount, .error = "out-of-bounds Fat64 Mach-O slice"};
            }
            auto sub = WeakenMachO64Slice(image.subspan(off, size));
            if (!sub.ok) {
                return sub;
            }
            total.modifiedCount += sub.modifiedCount;
        }
        return total;
    }
    return {.ok = false, .modifiedCount = 0, .error = "unsupported Mach-O magic"};
}

[[nodiscard]] inline auto WeakenElf64Buffer(const std::span<std::uint8_t> image) -> WeakenResult {
    WeakenResult res{};
    if (image.size() < sizeof(Elf64Ehdr)) {
        res.ok    = false;
        res.error = "ELF file too small";
        return res;
    }
    Elf64Ehdr ehdr{};
    std::memcpy(&ehdr, image.data(), sizeof(ehdr));
    if (ehdr.e_ident[4] != 2 /*ELFCLASS64*/ || ehdr.e_ident[5] != 1 /*ELFDATA2LSB*/) {
        res.ok    = false;
        res.error = "unsupported ELF header";
        return res;
    }

    if (ehdr.e_shoff == 0 || ehdr.e_shnum == 0 || ehdr.e_shentsize != sizeof(Elf64Shdr)) {
        return res;
    }
    const std::size_t shTableBytes = static_cast<std::size_t>(ehdr.e_shnum) * sizeof(Elf64Shdr);
    if (ehdr.e_shoff > image.size() || image.size() - ehdr.e_shoff < shTableBytes) {
        res.ok    = false;
        res.error = "truncated section header table";
        return res;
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
            res.ok    = false;
            res.error = "out-of-bounds dynsym/dynstr";
            return res;
        }

        const auto        symCount = sh.sh_size / sizeof(Elf64Sym);
        const auto* const strtab   = reinterpret_cast<const char*>(image.data() + strSh.sh_offset);
        const auto        strSize  = static_cast<std::size_t>(strSh.sh_size);

        for (std::size_t i = sh.sh_info; i < symCount; ++i) {
            const std::size_t symOff = static_cast<std::size_t>(sh.sh_offset) + i * sizeof(Elf64Sym);
            Elf64Sym          sym{};
            std::memcpy(&sym, image.data() + symOff, sizeof(sym));

            if (sym.st_shndx != kShnUndef || (sym.st_info >> 4u) != kStbGlobal || sym.st_name >= strSize) {
                continue;
            }
            const char* const rawName = strtab + sym.st_name;
            const std::size_t maxLen  = strSize - sym.st_name;
            if (const std::string_view name(rawName, BoundedStrLen(rawName, maxLen));
                !ShouldWeakenManagedSymbol(name)) {
                continue;
            }

            sym.st_info = static_cast<std::uint8_t>((kStbWeak << 4u) | (sym.st_info & 0x0fu));
            std::memcpy(image.data() + symOff, &sym, sizeof(sym));
            ++res.modifiedCount;
        }
    }
    return res;
}

[[nodiscard]] inline auto WeakenBinaryBuffer(const std::span<std::uint8_t> image) -> WeakenResult {
    if (image.size() < 16) {
        return {.ok = false, .modifiedCount = 0, .error = "binary image too small"};
    }
    if (image[0] == 0x7Fu && image[1] == 'E' && image[2] == 'L' && image[3] == 'F') {
        return WeakenElf64Buffer(image);
    }
    std::uint32_t magic = 0;
    std::memcpy(&magic, image.data(), sizeof(magic));
    if (magic == kMhMagic64 || magic == kFatMagic || magic == kFatCigam || magic == kFatMagic64 ||
        magic == kFatCigam64) {
        return WeakenMachOBuffer(image);
    }
    return {.ok = false, .modifiedCount = 0, .error = "unsupported binary format"};
}

} // namespace CloverNT::Core::Platform::BinaryFormat
