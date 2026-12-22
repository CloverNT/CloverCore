#ifndef _DARWIN_C_SOURCE
    #define _DARWIN_C_SOURCE 1
#endif

#include <CloverNT/API/Exception.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <utility>
#include <vector>

#include <cxxabi.h>
#include <dlfcn.h>
#include <execinfo.h>

namespace CloverNT {

auto StackTrace::capture(const std::size_t skip, const std::size_t maxFrames) noexcept -> StackTrace {
    StackTrace trace;
    if (maxFrames == 0) {
        return trace;
    }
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
    return trace;
}

auto StackTrace::frames() const -> std::vector<Frame> {
    std::vector<Frame> out;
    out.reserve(mAddresses.size());
    for (const void* address: mAddresses) {
        Frame frame;
        frame.address = address;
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
        out.push_back(std::move(frame));
    }
    return out;
}

} // namespace CloverNT
