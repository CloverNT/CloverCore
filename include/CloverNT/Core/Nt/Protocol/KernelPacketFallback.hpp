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

inline constexpr std::size_t      kMaxMultiForwardTreeDepth    = 4;
inline constexpr std::string_view kDegradedMultiForwardMsgText = "[合并转发]该消息不支持查看";

struct EmbeddedMultiForwardExtract {
    std::string resId;
    std::string fileName;
    std::string arkJson;
    std::string xmlContent;
    bool        isXml{false};
};

[[nodiscard]] auto encodeDegradedMultiForwardTextMsgBody(std::string_view text = kDegradedMultiForwardMsgText)
        -> std::vector<std::uint8_t>;

[[nodiscard]] auto extractEmbeddedMultiForwardFromMsgBody(std::span<const std::uint8_t> rawBody)
        -> std::optional<EmbeddedMultiForwardExtract>;

[[nodiscard]] auto rewriteEmbeddedMultiForwardMsgBody(const EmbeddedMultiForwardExtract& extracted,
                                                      std::string_view remapUniseq) -> std::vector<std::uint8_t>;

[[nodiscard]] auto remapFetchedMultiMsgTransmit(std::span<const std::uint8_t>           rawTransmit,
                                                std::string_view                        remapUniseq,
                                                std::vector<std::vector<std::uint8_t>>& descendantItems,
                                                std::size_t                             rootDepth = 1) -> bool;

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

[[nodiscard]] auto encodeVasProfile0xfe1ByUinReq(std::span<const std::int64_t> uins) -> std::vector<std::uint8_t>;
[[nodiscard]] auto encodeVasProfile0xfe1ByUidReq(std::span<const std::string> uids) -> std::vector<std::uint8_t>;
[[nodiscard]] auto decodeVasProfile0xfe1Rsp(std::span<const std::uint8_t> rawBody) -> std::vector<Nt::UserVasInfo>;

[[nodiscard]] auto encodeVipDataSsoGetUserDataReq(std::span<const std::int64_t> uins,
                                                  std::string_view source = "qqnt_pc") -> std::vector<std::uint8_t>;
[[nodiscard]] auto decodeVipDataSsoGetUserDataRsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<Nt::VasVipUserData>;

struct ExtractedPendantImage {
    std::string               extension;
    std::vector<std::uint8_t> data;
};

[[nodiscard]] auto normalizeScUpdateMaterialUrl(std::string_view rawUrl) -> std::string;
[[nodiscard]] auto extractAvatarPendantImageFromArchive(std::span<const std::uint8_t> archiveBytes)
        -> std::optional<ExtractedPendantImage>;

[[nodiscard]] auto encodeScUpdateUrlQueryReq(std::span<const Nt::VasMaterialQueryItem> items,
                                             std::int64_t                              selfUin      = 0,
                                             std::string_view                          qqVersion    = {},
                                             std::uint32_t                             compressMode = 0)
        -> std::vector<std::uint8_t>;
[[nodiscard]] auto decodeScUpdateUrlQueryRsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<Nt::VasMaterialUrlInfo>;

[[nodiscard]] auto buildAvatarPendantPreviewUrl(std::int64_t pendantId) -> std::string;
[[nodiscard]] auto buildNameplateScid(std::int32_t nameplateId, bool isAlphabetDiy = false, bool preferAvif = true)
        -> std::pair<std::int64_t, std::string>;
[[nodiscard]] auto buildGuildFullAvatarPendantUrl(std::string_view avatarPendant) -> std::string;

[[nodiscard]] auto encodeZplanAvatar0x114b_0Req(std::span<const std::string> uids) -> std::vector<std::uint8_t>;
[[nodiscard]] auto decodeZplanAvatar0x114b_0Rsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<Nt::ZplanAvatarInfo>;

[[nodiscard]] auto encodeProfileLikeResource0xd14_1Req(std::span<const std::string> scids,
                                                       std::int64_t                 selfUin = 0,
                                                       std::string_view qqVersion = {}) -> std::vector<std::uint8_t>;
[[nodiscard]] auto decodeProfileLikeResource0xd14_1Rsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<Nt::ProfileLikeResourceInfo>;

[[nodiscard]] auto decodeVasGroupQuotas0x96a7_1Rsp(std::span<const std::uint8_t> rawBody) -> Nt::GroupUpgradeQuotaInfo;

[[nodiscard]] auto encodeGroupSkinInfo0x88d_0Req(std::int64_t groupId) -> std::vector<std::uint8_t>;
[[nodiscard]] auto decodeGroupSkinInfo0x88d_0Rsp(std::span<const std::uint8_t> rawBody,
                                                 std::int64_t fallbackGroupId = 0) -> Nt::GroupSkinInfo;

[[nodiscard]] auto extractMessageVasInfoFromMsgBody(std::span<const std::uint8_t> rawBody)
        -> std::optional<Nt::MessageVasInfo>;

[[nodiscard]] auto queryVasProfileByUins0xfe1_2(std::vector<std::int64_t> uins)
        -> Async::Future<std::vector<Nt::UserVasInfo>>;
[[nodiscard]] auto queryVasProfileByUids0xfe1_8(std::vector<std::string> uids)
        -> Async::Future<std::vector<Nt::UserVasInfo>>;
[[nodiscard]] auto queryVipUserDataSso(std::vector<std::int64_t> uins)
        -> Async::Future<std::vector<Nt::VasVipUserData>>;
[[nodiscard]] auto queryScUpdateMaterialUrls(std::vector<Nt::VasMaterialQueryItem> items)
        -> Async::Future<std::vector<Nt::VasMaterialUrlInfo>>;
[[nodiscard]] auto queryZplanAvatarInfos0x114b_0(std::vector<std::string> uids)
        -> Async::Future<std::vector<Nt::ZplanAvatarInfo>>;
[[nodiscard]] auto queryProfileLikeResources0xd14_1(std::vector<std::string> scids)
        -> Async::Future<std::vector<Nt::ProfileLikeResourceInfo>>;
[[nodiscard]] auto queryVasGroupQuotas0x96a7_1() -> Async::Future<Nt::GroupUpgradeQuotaInfo>;
[[nodiscard]] auto queryGroupSkinInfo0x88d_0(std::int64_t groupId) -> Async::Future<Nt::GroupSkinInfo>;

} // namespace CloverNT::Core::NtEngine::PacketFallback
