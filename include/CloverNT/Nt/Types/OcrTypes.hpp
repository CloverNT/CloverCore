#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

struct OcrTextDetection {
    std::string  text;
    std::int32_t confidence{};
};

struct OcrResult {
    std::string                   fullText;
    std::vector<OcrTextDetection> detections;
};

} // namespace CloverNT::Nt
