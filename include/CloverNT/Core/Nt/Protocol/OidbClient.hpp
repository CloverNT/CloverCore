#pragma once


#include <CloverNT/Core/Nt/Protocol/SsoPacketRpc.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt::Protocol {

[[nodiscard]] auto EncodeSpecialTitle0x8fc_2Body(std::int64_t     groupId,
                                                 std::string_view memberUid,
                                                 std::string_view specialTitle,
                                                 std::int64_t     expireSeconds = -1) -> std::vector<std::uint8_t>;

[[nodiscard]] auto EncodeGroupSignIn0xeb7_1Body(std::int64_t selfUin, std::int64_t groupId, std::string_view qqVersion)
        -> std::vector<std::uint8_t>;

[[nodiscard]] auto SetGroupSpecialTitle0x8fc_2(std::int64_t groupId,
                                               std::string  memberUid,
                                               std::string  specialTitle,
                                               std::int64_t expireSeconds = -1) -> Async::Future<void>;

[[nodiscard]] auto GroupSignIn0xeb7_1(std::int64_t selfUin, std::int64_t groupId, std::string qqVersion = {})
        -> Async::Future<void>;

[[nodiscard]] auto QueryGroupFileDownloadUrl0x6d6_2(std::int64_t groupId, std::string fileId, std::int32_t busId = 102)
        -> Async::Future<std::string>;

[[nodiscard]] auto QueryGroupFileInfo0x6d8_0(std::int64_t groupId, std::string fileId)
        -> Async::Future<std::optional<CloverNT::Nt::GroupFileInfo>>;

[[nodiscard]] auto QueryPrivateFileDownloadUrl0xe37_1200(std::string receiverUid,
                                                         std::string fileUuid,
                                                         std::string fileHash = {}) -> Async::Future<std::string>;

[[nodiscard]] auto QueryNtv2Rkey0x9067_202(bool isGroup) -> Async::Future<std::string>;

[[nodiscard]] auto
QueryThirdPartySig(std::int32_t sigType, std::int64_t appId, std::int32_t clientBid, std::string guid = {})
        -> Async::Future<std::string>;

[[nodiscard]] auto EncodeVasProfile0xfe1ByUinReq(std::span<const std::int64_t> uins) -> std::vector<std::uint8_t>;
[[nodiscard]] auto EncodeVasProfile0xfe1ByUidReq(std::span<const std::string> uids) -> std::vector<std::uint8_t>;
[[nodiscard]] auto DecodeVasProfile0xfe1Rsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<CloverNT::Nt::UserVasInfo>;

[[nodiscard]] auto EncodeVipDataSsoGetUserDataReq(std::span<const std::int64_t> uins,
                                                  std::string_view source = "qqnt_pc") -> std::vector<std::uint8_t>;
[[nodiscard]] auto DecodeVipDataSsoGetUserDataRsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<CloverNT::Nt::VasVipUserData>;

struct ExtractedPendantImage {
    std::string               extension;
    std::vector<std::uint8_t> data;
};

[[nodiscard]] auto NormalizeScUpdateMaterialUrl(std::string_view rawUrl) -> std::string;
[[nodiscard]] auto ExtractAvatarPendantImageFromArchive(std::span<const std::uint8_t> archiveBytes)
        -> std::optional<ExtractedPendantImage>;

[[nodiscard]] auto EncodeScUpdateUrlQueryReq(std::span<const CloverNT::Nt::VasMaterialQueryItem> items,
                                             std::int64_t                                        selfUin = 0,
                                             std::uint32_t compressMode = 0) -> std::vector<std::uint8_t>;
[[nodiscard]] auto DecodeScUpdateUrlQueryRsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<CloverNT::Nt::VasMaterialUrlInfo>;

[[nodiscard]] auto BuildAvatarPendantPreviewUrl(std::int64_t pendantId) -> std::string;
[[nodiscard]] auto BuildNameplateScid(std::int32_t nameplateId, bool isAlphabetDiy = false, bool preferAvif = true)
        -> std::pair<std::int64_t, std::string>;
[[nodiscard]] auto BuildGuildFullAvatarPendantUrl(std::string_view avatarPendant) -> std::string;

[[nodiscard]] auto EncodeZplanAvatar0x114b_0Req(std::span<const std::string> uids) -> std::vector<std::uint8_t>;
[[nodiscard]] auto DecodeZplanAvatar0x114b_0Rsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<CloverNT::Nt::ZplanAvatarInfo>;

[[nodiscard]] auto EncodeProfileLikeResource0xd14_1Req(std::span<const std::string> scids, std::int64_t selfUin = 0)
        -> std::vector<std::uint8_t>;
[[nodiscard]] auto DecodeProfileLikeResource0xd14_1Rsp(std::span<const std::uint8_t> rawBody)
        -> std::vector<CloverNT::Nt::ProfileLikeResourceInfo>;

[[nodiscard]] auto DecodeVasGroupQuotas0x96a7_1Rsp(std::span<const std::uint8_t> rawBody)
        -> CloverNT::Nt::GroupUpgradeQuotaInfo;

[[nodiscard]] auto EncodeGroupSkinInfo0x88d_0Req(std::int64_t groupId) -> std::vector<std::uint8_t>;
[[nodiscard]] auto DecodeGroupSkinInfo0x88d_0Rsp(std::span<const std::uint8_t> rawBody,
                                                 std::int64_t fallbackGroupId = 0) -> CloverNT::Nt::GroupSkinInfo;

[[nodiscard]] auto ExtractMessageVasInfoFromMsgBody(std::span<const std::uint8_t> rawBody)
        -> std::optional<CloverNT::Nt::MessageVasInfo>;

[[nodiscard]] auto QueryVasProfileByUins0xfe1_2(std::vector<std::int64_t> uins)
        -> Async::Future<std::vector<CloverNT::Nt::UserVasInfo>>;
[[nodiscard]] auto QueryVasProfileByUids0xfe1_8(std::vector<std::string> uids)
        -> Async::Future<std::vector<CloverNT::Nt::UserVasInfo>>;
[[nodiscard]] auto QueryVipUserDataSso(std::vector<std::int64_t> uins)
        -> Async::Future<std::vector<CloverNT::Nt::VasVipUserData>>;
[[nodiscard]] auto QueryScUpdateMaterialUrls(std::vector<CloverNT::Nt::VasMaterialQueryItem> items)
        -> Async::Future<std::vector<CloverNT::Nt::VasMaterialUrlInfo>>;
[[nodiscard]] auto QueryZplanAvatarInfos0x114b_0(std::vector<std::string> uids)
        -> Async::Future<std::vector<CloverNT::Nt::ZplanAvatarInfo>>;
[[nodiscard]] auto QueryProfileLikeResources0xd14_1(std::vector<std::string> scids)
        -> Async::Future<std::vector<CloverNT::Nt::ProfileLikeResourceInfo>>;
[[nodiscard]] auto QueryVasGroupQuotas0x96a7_1() -> Async::Future<CloverNT::Nt::GroupUpgradeQuotaInfo>;
[[nodiscard]] auto QueryGroupSkinInfo0x88d_0(std::int64_t groupId) -> Async::Future<CloverNT::Nt::GroupSkinInfo>;

} // namespace CloverNT::Core::Nt::Protocol
