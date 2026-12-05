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

[[nodiscard]] auto encodeLongMsgClientInfo(bool isWindows) -> std::vector<std::uint8_t>;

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

} // namespace CloverNT::Core::NtEngine::PacketFallback
