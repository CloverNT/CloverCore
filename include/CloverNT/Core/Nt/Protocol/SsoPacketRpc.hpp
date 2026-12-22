#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/Nt/Segments.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Nt::Protocol {

[[nodiscard]] auto EncodeLongMsgClientInfo(bool isWindows, std::uint32_t opType = 4u) -> std::vector<std::uint8_t>;

inline constexpr std::size_t      kMaxMultiForwardTreeDepth    = 4;
inline constexpr std::string_view kDegradedMultiForwardMsgText = "[合并转发]该消息不支持查看";

struct EmbeddedMultiForwardExtract {
    std::string resId;
    std::string fileName;
    std::string arkJson;
    std::string xmlContent;
    bool        isXml{false};
};

[[nodiscard]] auto EncodeDegradedMultiForwardTextMsgBody(std::string_view text = kDegradedMultiForwardMsgText)
        -> std::vector<std::uint8_t>;

[[nodiscard]] auto ExtractEmbeddedMultiForwardFromMsgBody(std::span<const std::uint8_t> rawBody)
        -> std::optional<EmbeddedMultiForwardExtract>;

[[nodiscard]] auto RewriteEmbeddedMultiForwardMsgBody(const EmbeddedMultiForwardExtract& extracted,
                                                      std::string_view remapUniseq) -> std::vector<std::uint8_t>;

[[nodiscard]] auto RemapFetchedMultiMsgTransmit(std::span<const std::uint8_t>           rawTransmit,
                                                std::string_view                        remapUniseq,
                                                std::vector<std::vector<std::uint8_t>>& descendantItems,
                                                std::size_t                             rootDepth = 1) -> bool;

[[nodiscard]] auto
CallOidb(std::uint32_t cmd, std::uint32_t serviceType, std::vector<std::uint8_t> body, std::uint32_t timeoutMs = 10000)
        -> Async::Future<std::vector<std::uint8_t>>;

[[nodiscard]] auto SendRawSso(std::string command, std::vector<std::uint8_t> body, std::uint32_t timeoutMs = 10000)
        -> Async::Future<std::vector<std::uint8_t>>;

struct MultiForwardArkResult {
    std::string resId;
    std::string arkJson;
};

[[nodiscard]] auto UploadAndBuildMultiForwardArk(const CloverNT::Nt::Peer&              peer,
                                                 std::vector<CloverNT::Nt::ForwardNode> nodes,
                                                 std::string                            prompt  = {},
                                                 std::string                            summary = {},
                                                 std::string source = {}) -> Async::Future<MultiForwardArkResult>;

[[nodiscard]] auto FetchMultiForwardByResId(std::string resId)
        -> Async::Future<std::vector<CloverNT::Nt::MessageRecord>>;

} // namespace CloverNT::Core::Nt::Protocol
