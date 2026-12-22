#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/MessageBuilder.hpp>
#include <CloverNT/Nt/Packet.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <random>
#include <thread>
#include <unordered_map>
#include <utility>

namespace CloverNT::Core::Nt::Protocol {

auto SetGroupSpecialTitle0x8fc_2(const std::int64_t groupId,
                                 std::string        memberUid,
                                 std::string        specialTitle,
                                 const std::int64_t expireSeconds) -> Async::Future<void> {
    auto body = EncodeSpecialTitle0x8fc_2Body(groupId, memberUid, specialTitle, expireSeconds);
    if (auto rsp = co_await CallOidb(0x8fc, 2, std::move(body)); !rsp) {
        throw std::runtime_error(rsp.error().message);
    }
    co_return {};
}

auto GroupSignIn0xeb7_1(const std::int64_t selfUin, const std::int64_t groupId, std::string qqVersion)
        -> Async::Future<void> {
    if (qqVersion.empty()) {
        qqVersion = Host::GetEnvironment().qqVersion;
    }
    auto body = EncodeGroupSignIn0xeb7_1Body(selfUin, groupId, qqVersion);
    if (auto rsp = co_await CallOidb(0xeb7, 1, std::move(body)); !rsp) {
        throw std::runtime_error(rsp.error().message);
    }
    co_return {};
}

auto QueryGroupFileDownloadUrl0x6d6_2(const std::int64_t groupId, std::string fileId, const std::int32_t busId)
        -> Async::Future<std::string> {
    if (groupId <= 0 || fileId.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId or fileId"));
    }
    ProtoWriter dlReq;
    dlReq.writeVarint(1, static_cast<std::uint64_t>(groupId));
    dlReq.writeVarint(2, 3u);
    dlReq.writeVarint(3, static_cast<std::uint32_t>(busId > 0 ? busId : 102));
    dlReq.writeString(4, fileId);

    ProtoWriter reqBody;
    reqBody.writeMessage(3, dlReq);

    auto rsp = co_await CallOidb(0x6d6, 2, std::move(reqBody).finish());
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    const auto dlRsp = ProtoReader::findBytes(*rsp, 3);
    if (!dlRsp) {
        co_return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "0x6d6_2 missing DownloadFileRspBody"));
    }
    if (const auto retCode = static_cast<std::int32_t>(ProtoReader::findVarint(*dlRsp, 1).value_or(0)); retCode != 0) {
        auto wording = ProtoReader::findString(*dlRsp, 3).value_or("");
        if (wording.empty()) {
            wording = ProtoReader::findString(*dlRsp, 2).value_or("");
        }
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       std::format("0x6d6_2 failed (retCode={}): {}", retCode, wording)));
    }
    auto domain = ProtoReader::findString(*dlRsp, 13).value_or("");
    if (domain.empty()) {
        domain = ProtoReader::findString(*dlRsp, 5).value_or("");
    }
    bool useHttps = !domain.empty();
    if (domain.empty()) {
        domain   = ProtoReader::findString(*dlRsp, 4).value_or("");
        useHttps = false;
    }
    const auto urlBytes = ProtoReader::findBytes(*dlRsp, 6);
    if (domain.empty() || !urlBytes || urlBytes->empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "0x6d6_2 returned empty download URL"));
    }
    co_return std::format("{}://{}/ftn_handler/{}/?fname=", useHttps ? "https" : "http", domain, BytesToHex(*urlBytes));
}

auto QueryGroupFileInfo0x6d8_0(const std::int64_t groupId, std::string fileId)
        -> Async::Future<std::optional<CloverNT::Nt::GroupFileInfo>> {
    if (groupId <= 0 || fileId.empty()) {
        co_return std::nullopt;
    }
    for (const std::uint32_t busId: {102u, 104u}) {
        ProtoWriter infoReq;
        infoReq.writeVarint(1, static_cast<std::uint64_t>(groupId));
        infoReq.writeVarint(2, 3u);
        infoReq.writeVarint(3, busId);
        infoReq.writeString(5, fileId);

        ProtoWriter reqBody;
        reqBody.writeMessage(1, infoReq);

        auto rsp = co_await CallOidb(0x6d8, 0, std::move(reqBody).finish());
        if (!rsp) {
            if (busId == 104u) {
                co_return Unexpected(rsp.error());
            }
            continue;
        }
        const auto infoRsp = ProtoReader::findBytes(*rsp, 1);
        if (!infoRsp) {
            continue;
        }
        if (const auto retCode = static_cast<std::int32_t>(ProtoReader::findVarint(*infoRsp, 1).value_or(-1));
            retCode != 0) {
            continue;
        }
        const auto fi = ProtoReader::findBytes(*infoRsp, 4);
        if (!fi) {
            continue;
        }
        CloverNT::Nt::GroupFileInfo out{};
        out.fileId        = ProtoReader::findString(*fi, 1).value_or(fileId);
        out.fileName      = ProtoReader::findString(*fi, 2).value_or("");
        out.fileSize      = static_cast<std::int64_t>(ProtoReader::findVarint(*fi, 3).value_or(0));
        out.busId         = static_cast<std::int32_t>(ProtoReader::findVarint(*fi, 4).value_or(busId));
        out.uploadTime    = static_cast<std::int64_t>(ProtoReader::findVarint(*fi, 6).value_or(0));
        out.deadTime      = static_cast<std::int64_t>(ProtoReader::findVarint(*fi, 7).value_or(0));
        out.modifyTime    = static_cast<std::int64_t>(ProtoReader::findVarint(*fi, 8).value_or(0));
        out.downloadTimes = static_cast<std::int32_t>(ProtoReader::findVarint(*fi, 9).value_or(0));
        if (const auto shaBytes = ProtoReader::findBytes(*fi, 10); shaBytes && !shaBytes->empty()) {
            out.sha1 = BytesToHex(*shaBytes);
        }
        if (const auto Md5Bytes = ProtoReader::findBytes(*fi, 12); Md5Bytes && !Md5Bytes->empty()) {
            out.md5 = BytesToHex(*Md5Bytes);
        }
        out.localPath      = ProtoReader::findString(*fi, 13).value_or("");
        out.uploaderName   = ProtoReader::findString(*fi, 14).value_or("");
        out.uploaderUin    = static_cast<std::int64_t>(ProtoReader::findVarint(*fi, 15).value_or(0));
        out.parentFolderId = ProtoReader::findString(*fi, 16).value_or("/");
        if (out.parentFolderId.empty()) {
            out.parentFolderId = "/";
        }
        co_return out;
    }
    co_return std::nullopt;
}

auto QueryPrivateFileDownloadUrl0xe37_1200(std::string receiverUid, std::string fileUuid, std::string fileHash)
        -> Async::Future<std::string> {
    if (receiverUid.empty() || fileUuid.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "missing receiverUid or fileUuid"));
    }
    ProtoWriter dlReq;
    dlReq.writeString(10, receiverUid);
    dlReq.writeString(20, fileUuid);
    dlReq.writeVarint(30, 2u);
    if (!fileHash.empty()) {
        dlReq.writeString(60, fileHash);
    }
    dlReq.writeVarint(101, 3u);
    dlReq.writeVarint(102, 103u);
    dlReq.writeVarint(200, 1u);

    ProtoWriter ext;
    ext.writeVarint(1, 90570u);

    ProtoWriter reqBody;
    reqBody.writeVarint(1, 1200u);
    reqBody.writeMessage(14, dlReq);
    reqBody.writeVarint(101, 3u);
    reqBody.writeVarint(102, 103u);
    reqBody.writeVarint(200, 1u);
    reqBody.writeMessage(99999, ext);

    auto rsp = co_await CallOidb(0xe37, 1200, std::move(reqBody).finish());
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    const auto subRsp = ProtoReader::findBytes(*rsp, 14);
    if (!subRsp) {
        co_return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "0xe37_1200 missing ApplyDownloadRsp"));
    }
    if (const auto retCode = static_cast<std::int32_t>(ProtoReader::findVarint(*subRsp, 10).value_or(0));
        retCode != 0) {
        const auto msg = ProtoReader::findString(*subRsp, 20).value_or("");
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       std::format("0xe37_1200 failed (retCode={}): {}", retCode, msg)));
    }
    const auto info = ProtoReader::findBytes(*subRsp, 30);
    if (!info) {
        co_return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "0xe37_1200 missing download info"));
    }
    const auto isValidHost = [](const std::string_view sv) noexcept -> bool {
        if (sv.empty() || sv.size() > 253) {
            return false;
        }
        bool hasDot = false;
        for (const unsigned char ch: sv) {
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
                ch == ':') {
                continue;
            }
            if (ch == '.') {
                hasDot = true;
                continue;
            }
            return false;
        }
        return hasDot;
    };

    std::string domain;
    bool        useHttps = true;
    auto        dlKey    = ProtoReader::findBytes(*info, 30);

    if (const auto extMsg = ProtoReader::findBytes(*info, 120)) {
        if (const auto extBody = ProtoReader::findBytes(*extMsg, 102)) {
            if (auto httpsDns = ProtoReader::findString(*extBody, 11); httpsDns && isValidHost(*httpsDns)) {
                domain = std::move(*httpsDns);
            }
            if (!dlKey || dlKey->empty()) {
                dlKey = ProtoReader::findBytes(*extBody, 8);
            }
        }
    }
    if (domain.empty()) {
        for (const std::uint32_t fieldNo: {130u, 150u, 20u}) {
            if (auto cand = ProtoReader::findString(*info, fieldNo); cand && isValidHost(*cand)) {
                domain = std::move(*cand);
                break;
            }
        }
    }
    if (domain.empty()) {
        if (auto ip = ProtoReader::findString(*info, 10); ip && isValidHost(*ip)) {
            domain   = std::move(*ip);
            useHttps = false;
        }
    }
    if (domain.empty() || !dlKey || dlKey->empty()) {
        co_return Unexpected(MakeError(
                ErrorCategory::System, CommonErrorCode::ParseFailed, "0xe37_1200 returned empty download domain/key"));
    }
    co_return std::format("{}://{}/ftn_handler/{}/?fname=", useHttps ? "https" : "http", domain, BytesToHex(*dlKey));
}

auto QueryNtv2Rkey0x9067_202(const bool isGroup) -> Async::Future<std::string> {
    ProtoWriter commonHead;
    commonHead.writeVarint(1, 1u);
    commonHead.writeVarint(2, 202u);

    ProtoWriter sceneInfo;
    sceneInfo.writeVarint(101, 2u);
    sceneInfo.writeVarint(102, 1u);
    sceneInfo.writeVarint(200, 0u);

    ProtoWriter clientMeta;
    clientMeta.writeVarint(1, 2u);

    ProtoWriter reqHead;
    reqHead.writeMessage(1, commonHead);
    reqHead.writeMessage(2, sceneInfo);
    reqHead.writeMessage(3, clientMeta);

    ProtoWriter dlRkeyReq;
    dlRkeyReq.writeVarint(1, 2u);
    dlRkeyReq.writeVarint(1, 10u);
    dlRkeyReq.writeVarint(1, 20u);

    ProtoWriter reqBody;
    reqBody.writeMessage(1, reqHead);
    reqBody.writeMessage(4, dlRkeyReq);

    auto rsp = co_await CallOidb(0x9067, 202, std::move(reqBody).finish());
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    const auto rkeyRsp = ProtoReader::findBytes(*rsp, 4);
    if (!rkeyRsp) {
        co_return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "0x9067_202 missing DownloadRKeyRsp"));
    }
    const std::uint64_t wantedType = isGroup ? 20u : 10u;
    std::string         fallbackRkey;
    for (const auto itemBytes: ProtoReader::findAllBytes(*rkeyRsp, 1)) {
        auto rkey = ProtoReader::findString(itemBytes, 1).value_or("");
        if (rkey.empty()) {
            continue;
        }
        if (const auto rtype = ProtoReader::findVarint(itemBytes, 5).value_or(0); rtype == wantedType) {
            co_return rkey;
        }
        if (fallbackRkey.empty()) {
            fallbackRkey = std::move(rkey);
        }
    }
    if (!fallbackRkey.empty()) {
        co_return fallbackRkey;
    }
    co_return Unexpected(
            MakeError(ErrorCategory::System, CommonErrorCode::NotFound, "0x9067_202 returned no matching rkey"));
}

auto QueryThirdPartySig(const std::int32_t sigType,
                        const std::int64_t appId,
                        const std::int32_t clientBid,
                        std::string        guid) -> Async::Future<std::string> {
    if (appId <= 0 || appId > std::numeric_limits<std::int32_t>::max()) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "appId must be a positive int32"));
    }
    if (sigType < 0 || sigType > 4) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "sigType must be in range [0, 4]"));
    }

    const std::uint32_t effectiveBid = clientBid > 0 ? static_cast<std::uint32_t>(clientBid) : 537328836u;

    if (sigType == 0 || sigType == 1) {
        ProtoWriter req;
        req.writeVarint(2, static_cast<std::uint32_t>(appId));
        req.writeString(3, "");
        req.writeVarint(4, 0u);
        req.writeString(8, guid);
        req.writeVarint(12, effectiveBid);

        const std::uint32_t svc = sigType == 0 ? 12u : 11u;
        auto                rsp = co_await CallOidb(0x9a2, svc, std::move(req).finish());
        if (!rsp) {
            co_return Unexpected(rsp.error());
        }
        const auto sigBytes = ProtoReader::findBytes(*rsp, sigType == 0 ? 10u : 1u);
        if (!sigBytes || sigBytes->empty()) {
            co_return Unexpected(MakeError(ErrorCategory::System,
                                           CommonErrorCode::ParseFailed,
                                           std::format("0x9a2_{} returned empty sig", svc)));
        }
        co_return BytesToHex(*sigBytes);
    }

    if (sigType == 2 || sigType == 3) {
        ProtoWriter req;
        req.writeVarint(1, static_cast<std::uint32_t>(appId));
        req.writeString(2, "");
        req.writeVarint(3, 4u);

        const std::uint32_t svc = sigType == 2 ? 4u : 1u;
        auto                rsp = co_await CallOidb(0x9122, svc, std::move(req).finish());
        if (!rsp) {
            co_return Unexpected(rsp.error());
        }
        const auto nested   = ProtoReader::findBytes(*rsp, sigType == 2 ? 3u : 4u);
        const auto sigBytes = nested ? ProtoReader::findBytes(*nested, 1u) : std::nullopt;
        if (!sigBytes || sigBytes->empty()) {
            co_return Unexpected(MakeError(ErrorCategory::System,
                                           CommonErrorCode::ParseFailed,
                                           std::format("0x9122_{} returned empty openkey", svc)));
        }
        const bool isHexText = std::ranges::all_of(*sigBytes, [](const std::uint8_t b) {
            return (b >= '0' && b <= '9') || (b >= 'a' && b <= 'f') || (b >= 'A' && b <= 'F');
        });
        if (isHexText) {
            std::string out;
            out.reserve(sigBytes->size());
            for (const std::uint8_t b: *sigBytes) {
                out.push_back(static_cast<char>(b >= 'A' && b <= 'F' ? b - 'A' + 'a' : b));
            }
            co_return out;
        }
        co_return BytesToHex(*sigBytes);
    }

    auto rsp = co_await CallOidb(0x102a, 3u, {});
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    const auto sigBytes = ProtoReader::findBytes(*rsp, 1u);
    if (!sigBytes || sigBytes->empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "0x102a_3 returned empty sig"));
    }
    co_return BytesToHex(*sigBytes);
}

auto QueryVasProfileByUins0xfe1_2(std::vector<std::int64_t> uins)
        -> Async::Future<std::vector<CloverNT::Nt::UserVasInfo>> {
    std::erase_if(uins, [](const std::int64_t u) { return u <= 0; });
    if (uins.empty()) {
        co_return std::vector<CloverNT::Nt::UserVasInfo>{};
    }
    auto rsp = co_await CallOidb(0xfe1u, 2u, EncodeVasProfile0xfe1ByUinReq(uins));
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    auto list = DecodeVasProfile0xfe1Rsp(*rsp);
    for (auto& item: list) {
        if (!item.uid.empty() && item.uin > 0) {
            NtStore::instance().recordUidUin(item.uid, item.uin);
        }
    }
    co_return list;
}

auto QueryVasProfileByUids0xfe1_8(std::vector<std::string> uids)
        -> Async::Future<std::vector<CloverNT::Nt::UserVasInfo>> {
    std::erase_if(uids, [](const std::string& u) { return u.empty(); });
    if (uids.empty()) {
        co_return std::vector<CloverNT::Nt::UserVasInfo>{};
    }
    auto rsp = co_await CallOidb(0xfe1u, 8u, EncodeVasProfile0xfe1ByUidReq(uids));
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    auto list = DecodeVasProfile0xfe1Rsp(*rsp);
    for (auto& item: list) {
        if (!item.uid.empty() && item.uin > 0) {
            NtStore::instance().recordUidUin(item.uid, item.uin);
        }
    }
    co_return list;
}

auto QueryVipUserDataSso(std::vector<std::int64_t> uins) -> Async::Future<std::vector<CloverNT::Nt::VasVipUserData>> {
    std::erase_if(uins, [](const std::int64_t u) { return u <= 0; });
    if (uins.empty()) {
        co_return std::vector<CloverNT::Nt::VasVipUserData>{};
    }
    auto rsp = co_await SendRawSso("trpc.qqva.vipdata.Vipdata.SsoGetUserData", EncodeVipDataSsoGetUserDataReq(uins));
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    co_return DecodeVipDataSsoGetUserDataRsp(*rsp);
}

auto QueryScUpdateMaterialUrls(std::vector<CloverNT::Nt::VasMaterialQueryItem> items)
        -> Async::Future<std::vector<CloverNT::Nt::VasMaterialUrlInfo>> {
    std::erase_if(items, [](const CloverNT::Nt::VasMaterialQueryItem& it) { return it.scid.empty(); });
    if (items.empty()) {
        co_return std::vector<CloverNT::Nt::VasMaterialUrlInfo>{};
    }
    const auto self = NtStore::instance().getSelfAccount();
    auto       rsp  = co_await SendRawSso("scupdate.handle", EncodeScUpdateUrlQueryReq(items, self.uin, 0u));
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    auto       decoded              = DecodeScUpdateUrlQueryRsp(*rsp);
    const bool needsCompressedRetry = std::ranges::any_of(
            decoded, [](const CloverNT::Nt::VasMaterialUrlInfo& u) { return u.code == 0 && u.url.empty(); });
    if (needsCompressedRetry) {
        if (auto rspComp = co_await SendRawSso("scupdate.handle", EncodeScUpdateUrlQueryReq(items, self.uin, 1u));
            rspComp) {
            for (auto& retryItem: DecodeScUpdateUrlQueryRsp(*rspComp)) {
                if (retryItem.url.empty()) {
                    continue;
                }
                for (auto& origItem: decoded) {
                    if (origItem.scid == retryItem.scid && origItem.url.empty()) {
                        origItem = std::move(retryItem);
                        break;
                    }
                }
            }
        }
    }
    co_return decoded;
}

auto QueryZplanAvatarInfos0x114b_0(std::vector<std::string> uids)
        -> Async::Future<std::vector<CloverNT::Nt::ZplanAvatarInfo>> {
    std::erase_if(uids, [](const std::string& u) { return u.empty(); });
    if (uids.empty()) {
        co_return std::vector<CloverNT::Nt::ZplanAvatarInfo>{};
    }
    auto rsp = co_await CallOidb(0x114bu, 0u, EncodeZplanAvatar0x114b_0Req(uids));
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    auto list = DecodeZplanAvatar0x114b_0Rsp(*rsp);
    for (auto& item: list) {
        if (!item.uid.empty()) {
            item.uin = NtStore::instance().getUin(item.uid);
        }
    }
    co_return list;
}

auto QueryProfileLikeResources0xd14_1(std::vector<std::string> scids)
        -> Async::Future<std::vector<CloverNT::Nt::ProfileLikeResourceInfo>> {
    std::erase_if(scids, [](const std::string& s) { return s.empty(); });
    if (scids.empty()) {
        co_return std::vector<CloverNT::Nt::ProfileLikeResourceInfo>{};
    }
    const auto self = NtStore::instance().getSelfAccount();
    auto       rsp  = co_await CallOidb(0xd14u, 1u, EncodeProfileLikeResource0xd14_1Req(scids, self.uin));
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    co_return DecodeProfileLikeResource0xd14_1Rsp(*rsp);
}

auto QueryVasGroupQuotas0x96a7_1() -> Async::Future<CloverNT::Nt::GroupUpgradeQuotaInfo> {
    auto rsp = co_await CallOidb(0x96a7u, 1u, {});
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    co_return DecodeVasGroupQuotas0x96a7_1Rsp(*rsp);
}

auto QueryGroupSkinInfo0x88d_0(const std::int64_t groupId) -> Async::Future<CloverNT::Nt::GroupSkinInfo> {
    if (groupId <= 0) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "groupId must be positive"));
    }
    auto rsp = co_await CallOidb(0x88du, 0u, EncodeGroupSkinInfo0x88d_0Req(groupId));
    if (!rsp) {
        co_return Unexpected(rsp.error());
    }
    co_return DecodeGroupSkinInfo0x88d_0Rsp(*rsp, groupId);
}

} // namespace CloverNT::Core::Nt::Protocol
