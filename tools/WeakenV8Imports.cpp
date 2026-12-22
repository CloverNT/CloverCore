#include <CloverNT/Core/Platform/BinaryFormat.hpp>

#include <cstdint>
#include <fstream>
#include <iostream>
#include <span>
#include <vector>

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

    std::vector<std::uint8_t> image(fileSize);
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(image.data()), static_cast<std::streamsize>(image.size()))) {
        std::cerr << "CloverWeakenSym: failed to read " << path << "\n";
        return 1;
    }
    in.close();

    const auto [ok, modifiedCount, error] =
            CloverNT::Core::Platform::BinaryFormat::WeakenBinaryBuffer(std::span{image});
    if (!ok) {
        std::cerr << "CloverWeakenSym: " << error << " in " << path << "\n";
        return 1;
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
