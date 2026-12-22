#pragma once

#include <CloverNT/API/Expected.hpp>

#include <cstdint>
#include <span>
#include <string>

namespace CloverNT::Core::Utils {

[[nodiscard]] auto RenderPngQrToTerminal(std::span<const std::uint8_t> pngBytes) -> Expected<std::string>;

} // namespace CloverNT::Core::Utils
