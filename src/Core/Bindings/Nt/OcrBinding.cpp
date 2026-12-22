#include <CloverNT/Core/Bindings/Nt/OcrBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtOcrApi::ocrImage(std::string imageFile) const -> Alka::Promise<CloverNT::Nt::OcrResult> {
    return FutureToJsPromise(CloverNT::Nt::Client().ocr().ocrImage(std::move(imageFile)));
}

} // namespace CloverNT::Core::Bindings
