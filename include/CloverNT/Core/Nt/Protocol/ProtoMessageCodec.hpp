#pragma once

#include <CloverNT/Nt/Segments.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace CloverNT::Core::Nt::Protocol {

struct DecodedProtoMsgBody {
    std::vector<CloverNT::Nt::MessageSegment>   segments;
    std::string                                 rawText;
    std::optional<CloverNT::Nt::MessageVasInfo> vasInfo;
};

[[nodiscard]] auto DecodePrefixedTextPayload(std::span<const std::uint8_t> data) -> std::optional<std::string>;

[[nodiscard]] auto DecodeProtoMsgBody(std::span<const std::uint8_t> rawBody) -> DecodedProtoMsgBody;

[[nodiscard]] auto SummarizeProtoMsgBodyPreview(std::span<const std::uint8_t> rawBody) -> std::string;

[[nodiscard]] auto DecodeProtoMultiMsgRecord(std::span<const std::uint8_t> msgBytes) -> CloverNT::Nt::MessageRecord;

} // namespace CloverNT::Core::Nt::Protocol
