#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

struct MediaResourceInfo {
    std::string  fileId;
    std::string  fileName;
    std::string  path;
    std::string  url;
    std::string  md5;
    std::int64_t size{};
    std::int32_t width{};
    std::int32_t height{};
    std::int32_t duration{};
};

} // namespace CloverNT::Nt
