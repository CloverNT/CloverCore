#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <string>

namespace CloverNT::Core::Bindings {

class NtOcrApi : public Alka::Trackable {
public:
    NtOcrApi() = default;

    [[nodiscard]] auto ocrImage(std::string imageFile) const -> Alka::Promise<CloverNT::Nt::OcrResult>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtOcrApi> : Class<CloverNT::Core::Bindings::NtOcrApi, "NtOcrApi"> {
    using O                       = CloverNT::Core::Bindings::NtOcrApi;
    static constexpr auto doc     = "QQNT optical character recognition (image OCR) service.";
    static constexpr auto members = Alka::members(Alka::method<&O::ocrImage>(arg("imageFile")));
};
