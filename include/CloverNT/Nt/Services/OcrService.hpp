#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/OcrTypes.hpp>

#include <string>

namespace CloverNT::Nt {

class CloverNT_API OcrService {
public:
    [[nodiscard]] auto ocrImage(std::string imageFile) const -> Async::Future<OcrResult>;
};

} // namespace CloverNT::Nt
