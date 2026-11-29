#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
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
#pragma pack(pop)

constexpr std::uint32_t kShtDynsym = 11;
constexpr std::uint16_t kShnUndef  = 0;
constexpr std::uint8_t  kStbGlobal = 1;
constexpr std::uint8_t  kStbWeak   = 2;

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

} // namespace

int main(const int argc, char** const argv) {
    if (argc != 2) {
        std::cerr << "usage: CloverWeakenSym <elf-shared-object>\n";
        return 1;
    }

    const char* const path = argv[1];
    std::ifstream     in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        std::cerr << "CloverWeakenSym: cannot open " << path << "\n";
        return 1;
    }
    const auto fileSize = in.tellg();
    if (fileSize < static_cast<std::streamoff>(sizeof(Elf64Ehdr))) {
        std::cerr << "CloverWeakenSym: file too small: " << path << "\n";
        return 1;
    }

    std::vector<std::uint8_t> image(fileSize);
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(image.data()), static_cast<std::streamsize>(image.size()))) {
        std::cerr << "CloverWeakenSym: failed to read " << path << "\n";
        return 1;
    }
    in.close();

    Elf64Ehdr ehdr{};
    std::memcpy(&ehdr, image.data(), sizeof(ehdr));
    if (ehdr.e_ident[0] != 0x7f || ehdr.e_ident[1] != 'E' || ehdr.e_ident[2] != 'L' || ehdr.e_ident[3] != 'F' ||
        ehdr.e_ident[4] != 2 /*ELFCLASS64*/ || ehdr.e_ident[5] != 1 /*ELFDATA2LSB*/) {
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

    std::size_t modifiedCount = 0;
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
            if (const std::string_view name(rawName, strnlen(rawName, maxLen)); !shouldWeakenSymbol(name)) {
                continue;
            }

            sym.st_info = static_cast<std::uint8_t>((kStbWeak << 4u) | (sym.st_info & 0x0fu));
            std::memcpy(image.data() + symOff, &sym, sizeof(sym));
            ++modifiedCount;
        }
    }

    if (modifiedCount == 0) {
        return 0;
    }

    if (std::ofstream out(path, std::ios::binary | std::ios::trunc);
        !out || !out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size())) ||
        !out.flush()) {
        std::cerr << "CloverWeakenSym: failed to write updated ELF to " << path << "\n";
        return 1;
    }
    return 0;
}
