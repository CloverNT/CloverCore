#pragma once

#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace CloverNT::Test {

inline std::atomic gAssertions{0};

inline void CheckImpl(const bool cond, const char* const expr, const char* const file, const int line) {
    gAssertions.fetch_add(1, std::memory_order_relaxed);
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " assertion failed: " << expr << "\n";
        throw std::runtime_error(std::string("Assertion failed: ") + expr);
    }
}

struct TempDir {
    std::filesystem::path path;

    explicit TempDir(const std::string_view prefix) {
        static std::atomic counter{0};
        const auto         stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               (std::string(prefix) + "-" + std::to_string(stamp) + "-" + std::to_string(++counter));
        std::filesystem::create_directories(path);
    }

    TempDir(const TempDir&)            = delete;
    TempDir& operator=(const TempDir&) = delete;

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    void writeFile(const std::filesystem::path& rel, const std::string_view content) const {
        const auto target = path / rel;
        if (target.has_parent_path()) {
            std::filesystem::create_directories(target.parent_path());
        }
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        out << content;
    }
};

template <class Fn>
[[nodiscard]] auto RunSuite(const std::string_view suiteName, Fn&& fn) -> int {
    try {
        fn();
        std::cout << "[PASS] " << suiteName << " passed all " << gAssertions.load(std::memory_order_relaxed)
                  << " assertions.\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[FATAL] " << suiteName << ": " << ex.what() << "\n";
        return 1;
    }
}

} // namespace CloverNT::Test

#define CHECK(...) ::CloverNT::Test::CheckImpl(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)
