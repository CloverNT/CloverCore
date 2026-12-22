#ifndef _GNU_SOURCE
    #define _GNU_SOURCE 1
#endif

#include <CloverNT/API/Exception.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <utility>
#include <vector>

#if __has_include(<execinfo.h>)
    #include <cxxabi.h>
    #include <dlfcn.h>
    #include <execinfo.h>

    #include <cstdlib>
    #define CLOVERNT_HAVE_EXECINFO 1
#else
    #define CLOVERNT_HAVE_EXECINFO 0
#endif

namespace CloverNT {

auto StackTrace::capture([[maybe_unused]] const std::size_t skip, const std::size_t maxFrames) noexcept -> StackTrace {
    StackTrace trace;
    if (maxFrames == 0) {
        return trace;
    }
#if CLOVERNT_HAVE_EXECINFO
    constexpr std::size_t kHardCap = 128;
    if (skip >= kHardCap) {
        return trace;
    }
    const std::size_t cappedMax = std::min(maxFrames, kHardCap - skip);
    const std::size_t want      = cappedMax + skip + 1;
    void*             buffer[kHardCap + 1];
    const int         rawCount = ::backtrace(buffer, static_cast<int>(want));
    if (rawCount <= 0) {
        return trace;
    }
    const auto        count = static_cast<std::size_t>(rawCount);
    const std::size_t start = std::min(skip + 1, count);
    try {
        trace.mAddresses.reserve(std::min(cappedMax, count - start));
        for (std::size_t i = start; i < count && trace.mAddresses.size() < cappedMax; ++i) {
            trace.mAddresses.push_back(buffer[i]);
        }
    } catch (...) {
        trace.mAddresses.clear();
    }
#endif
    return trace;
}

auto StackTrace::frames() const -> std::vector<Frame> {
    std::vector<Frame> out;
    out.reserve(mAddresses.size());
    for (const void* address: mAddresses) {
        Frame frame;
        frame.address = address;
#if CLOVERNT_HAVE_EXECINFO
        Dl_info info{};
        if (::dladdr(address, &info) != 0) {
            if (info.dli_fname != nullptr) {
                frame.module = std::filesystem::path(info.dli_fname).filename().string();
            }
            if (info.dli_sname != nullptr) {
                int   status    = 0;
                char* demangled = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
                if (status == 0 && demangled != nullptr) {
                    frame.function = demangled;
                } else {
                    frame.function = info.dli_sname;
                }
                std::free(demangled);
            }
        }
#endif
        out.push_back(std::move(frame));
    }
    return out;
}

} // namespace CloverNT
