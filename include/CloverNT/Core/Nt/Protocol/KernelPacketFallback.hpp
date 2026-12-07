#pragma once
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::NtEngine::PacketFallback {

[[nodiscard]] auto encodeSpecialTitle0x8fc_2Body(std::int64_t     groupId,
                                                 std::string_view memberUid,
                                                 std::string_view specialTitle,
                                                 std::int64_t     expireSeconds = -1) -> std::vector<std::uint8_t>;

[[nodiscard]] auto encodeGroupSignIn0xeb7_1Body(std::int64_t selfUin, std::int64_t groupId, std::string_view qqVersion)
        -> std::vector<std::uint8_t>;

[[nodiscard]] auto encodeLongMsgClientInfo(bool isWindows, std::uint32_t opType = 4u) -> std::vector<std::uint8_t>;

struct EmbeddedMultiForwardExtract {
    std::string resId;
    std::string arkJson;
    std::string xmlContent;
    bool        isXml{false};
};

[[nodiscard]] auto extractEmbeddedMultiForwardFromMsgBody(std::span<const std::uint8_t> rawBody)
        -> std::optional<EmbeddedMultiForwardExtract>;

[[nodiscard]] auto rewriteEmbeddedMultiForwardMsgBody(const EmbeddedMultiForwardExtract& extracted,
                                                      std::string_view remapUniseq) -> std::vector<std::uint8_t>;

[[nodiscard]] auto remapFetchedMultiMsgTransmit(std::span<const std::uint8_t>           rawTransmit,
                                                std::string_view                        remapUniseq,
                                                std::vector<std::vector<std::uint8_t>>& descendantItems) -> bool;

[[nodiscard]] auto
callOidb(std::uint32_t cmd, std::uint32_t serviceType, std::vector<std::uint8_t> body, std::uint32_t timeoutMs = 10000)
        -> Async::Future<std::vector<std::uint8_t>>;

[[nodiscard]] auto sendRawSso(std::string command, std::vector<std::uint8_t> body, std::uint32_t timeoutMs = 10000)
        -> Async::Future<std::vector<std::uint8_t>>;

[[nodiscard]] auto setGroupSpecialTitle0x8fc_2(std::int64_t groupId,
                                               std::string  memberUid,
                                               std::string  specialTitle,
                                               std::int64_t expireSeconds = -1) -> Async::Future<void>;

[[nodiscard]] auto groupSignIn0xeb7_1(std::int64_t selfUin, std::int64_t groupId, std::string qqVersion = {})
        -> Async::Future<void>;

struct MultiForwardArkResult {
    std::string resId;
    std::string arkJson;
};

[[nodiscard]] auto uploadAndBuildMultiForwardArk(const Nt::Peer&              peer,
                                                 std::vector<Nt::ForwardNode> nodes,
                                                 std::string                  prompt  = {},
                                                 std::string                  summary = {},
                                                 std::string source = {}) -> Async::Future<MultiForwardArkResult>;

[[nodiscard]] auto fetchMultiForwardByResId(std::string resId) -> Async::Future<std::vector<Nt::MessageRecord>>;

[[nodiscard]] auto queryGroupFileDownloadUrl0x6d6_2(std::int64_t groupId, std::string fileId, std::int32_t busId = 102)
        -> Async::Future<std::string>;

[[nodiscard]] auto queryGroupFileInfo0x6d8_0(std::int64_t groupId, std::string fileId)
        -> Async::Future<std::optional<Nt::GroupFileInfo>>;

[[nodiscard]] auto queryPrivateFileDownloadUrl0xe37_1200(std::string receiverUid,
                                                         std::string fileUuid,
                                                         std::string fileHash = {}) -> Async::Future<std::string>;

[[nodiscard]] auto queryNtv2Rkey0x9067_202(bool isGroup) -> Async::Future<std::string>;

[[nodiscard]] auto
queryThirdPartySig(std::int32_t sigType, std::int64_t appId, std::int32_t clientBid, std::string guid = {})
        -> Async::Future<std::string>;

} // namespace CloverNT::Core::NtEngine::PacketFallback
