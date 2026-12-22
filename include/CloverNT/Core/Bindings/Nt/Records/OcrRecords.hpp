#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::OcrTextDetection>
    : ReadonlyRecord<CloverNT::Nt::OcrTextDetection, "OcrTextDetection"> {
    static constexpr auto doc = "Detected text line from image OCR.";
};

template <>
struct Alka::Bind<CloverNT::Nt::OcrResult> : ReadonlyRecord<CloverNT::Nt::OcrResult, "OcrResult"> {
    static constexpr auto doc = "Image OCR result.";
};
