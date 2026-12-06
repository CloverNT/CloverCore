#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/MessageCodec.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/O3Controller.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] constexpr bool isTempChatType(const std::int32_t chatType) noexcept {
        return chatType >= 99 && chatType <= 117;
    }

    [[nodiscard]] auto sanitizePeerForContact(Nt::Peer peer) -> Nt::Peer {
        if (peer.chatType != 4) {
            peer.guildId.clear();
        }
        return peer;
    }

    [[nodiscard]] auto makeV8ChatInfo(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const Nt::Peer& peer)
            -> v8::Local<v8::Object> {
        const auto obj = v8::Object::New(isolate);
        setPropInt(ctx, obj, "chatType", peer.chatType);
        setPropStr(ctx, obj, "peerUid", peer.peerUid);
        return obj;
    }

    [[nodiscard]] bool isPositiveNumericId(const std::string_view s, std::int64_t* outVal = nullptr) noexcept {
        if (s.empty()) {
            return false;
        }
        std::int64_t parsed  = 0;
        const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
        if (ec != std::errc{} || ptr != s.data() + s.size() || parsed <= 0) {
            return false;
        }
        if (outVal != nullptr) {
            *outVal = parsed;
        }
        return true;
    }

    [[nodiscard]] auto resolveRawMsgId(const Nt::Peer& peer, const std::string_view idOrShort) -> std::string {
        if (idOrShort.empty() || idOrShort == "0") {
            return std::string{idOrShort};
        }
        if (const auto byPeer = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, idOrShort)) {
            return byPeer->msgId;
        }
        if (const auto byRaw = NtStore::instance().lookupMessageByRawMsgId(idOrShort)) {
            return byRaw->msgId;
        }
        std::int64_t maybeShort = 0;
        if (isPositiveNumericId(idOrShort, &maybeShort) && maybeShort <= INT32_MAX) {
            if (const auto byId = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(maybeShort))) {
                return byId->msgId;
            }
        }
        return std::string{idOrShort};
    }

    [[nodiscard]] auto extractForwardResIdFromArk(const std::string_view arkJson) -> std::string {
        if (arkJson.empty()) {
            return {};
        }
        const auto parsed = nlohmann::json::parse(arkJson, nullptr, false);
        if (parsed.is_object() && parsed.contains("meta") && parsed["meta"].is_object() &&
            parsed["meta"].contains("detail") && parsed["meta"]["detail"].is_object()) {
            return parsed["meta"]["detail"].value("resid", std::string{});
        }
        return {};
    }

    [[nodiscard]] auto extractForwardResIdFromRecord(const Nt::MessageRecord& rec) -> std::string {
        for (const auto& s: rec.segments) {
            if (s.type == "forward" && s.id && !s.id->empty()) {
                return *s.id;
            }
        }
        return {};
    }

    [[nodiscard]] auto extractForwardResIdFromV8Packet(v8::Isolate*                 isolate,
                                                       const v8::Local<v8::Context> ctx,
                                                       const v8::Local<v8::Array>   pkt) -> std::string {
        for (std::uint32_t i = 0; i < pkt->Length(); ++i) {
            v8::Local<v8::Value> elVal;
            if (!pkt->Get(ctx, i).ToLocal(&elVal) || !elVal->IsObject()) {
                continue;
            }
            const auto elObj  = elVal.As<v8::Object>();
            const int  elType = toInt32(ctx, getProp(ctx, elObj, "elementType"));
            if (elType == 16) {
                if (const auto mf = getProp(ctx, elObj, "multiForwardMsgElement"); mf->IsObject()) {
                    if (auto r = toUtf8(isolate, getProp(ctx, mf.As<v8::Object>(), "resId")); !r.empty()) {
                        return r;
                    }
                }
            } else if (elType == 10) {
                if (const auto ark = getProp(ctx, elObj, "arkElement"); ark->IsObject()) {
                    if (auto r = extractForwardResIdFromArk(
                                toUtf8(isolate, getProp(ctx, ark.As<v8::Object>(), "bytesData")));
                        !r.empty()) {
                        return r;
                    }
                }
            }
        }
        return {};
    }

    [[nodiscard]] auto generateMsgId(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const v8::Local<v8::Object>  msgSvc,
                                     const std::int32_t           chatType) -> Expected<std::string> {
        std::int64_t serverMs = 0;
        if (const auto msfSvc = resolveKernelService(isolate, ctx, "MSFService"); !msfSvc.IsEmpty()) {
            if (const auto stRes = callMethod(ctx, msfSvc, "getServerTime"); stRes && !stRes->IsEmpty()) {
                serverMs = toInt64(ctx, *stRes, 0);
            }
        }
        if (serverMs <= 0) {
            serverMs = nowEpochMillis();
        }
        v8::Local<v8::Value> args[2] = {
                v8::Integer::New(isolate, chatType),
                v8Str(isolate, std::to_string(serverMs)),
        };
        const auto res = callMethod(ctx, msgSvc, "generateMsgUniqueId", args);
        if (!res) {
            return unexpected(res.error());
        }
        if ((*res)->IsString()) {
            if (auto id = toUtf8(isolate, *res); !id.empty() && id != "0") {
                return id;
            }
        }
        return unexpected(makeError(ErrorCategory::General,
                                    CommonErrorCode::OperationFailed,
                                    "MsgService.generateMsgUniqueId returned empty or invalid msgId"));
    }

    [[nodiscard]] auto extractMessageRecordList(v8::Isolate*                 isolate,
                                                const v8::Local<v8::Context> ctx,
                                                const v8::Local<v8::Value>   val) -> std::vector<Nt::MessageRecord> {
        std::vector<Nt::MessageRecord> out;
        if (val.IsEmpty() || !val->IsObject()) {
            return out;
        }
        if (const auto listVal = getProp(ctx, val.As<v8::Object>(), "msgList"); listVal->IsArray()) {
            const auto arr = listVal.As<v8::Array>();
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                    out.push_back(Codec::hydrateMessageRecord(isolate, ctx, elem.As<v8::Object>()));
                }
            }
        }
        return out;
    }

    [[nodiscard]] auto flattenCompiledPackets(v8::Isolate*                             isolate,
                                              const v8::Local<v8::Context>             ctx,
                                              const std::vector<v8::Local<v8::Array>>& pkts) -> v8::Local<v8::Array> {
        std::uint32_t total = 0;
        for (const auto& arr: pkts) {
            total += arr->Length();
        }
        const auto    flat   = v8::Array::New(isolate, static_cast<int>(total));
        std::uint32_t outIdx = 0;
        for (const auto& arr: pkts) {
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem)) {
                    (void) flat->Set(ctx, outIdx++, elem);
                }
            }
        }
        return flat;
    }

    [[nodiscard]] auto isDirectMediaInput(const std::string_view src) noexcept -> bool {
        if (src.empty() || src.starts_with("http://") || src.starts_with("https://") || src.starts_with("base64://") ||
            src.starts_with("data:") || src.starts_with("file://")) {
            return true;
        }
        std::error_code ec;
        return std::filesystem::exists(utf8ToPath(src), ec);
    }

    [[nodiscard]] constexpr auto mapElementTypeToMsgType(const int elementType) noexcept -> int {
        switch (elementType) {
        case 3:
            return 3; // kFile
        case 8:
            return 5; // kGrayTips
        case 4:
            return 6; // kPtt
        case 5:
            return 7; // kVideo
        case 16:
            return 8; // kMultiMsgForward
        case 7:
            return 9; // kReply
        case 10:
            return 11; // kArkStruct
        case 13:
            return 12; // kStructLongMsg
        case 11:
            return 17; // kMarketFace
        case 14:
            return 31; // kMarkdown
        default:
            return 2; // kMix (text / pic / face)
        }
    }

    [[nodiscard]] auto classifyEmojiType(const std::string_view emojiId) -> Expected<int> {
        std::int64_t parsed  = 0;
        const auto [ptr, ec] = std::from_chars(emojiId.data(), emojiId.data() + emojiId.size(), parsed);
        if (ec != std::errc{} || ptr != emojiId.data() + emojiId.size() || parsed < 0) {
            return unexpected(makeError(ErrorCategory::Plugin,
                                        CommonErrorCode::InvalidArgument,
                                        "Invalid numeric emojiId: " + std::string{emojiId}));
        }
        return parsed > 999 ? 2 : 1; // 1 = SysEmoji, 2 = Unicode codepoint
    }

    struct ExistingTempChatMeta {
        std::string               groupCode;
        std::string               fromNick;
        std::vector<std::uint8_t> sig;
        bool                      exists{false};
    };

    [[nodiscard]] auto queryExistingTempChatMeta(const std::int32_t chatType, const std::string& peerUid)
            -> Async::Future<ExistingTempChatMeta> {
        auto res = co_await callKernel<ExistingTempChatMeta>(
                "MsgService",
                "getTempChatInfo",
                [chatType, peerUid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Integer::New(iso, chatType));
                    args.emplace_back(v8Str(iso, peerUid));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    ExistingTempChatMeta meta{};
                    if (v->IsObject()) {
                        if (const auto infoVal = getProp(c, v.As<v8::Object>(), "tmpChatInfo"); infoVal->IsObject()) {
                            const auto infoObj = infoVal.As<v8::Object>();
                            meta.groupCode     = toUtf8(iso, getProp(c, infoObj, "groupCode"));
                            meta.fromNick      = toUtf8(iso, getProp(c, infoObj, "fromNick"));
                            meta.sig           = extractV8Bytes(getProp(c, infoObj, "sig"));
                            meta.exists        = !meta.groupCode.empty() || !meta.sig.empty() || !meta.fromNick.empty();
                        }
                    }
                    return meta;
                });
        if (!res) {
            co_return ExistingTempChatMeta{};
        }
        co_return std::move(*res);
    }

    struct AnchorOrderParam {
        std::string msgId{"0"};
        std::string msgTime{"0"};
        std::string msgSeq{"0"};
    };

    [[nodiscard]] auto resolveAnchorOrderParam(NtEngineServiceBackend& backend,
                                               const Nt::Peer&         peer,
                                               const std::string_view  anchorMsgId) -> Async::Future<AnchorOrderParam> {
        if (anchorMsgId.empty() || anchorMsgId == "0") {
            co_return AnchorOrderParam{};
        }
        const auto rawId = resolveRawMsgId(peer, anchorMsgId);
        if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, rawId);
            stored && stored->timestamp > 0) {
            co_return AnchorOrderParam{
                    .msgId   = stored->msgId,
                    .msgTime = std::to_string(stored->timestamp),
                    .msgSeq  = std::to_string(stored->msgSeq),
            };
        }
        if (auto fetched = co_await backend.getMessage(peer, rawId); fetched && *fetched) {
            co_return AnchorOrderParam{
                    .msgId   = (*fetched)->msgId,
                    .msgTime = std::to_string((*fetched)->timestamp),
                    .msgSeq  = std::to_string((*fetched)->msgSeq),
            };
        }
        co_return unexpected(makeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       "Anchor message not found: " + std::string{anchorMsgId}));
    }

    [[nodiscard]] auto checkDetailErrMap(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const v8::Local<v8::Value>   val,
                                         const std::string_view       opName) -> Expected<void> {
        if (!val->IsObject()) {
            return {};
        }
        const auto detailMap = getProp(ctx, val.As<v8::Object>(), "detailErr");
        if (detailMap.IsEmpty()) {
            return {};
        }
        std::optional<Error> firstErr;
        forEachV8MapOrObject(
                isolate, ctx, detailMap, [&](const std::string& msgId, const v8::Local<v8::Value> codeVal) {
                    if (firstErr) {
                        return;
                    }
                    if (const auto code = toInt64(ctx, codeVal, 0); code != 0) {
                        firstErr = makeError(ErrorCategory::General,
                                             CommonErrorCode::OperationFailed,
                                             std::format("{} failed on msgId={} (detailErr={})", opName, msgId, code));
                    }
                });
        if (firstErr) {
            return unexpected(*firstErr);
        }
        return {};
    }

} // namespace

auto NtEngineServiceBackend::prepareTempChat(const std::int64_t groupId,
                                             const std::int64_t userUin,
                                             std::string        peerNickname) -> Async::Future<void> {
    if (userUin <= 0) {
        throw std::runtime_error("Invalid userUin for prepareTempChat");
    }
    std::string peerUid;
    if (auto resolved = co_await resolveUid(userUin); resolved && !resolved->empty()) {
        peerUid = std::move(*resolved);
    }
    if (peerUid.empty() && groupId > 0) {
        if (auto mem = co_await getGroupMemberInfo(groupId, userUin, true); mem && *mem && !(*mem)->uid.empty()) {
            peerUid = std::move((*mem)->uid);
            if (peerNickname.empty()) {
                peerNickname = !(*mem)->card.empty() ? (*mem)->card : (*mem)->nickname;
            }
        }
    }
    if (peerUid.empty()) {
        throw std::runtime_error("failed to resolve peerUid for prepareTempChat");
    }

    const std::int32_t chatType =
            groupId > 0 ? static_cast<std::int32_t>(Nt::ChatType::Temp) : 101 /* kChatTypeTempVerify */;
    auto existing = (co_await queryExistingTempChatMeta(chatType, peerUid)).value_or(ExistingTempChatMeta{});
    if (peerNickname.empty()) {
        peerNickname = existing.fromNick;
    }
    std::string fromGroupCode = groupId > 0 ? std::to_string(groupId) : existing.groupCode;

    auto self = NtStore::instance().getSelfAccount();
    if (self.uid.empty()) {
        if (auto selfRes = co_await getSelfInfo(); selfRes) {
            self = *selfRes;
        }
    }

    if (auto r = co_await callKernelVoid("MsgService",
                                         "prepareTempChat",
                                         [chatType,
                                          peerUid       = std::move(peerUid),
                                          fromGroupCode = std::move(fromGroupCode),
                                          nick          = std::move(peerNickname),
                                          sig           = std::move(existing.sig),
                                          selfUid = std::move(self.uid)](v8::Isolate*                       iso,
                                                                         const v8::Local<v8::Context>       ctx,
                                                                         std::vector<v8::Local<v8::Value>>& args) {
                                             const auto preInfo = v8::Object::New(iso);
                                             setPropInt(ctx, preInfo, "chatType", chatType);
                                             setPropStr(ctx, preInfo, "peerUid", peerUid);
                                             setPropStr(ctx, preInfo, "fromGroupCode", fromGroupCode);
                                             setProp(ctx, preInfo, "sig", makeV8Uint8Array(iso, sig));
                                             setPropStr(ctx, preInfo, "peerNickname", nick);
                                             setPropStr(ctx, preInfo, "selfUid", selfUid);
                                             setPropStr(ctx, preInfo, "selfPhone", "");
                                             args.emplace_back(preInfo);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::sendMessage(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
        -> Async::Future<Nt::SendMessageResult> {
    if (segments.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "cannot send empty message"));
    }

    if (isTempChatType(peer.chatType) && !peer.peerUid.empty()) {
        std::int64_t fromGroupId = 0;
        if (!peer.guildId.empty()) {
            (void) isPositiveNumericId(peer.guildId, &fromGroupId);
        }
        peer.guildId.clear();

        auto existing =
                (co_await queryExistingTempChatMeta(peer.chatType, peer.peerUid)).value_or(ExistingTempChatMeta{});
        std::string fromGroupCode = fromGroupId > 0 ? std::to_string(fromGroupId) : existing.groupCode;
        if (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp) && fromGroupCode.empty()) {
            peer.chatType = 101; // kChatTypeTempVerify when no group context exists
        }
        if (!existing.exists || (fromGroupId > 0 && existing.groupCode != fromGroupCode)) {
            auto self = NtStore::instance().getSelfAccount();
            if (self.uid.empty()) {
                if (auto selfRes = co_await getSelfInfo(); selfRes) {
                    self = *selfRes;
                }
            }
            if (auto prep = co_await callKernelVoid(
                        "MsgService",
                        "prepareTempChat",
                        [chatType      = peer.chatType,
                         peerUid       = peer.peerUid,
                         fromGroupCode = std::move(fromGroupCode),
                         nick          = std::move(existing.fromNick),
                         sig           = std::move(existing.sig),
                         selfUid       = std::move(self.uid)](v8::Isolate*                       iso,
                                                        const v8::Local<v8::Context>       ctx,
                                                        std::vector<v8::Local<v8::Value>>& args) {
                            const auto preInfo = v8::Object::New(iso);
                            setPropInt(ctx, preInfo, "chatType", chatType);
                            setPropStr(ctx, preInfo, "peerUid", peerUid);
                            setPropStr(ctx, preInfo, "fromGroupCode", fromGroupCode);
                            setProp(ctx, preInfo, "sig", makeV8Uint8Array(iso, sig));
                            setPropStr(ctx, preInfo, "peerNickname", nick);
                            setPropStr(ctx, preInfo, "selfUid", selfUid);
                            setPropStr(ctx, preInfo, "selfPhone", "");
                            args.emplace_back(preInfo);
                        });
                !prep) {
                co_return unexpected(prep.error());
            }
        }
    } else {
        peer = sanitizePeerForContact(std::move(peer));
    }

    if (segments.size() == 1 && segments[0].type == "forward" && segments[0].extra) {
        if (const auto it = segments[0].extra->find("nodesJson");
            it != segments[0].extra->end() && !it->second.empty()) {
            auto        nodes = Nt::decodeForwardNodesJson(it->second);
            std::string source;
            if (const auto sIt = segments[0].extra->find("source"); sIt != segments[0].extra->end()) {
                source = sIt->second;
            }
            co_return co_await sendForwardNodes(std::move(peer),
                                                std::move(nodes),
                                                segments[0].text.value_or(""),
                                                segments[0].summary.value_or(""),
                                                std::move(source));
        }
    }

    // Native multiForwardMsgWithComment when segments = 1 forward(nodesJson) + comment segments
    {
        std::size_t forwardCount = 0;
        std::size_t forwardIdx   = 0;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].type == "forward") {
                ++forwardCount;
                forwardIdx = i;
            }
        }
        if (segments.size() > 1 && forwardCount == 1 && segments[forwardIdx].extra) {
            const auto& fwdSeg = segments[forwardIdx];
            if (const auto it = fwdSeg.extra->find("nodesJson"); it != fwdSeg.extra->end() && !it->second.empty() &&
                                                                 fwdSeg.text.value_or("").empty() &&
                                                                 fwdSeg.summary.value_or("").empty()) {
                auto                                             nodes     = Nt::decodeForwardNodesJson(it->second);
                bool                                             allNative = !nodes.empty();
                std::optional<Nt::Peer>                          srcPeer;
                std::vector<std::pair<std::string, std::string>> nativeItems;
                std::map<std::string, std::string>               mdMap;

                for (const auto& nd: nodes) {
                    std::string resolvedId = nd.msgId;
                    Nt::Peer    ndPeer     = peer;
                    if (nd.messageId != 0) {
                        if (const auto st = NtStore::instance().lookupMessageById(nd.messageId)) {
                            resolvedId = st->msgId;
                            ndPeer     = Nt::Peer{.chatType = st->chatType, .peerUid = st->peerUid};
                        }
                    } else if (!nd.msgId.empty()) {
                        if (const auto st = NtStore::instance().lookupMessageByRawMsgId(nd.msgId)) {
                            resolvedId = st->msgId;
                            ndPeer     = Nt::Peer{.chatType = st->chatType, .peerUid = st->peerUid};
                        }
                    }
                    if (resolvedId.empty()) {
                        allNative = false;
                        break;
                    }
                    if (!srcPeer) {
                        srcPeer = ndPeer;
                    } else if (srcPeer->chatType != ndPeer.chatType || srcPeer->peerUid != ndPeer.peerUid) {
                        allNative = false;
                        break;
                    }
                    std::string showName = nd.senderName;
                    if (auto fetched = co_await getMessage(ndPeer, resolvedId); fetched && *fetched) {
                        if (showName.empty()) {
                            showName =
                                    !(*fetched)->senderCard.empty() ? (*fetched)->senderCard : (*fetched)->senderName;
                        }
                        for (const auto& s: (*fetched)->segments) {
                            if (s.type == "markdown" && s.text && !s.text->empty()) {
                                mdMap[resolvedId] += *s.text;
                            }
                        }
                    }
                    nativeItems.emplace_back(std::move(resolvedId), std::move(showName));
                }

                if (allNative && srcPeer && nativeItems.size() == nodes.size()) {
                    std::vector<Nt::MessageSegment> commentSegs;
                    commentSegs.reserve(segments.size() - 1);
                    for (std::size_t i = 0; i < segments.size(); ++i) {
                        if (i != forwardIdx) {
                            commentSegs.push_back(segments[i]);
                        }
                    }
                    for (auto& cSeg: commentSegs) {
                        if (cSeg.type == "at" && cSeg.uin && *cSeg.uin > 0 && (!cSeg.uid || cSeg.uid->empty())) {
                            if (auto u = co_await resolveUid(*cSeg.uin); u && !u->empty()) {
                                cSeg.uid = std::move(*u);
                            }
                        } else if (cSeg.type == "image" || cSeg.type == "record" || cSeg.type == "video" ||
                                   cSeg.type == "file") {
                            const auto src = cSeg.file.value_or(cSeg.url.value_or(""));
                            if (!src.empty() && !isDirectMediaInput(src)) {
                                auto dl = co_await downloadMediaByToken(src, "");
                                if (!dl || dl->path.empty()) {
                                    co_return unexpected(dl ? makeError(ErrorCategory::General,
                                                                        CommonErrorCode::OperationFailed,
                                                                        "downloadMediaByToken returned empty path")
                                                            : dl.error());
                                }
                                cSeg.file = dl->path;
                            }
                        }
                    }
                    if (!mdMap.empty()) {
                        if (auto prep = co_await callKernelVoid(
                                    "MsgService",
                                    "prepareForward",
                                    [mdMap = std::move(mdMap)](v8::Isolate*                       iso,
                                                               const v8::Local<v8::Context>       ctx,
                                                               std::vector<v8::Local<v8::Value>>& args) {
                                        const auto m = v8::Map::New(iso);
                                        for (const auto& [mId, txt]: mdMap) {
                                            (void) m->Set(ctx, v8Str(iso, mId), v8Str(iso, txt));
                                        }
                                        const auto info = v8::Object::New(iso);
                                        setProp(ctx, info, "markdownToText", m);
                                        setPropInt(ctx, info, "markdownForwardCount", 1);
                                        args.emplace_back(info);
                                    });
                            !prep) {
                            co_return unexpected(prep.error());
                        }
                    }
                    co_return co_await NtSessionBridge::instance().runAsync<Nt::SendMessageResult>(
                            [src         = sanitizePeerForContact(*srcPeer),
                             dst         = peer,
                             items       = std::move(nativeItems),
                             commentSegs = std::move(commentSegs)](v8::Isolate*                                 iso,
                                                                   const v8::Local<v8::Context>                 ctx,
                                                                   const Async::Promise<Nt::SendMessageResult>& p) {
                                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                                if (msgSvc.IsEmpty()) {
                                    p.reject(makeError(ErrorCategory::Plugin,
                                                       CommonErrorCode::InvalidState,
                                                       "MsgService unavailable"));
                                    return;
                                }
                                auto pkts = Codec::compileOutboundPackets(iso, ctx, dst, commentSegs);
                                if (!pkts) {
                                    p.reject(pkts.error());
                                    return;
                                }
                                const auto commentElems = flattenCompiledPackets(iso, ctx, *pkts);
                                const auto infoArr      = v8::Array::New(iso, static_cast<int>(items.size()));
                                for (std::uint32_t i = 0; i < items.size(); ++i) {
                                    const auto itemObj = v8::Object::New(iso);
                                    setPropStr(ctx, itemObj, "msgId", items[i].first);
                                    if (!items[i].second.empty()) {
                                        setPropStr(ctx, itemObj, "senderShowName", items[i].second);
                                    }
                                    (void) infoArr->Set(ctx, i, itemObj);
                                }
                                auto waitFut = NtEventRouter::instance().awaitAddedSendMsg(
                                        iso, ctx, dst.chatType, dst.peerUid, 10000);
                                O3Controller::instance().beforeSelectorOrForward(iso, ctx);
                                v8::Local<v8::Value> args[5] = {
                                        infoArr,
                                        makeV8Peer(iso, ctx, src),
                                        makeV8Peer(iso, ctx, dst),
                                        commentElems,
                                        v8::Map::New(iso),
                                };
                                const auto res = callMethod(ctx, msgSvc, "multiForwardMsgWithComment", args);
                                if (!res) {
                                    O3Controller::instance().afterSelectorOrForward(iso, ctx);
                                    NtEventRouter::instance().cancelAddedSendMsg(
                                            dst.chatType, dst.peerUid, res.error());
                                    p.reject(res.error());
                                    return;
                                }
                                attachV8PromiseContinuation(
                                        iso,
                                        ctx,
                                        *res,
                                        [iso, dst, waitFut = std::move(waitFut), p](
                                                const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                            O3Controller::instance().afterSelectorOrForward(iso, c);
                                            if (auto ok = checkNtCallResult(iso, c, v, "multiForwardMsgWithComment");
                                                !ok) {
                                                NtEventRouter::instance().cancelAddedSendMsg(
                                                        dst.chatType, dst.peerUid, ok.error());
                                                p.reject(ok.error());
                                                return;
                                            }
                                            waitFut.then([dst, p](Expected<Nt::MessageRecord> evRes) mutable {
                                                if (evRes) {
                                                    auto fwdId = extractForwardResIdFromRecord(*evRes);
                                                    if (!fwdId.empty()) {
                                                        NtStore::instance().recordForwardResId(fwdId, evRes->messageId);
                                                    }
                                                    p.resolve(Nt::SendMessageResult{
                                                            .messageId    = evRes->messageId,
                                                            .msgId        = evRes->msgId,
                                                            .msgSeq       = evRes->msgSeq,
                                                            .timestamp    = evRes->timestamp > 0 ? evRes->timestamp
                                                                                                 : nowUnixSeconds(),
                                                            .chatType     = dst.chatType,
                                                            .peerUid      = dst.peerUid,
                                                            .forwardResId = std::move(fwdId),
                                                    });
                                                } else {
                                                    p.reject(evRes.error());
                                                }
                                            });
                                        },
                                        [iso, dst, p](const std::string& errStr) mutable {
                                            if (const auto c = iso->GetCurrentContext(); !c.IsEmpty()) {
                                                O3Controller::instance().afterSelectorOrForward(iso, c);
                                            }
                                            const auto err = makeError(
                                                    ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                                            NtEventRouter::instance().cancelAddedSendMsg(
                                                    dst.chatType, dst.peerUid, err);
                                            p.reject(err);
                                        });
                            });
                }
            }
        }
    }

    std::string fallbackForwardResId;
    for (auto& seg: segments) {
        if (seg.type == "at" && seg.uin && *seg.uin > 0 && (!seg.uid || seg.uid->empty())) {
            if (auto resolvedUid = co_await resolveUid(*seg.uin); resolvedUid && !resolvedUid->empty()) {
                seg.uid = std::move(*resolvedUid);
            }
        } else if (seg.type == "reply" && ((seg.id && !seg.id->empty()) || seg.size.value_or(0) > 0) &&
                   (!seg.uid || seg.uid->empty() || seg.size.value_or(0) <= 0 || !seg.text || seg.text->empty())) {
            std::optional<Nt::MessageRecord> refRec;
            if (seg.id && !seg.id->empty()) {
                std::int64_t parsed = 0;
                if (isPositiveNumericId(*seg.id, &parsed) && parsed <= INT32_MAX) {
                    if (auto byId = co_await getMessageById(static_cast<std::int32_t>(parsed)); byId && *byId) {
                        refRec = std::move(*byId);
                    }
                }
                if (!refRec) {
                    if (auto byPeer = co_await getMessage(peer, *seg.id); byPeer && *byPeer) {
                        refRec = std::move(*byPeer);
                    }
                }
            }
            if (!refRec && seg.size.value_or(0) > 0) {
                if (auto bySeq = co_await getSingleMessageBySeq(peer, *seg.size); bySeq && *bySeq) {
                    refRec = std::move(*bySeq);
                }
            }
            if (refRec) {
                if (seg.size.value_or(0) <= 0 && refRec->msgSeq > 0) {
                    seg.size = refRec->msgSeq;
                }
                if (!seg.uin || *seg.uin <= 0) {
                    seg.uin = refRec->senderUin;
                }
                if (!seg.uid || seg.uid->empty()) {
                    seg.uid = refRec->senderUid;
                }
                if (!seg.text || seg.text->empty()) {
                    seg.text = refRec->rawText;
                }
                if (!seg.extra) {
                    seg.extra = std::map<std::string, std::string>{};
                }
                (*seg.extra)["msgId"] = refRec->msgId;
            }
        } else if (seg.type == "contact") {
            std::string contactType = "qq";
            if (seg.extra) {
                if (const auto it = seg.extra->find("contactType"); it != seg.extra->end()) {
                    contactType = it->second;
                }
            }
            const auto idNum = seg.uin.value_or(0);
            if (idNum <= 0) {
                co_return unexpected(makeError(ErrorCategory::Plugin,
                                               CommonErrorCode::InvalidArgument,
                                               "contact segment requires positive target uin/groupId"));
            }
            auto arkRes = contactType == "group" ? co_await getGroupShareCardArkJson(idNum)
                                                 : co_await getFriendShareCardArkJson(idNum);
            if (!arkRes) {
                co_return unexpected(arkRes.error());
            }
            if (arkRes->empty()) {
                co_return unexpected(makeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "Kernel returned empty share card Ark JSON"));
            }
            seg.type = "json";
            seg.text = std::move(*arkRes);
        } else if (seg.type == "image" || seg.type == "record" || seg.type == "video" || seg.type == "file") {
            const auto src = seg.file.value_or(seg.url.value_or(""));
            if (!src.empty() && !isDirectMediaInput(src)) {
                auto dl = co_await downloadMediaByToken(src, "");
                if (!dl) {
                    co_return unexpected(dl.error());
                }
                if (dl->path.empty()) {
                    co_return unexpected(makeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "downloadMediaByToken returned empty local path"));
                }
                seg.file = dl->path;
            }
        } else if (seg.type == "forward") {
            if (seg.id && !seg.id->empty()) {
                fallbackForwardResId = *seg.id;
            }
            if (seg.extra) {
                if (const auto it = seg.extra->find("nodesJson"); it != seg.extra->end() && !it->second.empty()) {
                    auto        nodes = Nt::decodeForwardNodesJson(it->second);
                    std::string source;
                    if (const auto sIt = seg.extra->find("source"); sIt != seg.extra->end()) {
                        source = sIt->second;
                    }
                    auto arkRes = co_await PacketFallback::uploadAndBuildMultiForwardArk(
                            peer, std::move(nodes), seg.text.value_or(""), seg.summary.value_or(""), std::move(source));
                    if (!arkRes) {
                        co_return unexpected(arkRes.error());
                    }
                    fallbackForwardResId = arkRes->resId;
                    seg.text             = std::move(arkRes->arkJson);
                }
            }
        } else if (seg.type == "json" && seg.text) {
            if (auto r = extractForwardResIdFromArk(*seg.text); !r.empty()) {
                fallbackForwardResId = std::move(r);
            }
        }
    }

    co_return co_await NtSessionBridge::instance().runAsync<Nt::SendMessageResult>(
            [peer                 = std::move(peer),
             segments             = std::move(segments),
             fallbackForwardResId = std::move(fallbackForwardResId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, Async::Promise<Nt::SendMessageResult> p) {
                if (const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                    msgSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }

                auto packets = Codec::compileOutboundPackets(iso, ctx, peer, segments);
                if (!packets) {
                    p.reject(packets.error());
                    return;
                }
                if (packets->empty()) {
                    p.reject(makeError(ErrorCategory::General,
                                       CommonErrorCode::InvalidArgument,
                                       "message compiled to 0 elements"));
                    return;
                }

                O3Controller::instance().beforeSendMessage(iso, ctx, peer.chatType, peer.peerUid);

                const auto v8Peer  = makeV8Peer(iso, ctx, peer);
                const auto attrMap = v8::Map::New(iso);

                auto idxPtr         = std::make_shared<std::size_t>(0);
                auto globalPkts     = std::make_shared<std::vector<v8::Global<v8::Array>>>();
                auto packetFwdResId = std::make_shared<std::vector<std::string>>();
                globalPkts->reserve(packets->size());
                packetFwdResId->reserve(packets->size());
                for (const auto& arr: *packets) {
                    auto pktResId = extractForwardResIdFromV8Packet(iso, ctx, arr);
                    if (pktResId.empty() && packets->size() == 1) {
                        pktResId = fallbackForwardResId;
                    }
                    packetFwdResId->push_back(std::move(pktResId));
                    globalPkts->emplace_back(iso, arr);
                }
                auto v8PeerGlobal  = std::make_shared<v8::Global<v8::Object>>(iso, v8Peer);
                auto attrMapGlobal = std::make_shared<v8::Global<v8::Map>>(iso, attrMap);

                auto sendNext         = std::make_shared<std::function<void()>>();
                auto releaseJsHandles = [globalPkts, v8PeerGlobal, attrMapGlobal, sendNext]() noexcept {
                    globalPkts->clear();
                    v8PeerGlobal->Reset();
                    attrMapGlobal->Reset();
                    *sendNext = nullptr;
                };
                *sendNext = [iso,
                             peer,
                             idxPtr,
                             globalPkts,
                             packetFwdResId,
                             v8PeerGlobal,
                             attrMapGlobal,
                             sendNext,
                             releaseJsHandles,
                             p]() mutable {
                    const auto c      = iso->GetCurrentContext();
                    const auto msgSvc = NtSessionBridge::instance().getService(iso, c, "getMsgService");
                    if (msgSvc.IsEmpty()) {
                        releaseJsHandles();
                        p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService lost"));
                        return;
                    }
                    const auto curIdx   = *idxPtr;
                    const auto msgIdRes = generateMsgId(iso, c, msgSvc, peer.chatType);
                    if (!msgIdRes) {
                        releaseJsHandles();
                        p.reject(msgIdRes.error());
                        return;
                    }
                    const auto&          msgId    = *msgIdRes;
                    const auto           pktResId = (*packetFwdResId)[curIdx];
                    v8::Local<v8::Value> args[4]  = {
                            v8Str(iso, msgId),
                            v8PeerGlobal->Get(iso),
                            (*globalPkts)[curIdx].Get(iso),
                            attrMapGlobal->Get(iso),
                    };
                    auto callRes = callMethod(c, msgSvc, "sendMsg", args);
                    if (!callRes) {
                        releaseJsHandles();
                        p.reject(callRes.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            c,
                            *callRes,
                            [iso,
                             peer,
                             pktResId,
                             msgId,
                             idxPtr,
                             globalPkts,
                             v8PeerGlobal,
                             sendNext,
                             releaseJsHandles,
                             p](const v8::Local<v8::Context> c2, const v8::Local<v8::Value> v) mutable {
                                if (auto ok = checkNtCallResult(iso, c2, v, "sendMsg"); !ok) {
                                    releaseJsHandles();
                                    p.reject(ok.error());
                                    return;
                                }

                                std::int64_t groupId = 0;
                                if (peer.chatType == 2) {
                                    (void) isPositiveNumericId(peer.peerUid, &groupId);
                                }
                                const auto self    = NtStore::instance().getSelfAccount();
                                const auto now     = nowUnixSeconds();
                                const auto shortId = NtStore::instance().internMessage(
                                        peer.chatType, peer.peerUid, groupId, msgId, 0, 0, self.uin, self.uid, now);
                                if (!pktResId.empty()) {
                                    NtStore::instance().recordForwardResId(pktResId, shortId);
                                }

                                ++(*idxPtr);
                                if (*idxPtr < globalPkts->size()) {
                                    (*sendNext)();
                                    return;
                                }
                                const auto v8PeerLocal = v8PeerGlobal->Get(iso);
                                releaseJsHandles();
                                O3Controller::instance().afterSendMessage(iso, c2, peer.chatType, peer.peerUid);

                                auto resolveFallback = [peer, pktResId, msgId, shortId, now, p]() mutable {
                                    const auto stored = NtStore::instance().lookupMessageByRawMsgId(msgId);
                                    p.resolve(Nt::SendMessageResult{
                                            .messageId    = stored ? stored->messageId : shortId,
                                            .msgId        = msgId,
                                            .msgSeq       = stored ? stored->msgSeq : 0,
                                            .timestamp    = stored && stored->timestamp > 0 ? stored->timestamp : now,
                                            .chatType     = peer.chatType,
                                            .peerUid      = peer.peerUid,
                                            .forwardResId = pktResId,
                                    });
                                };

                                const auto ms2 = NtSessionBridge::instance().getService(iso, c2, "getMsgService");
                                if (ms2.IsEmpty()) {
                                    resolveFallback();
                                    return;
                                }
                                const std::array     ids      = {msgId};
                                v8::Local<v8::Value> qArgs[2] = {
                                        v8PeerLocal,
                                        makeV8StringArray(iso, c2, ids),
                                };
                                auto qRes = callMethod(c2, ms2, "getMsgsByMsgId", qArgs);
                                if (!qRes) {
                                    resolveFallback();
                                    return;
                                }
                                attachV8PromiseContinuation(
                                        iso,
                                        c2,
                                        *qRes,
                                        [iso, peer, pktResId, msgId, resolveFallback, p](
                                                const v8::Local<v8::Context> c3,
                                                const v8::Local<v8::Value>   qv) mutable {
                                            if (checkNtCallResult(iso, c3, qv, "getMsgsByMsgId")) {
                                                if (const auto list = extractMessageRecordList(iso, c3, qv);
                                                    !list.empty()) {
                                                    const auto& rec   = list[0];
                                                    auto        fwdId = extractForwardResIdFromRecord(rec);
                                                    if (fwdId.empty()) {
                                                        fwdId = pktResId;
                                                    }
                                                    if (!fwdId.empty()) {
                                                        NtStore::instance().recordForwardResId(fwdId, rec.messageId);
                                                    }
                                                    p.resolve(Nt::SendMessageResult{
                                                            .messageId = rec.messageId,
                                                            .msgId     = !rec.msgId.empty() ? rec.msgId : msgId,
                                                            .msgSeq    = rec.msgSeq,
                                                            .timestamp = rec.timestamp > 0 ? rec.timestamp
                                                                                           : nowUnixSeconds(),
                                                            .chatType =
                                                                    rec.chatType != 0 ? rec.chatType : peer.chatType,
                                                            .peerUid =
                                                                    !rec.peerUid.empty() ? rec.peerUid : peer.peerUid,
                                                            .forwardResId = std::move(fwdId),
                                                    });
                                                    return;
                                                }
                                            }
                                            resolveFallback();
                                        },
                                        [resolveFallback](const std::string&) mutable { resolveFallback(); });
                            },
                            [releaseJsHandles, p](const std::string& err) mutable {
                                releaseJsHandles();
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                };
                (*sendNext)();
            });
}

auto NtEngineServiceBackend::recallMessage(Nt::Peer peer, std::string msgId) -> Async::Future<void> {
    peer  = sanitizePeerForContact(std::move(peer));
    msgId = resolveRawMsgId(peer, msgId);
    return callKernelVoid("MsgService",
                          "recallMsg",
                          [peer = std::move(peer), msgId = std::move(msgId)](v8::Isolate*                       iso,
                                                                             const v8::Local<v8::Context>       ctx,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                              const std::array ids = {msgId};
                              args.emplace_back(makeV8Peer(iso, ctx, peer));
                              args.emplace_back(makeV8StringArray(iso, ctx, ids));
                          });
}

auto NtEngineServiceBackend::recallMessageById(const std::int32_t messageId) -> Async::Future<void> {
    const auto stored = NtStore::instance().lookupMessageById(messageId);
    if (!stored) {
        return Async::Future<void>::rejected(makeError(
                ErrorCategory::General, CommonErrorCode::NotFound, std::format("messageId {} not found", messageId)));
    }
    return recallMessage(Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
}

auto NtEngineServiceBackend::recallMessageByRawId(std::string msgId) -> Async::Future<void> {
    if (const auto stored = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
        return recallMessage(Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
    }
    std::int64_t maybeShort = 0;
    if (isPositiveNumericId(msgId, &maybeShort) && maybeShort <= INT32_MAX) {
        return recallMessageById(static_cast<std::int32_t>(maybeShort));
    }
    return Async::Future<void>::rejected(
            makeError(ErrorCategory::General, CommonErrorCode::NotFound, std::format("msgId {} not found", msgId)));
}

auto NtEngineServiceBackend::deleteMessages(Nt::Peer peer, std::vector<std::string> msgIds) -> Async::Future<void> {
    if (msgIds.empty()) {
        return Async::Future<void>::resolved();
    }
    peer = sanitizePeerForContact(std::move(peer));
    for (auto& id: msgIds) {
        id = resolveRawMsgId(peer, id);
    }
    return callKernelVoid(
            "MsgService",
            "deleteMsg",
            [peer = std::move(peer), msgIds = std::move(msgIds)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(makeV8StringArray(iso, ctx, msgIds));
            });
}

auto NtEngineServiceBackend::getMessage(Nt::Peer peer, std::string msgId)
        -> Async::Future<std::optional<Nt::MessageRecord>> {
    if (msgId.empty() || msgId == "0") {
        return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
    }
    peer  = sanitizePeerForContact(std::move(peer));
    msgId = resolveRawMsgId(peer, msgId);
    return callKernel<std::optional<Nt::MessageRecord>>(
            "MsgService",
            "getMsgsByMsgId",
            [peer = std::move(peer), msgId = std::move(msgId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array ids = {msgId};
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(makeV8StringArray(iso, ctx, ids));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c,
               const v8::Local<v8::Value>   v) -> std::optional<Nt::MessageRecord> {
                if (auto list = extractMessageRecordList(iso, c, v); !list.empty()) {
                    return std::move(list[0]);
                }
                return std::nullopt;
            });
}

auto NtEngineServiceBackend::getMessageById(const std::int32_t messageId)
        -> Async::Future<std::optional<Nt::MessageRecord>> {
    const auto stored = NtStore::instance().lookupMessageById(messageId);
    if (!stored) {
        return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
    }
    return getMessage(Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
}

auto NtEngineServiceBackend::getMessageByRawId(std::string msgId) -> Async::Future<std::optional<Nt::MessageRecord>> {
    if (const auto stored = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
        return getMessage(Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
    }
    std::int64_t maybeShort = 0;
    if (isPositiveNumericId(msgId, &maybeShort) && maybeShort <= INT32_MAX) {
        return getMessageById(static_cast<std::int32_t>(maybeShort));
    }
    return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
}

auto NtEngineServiceBackend::getSingleMessageBySeq(Nt::Peer peer, const std::int64_t msgSeq)
        -> Async::Future<std::optional<Nt::MessageRecord>> {
    if (msgSeq <= 0) {
        return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
    }
    peer = sanitizePeerForContact(std::move(peer));
    return callKernel<std::optional<Nt::MessageRecord>>(
            "MsgService",
            "getSingleMsg",
            [peer = std::move(peer),
             msgSeq](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, std::to_string(msgSeq)));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> std::optional<Nt::MessageRecord> {
                if (auto list = extractMessageRecordList(iso, ctx, val); !list.empty()) {
                    return std::move(list[0]);
                }
                return std::nullopt;
            });
}

auto NtEngineServiceBackend::getHistoryMessages(Nt::Peer peer, std::string anchorMsgId, const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    peer        = sanitizePeerForContact(std::move(peer));
    anchorMsgId = anchorMsgId.empty() ? "0" : resolveRawMsgId(peer, anchorMsgId);
    return callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "getMsgsIncludeSelf",
            [peer = std::move(peer), anchor = std::move(anchorMsgId), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, anchor.empty() ? "0" : anchor));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, true));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            });
}

auto NtEngineServiceBackend::getMessagesBySeqAndCount(Nt::Peer           peer,
                                                      const std::int64_t startMsgSeq,
                                                      const std::int32_t count,
                                                      const bool         queryDown,
                                                      const bool         includeDeleted)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    peer = sanitizePeerForContact(std::move(peer));
    return callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "getMsgsBySeqAndCount",
            [peer = std::move(peer), startMsgSeq, count, queryDown, includeDeleted](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, std::to_string(startMsgSeq)));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, !queryDown));
                args.emplace_back(v8::Boolean::New(iso, includeDeleted));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            });
}

auto NtEngineServiceBackend::getGroupHistoryMessages(const std::int64_t groupId,
                                                     const std::int64_t startMsgSeq,
                                                     const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    const auto peer = Nt::Peer::groupPeer(std::to_string(groupId));
    if (startMsgSeq <= 0) {
        return getHistoryMessages(peer, "0", count);
    }
    return getMessagesBySeqAndCount(peer, startMsgSeq, count, /*queryDown=*/false, /*includeDeleted=*/false);
}

auto NtEngineServiceBackend::queryPicOrVideoMessages(Nt::Peer peer, std::string anchorMsgId, const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    peer           = sanitizePeerForContact(std::move(peer));
    auto anchorRes = co_await resolveAnchorOrderParam(*this, peer, anchorMsgId);
    if (!anchorRes) {
        co_return unexpected(anchorRes.error());
    }

    auto res = co_await callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "queryPicOrVideoMsgsDesktop",
            [peer = std::move(peer), anchor = std::move(*anchorRes), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto curMsg = v8::Object::New(iso);
                setPropStr(ctx, curMsg, "msgId", anchor.msgId);
                setPropStr(ctx, curMsg, "msgTime", anchor.msgTime);
                setPropStr(ctx, curMsg, "msgSeq", anchor.msgSeq);
                args.emplace_back(makeV8ChatInfo(iso, ctx, peer));
                args.emplace_back(curMsg);
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, false));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            });
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return std::move(*res);
}

auto NtEngineServiceBackend::queryFileMessages(Nt::Peer peer, std::string anchorMsgId, const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    peer           = sanitizePeerForContact(std::move(peer));
    auto anchorRes = co_await resolveAnchorOrderParam(*this, peer, anchorMsgId);
    if (!anchorRes) {
        co_return unexpected(anchorRes.error());
    }

    auto res = co_await callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "queryMsgsWithFilterEx",
            [peer = std::move(peer), anchor = std::move(*anchorRes), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                static constexpr std::array kFileTypes = {3 /* kFile */, 21 /* kOnlineFile */, 27 /* kOnlineFolder */};
                const auto                  typeArr    = v8::Array::New(iso, kFileTypes.size());
                for (std::uint32_t i = 0; i < kFileTypes.size(); ++i) {
                    const auto filterObj = v8::Object::New(iso);
                    setPropInt(ctx, filterObj, "type", kFileTypes[i]);
                    setProp(ctx, filterObj, "subType", v8::Array::New(iso, 0));
                    (void) typeArr->Set(ctx, i, filterObj);
                }

                const auto params = v8::Object::New(iso);
                setProp(ctx, params, "chatInfo", makeV8ChatInfo(iso, ctx, peer));
                setProp(ctx, params, "filterMsgType", typeArr);
                setProp(ctx, params, "filterSendersUid", v8::Array::New(iso, 0));
                setPropStr(ctx, params, "filterMsgFromTime", "0");
                setPropStr(ctx, params, "filterMsgToTime", "0");
                setPropInt(ctx, params, "pageLimit", count > 0 ? count : 20);
                setPropBool(ctx, params, "isReverseOrder", false);
                setPropBool(ctx, params, "isIncludeCurrent", false);
                setProp(ctx, params, "filterSubsAndRemind", v8::Array::New(iso, 0));

                args.emplace_back(v8Str(iso, anchor.msgId));
                args.emplace_back(v8Str(iso, anchor.msgTime));
                args.emplace_back(v8Str(iso, anchor.msgSeq));
                args.emplace_back(params);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            });
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return std::move(*res);
}

auto NtEngineServiceBackend::queryFirstMsgSeq(Nt::Peer peer, const std::int64_t timestampSec)
        -> Async::Future<std::int64_t> {
    peer                     = sanitizePeerForContact(std::move(peer));
    const auto normalizedSec = timestampSec >= 10'000'000'000LL ? timestampSec / 1000LL : timestampSec;
    return callKernel<std::int64_t>(
            "MsgService",
            "queryFirstMsgSeq",
            [peer = std::move(peer), normalizedSec](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, std::to_string(normalizedSec)));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    return toInt64(ctx, getProp(ctx, val.As<v8::Object>(), "msgSeq"), 0);
                }
                return std::int64_t{0};
            });
}

auto NtEngineServiceBackend::setDraft(Nt::Peer peer, std::vector<Nt::MessageSegment> segments) -> Async::Future<void> {
    peer = sanitizePeerForContact(std::move(peer));
    if (segments.empty()) {
        if (auto delRes = co_await deleteDraft(std::move(peer)); !delRes) {
            throw std::runtime_error(delRes.error().message);
        }
        co_return;
    }

    for (auto& seg: segments) {
        if (seg.type == "at" && seg.uin && *seg.uin > 0 && (!seg.uid || seg.uid->empty())) {
            if (auto u = co_await resolveUid(*seg.uin); u && !u->empty()) {
                seg.uid = std::move(*u);
            }
        } else if (seg.type == "image" || seg.type == "record" || seg.type == "video" || seg.type == "file") {
            const auto src = seg.file.value_or(seg.url.value_or(""));
            if (!src.empty() && !isDirectMediaInput(src)) {
                auto dl = co_await downloadMediaByToken(src, "");
                if (!dl || dl->path.empty()) {
                    throw std::runtime_error(dl ? "downloadMediaByToken returned empty path" : dl.error().message);
                }
                seg.file = dl->path;
            }
        }
    }

    auto res = co_await NtSessionBridge::instance().runAsync<void>(
            [peer = std::move(peer), segments = std::move(segments)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }
                auto pkts = Codec::compileOutboundPackets(iso, ctx, peer, segments);
                if (!pkts) {
                    p.reject(pkts.error());
                    return;
                }
                const auto           elems   = flattenCompiledPackets(iso, ctx, *pkts);
                v8::Local<v8::Value> args[2] = {makeV8Peer(iso, ctx, peer), elems};
                const auto           r       = callMethod(ctx, msgSvc, "setDraft", args);
                if (!r) {
                    p.reject(r.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *r,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "setDraft"); !ok) {
                                p.reject(ok.error());
                            } else {
                                p.resolve();
                            }
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
}

auto NtEngineServiceBackend::getDraft(Nt::Peer peer) -> Async::Future<std::string> {
    peer = sanitizePeerForContact(std::move(peer));
    return callKernel<std::string>(
            "MsgService",
            "getDraft",
            [peer](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
            },
            [peer](v8::Isolate*                 iso,
                   const v8::Local<v8::Context> ctx,
                   const v8::Local<v8::Value>   val) -> Expected<std::string> {
                if (!val->IsObject()) {
                    return std::string{};
                }
                const auto o   = val.As<v8::Object>();
                const auto res = toInt32(ctx, getProp(ctx, o, "result"), 0);
                if (res == 4) {
                    return std::string{};
                }
                if (res != 0) {
                    const auto errMsg = toUtf8(iso, getProp(ctx, o, "errMsg"));
                    return unexpected(makeError(ErrorCategory::General,
                                                CommonErrorCode::OperationFailed,
                                                std::format("getDraft failed (result={}): {}", res, errMsg)));
                }
                const auto elems = getProp(ctx, o, "msgElements");
                if (!elems->IsArray() || elems.As<v8::Array>()->Length() == 0) {
                    return std::string{};
                }
                const auto fakeMsg = v8::Object::New(iso);
                setPropInt(ctx, fakeMsg, "chatType", peer.chatType);
                setPropStr(ctx, fakeMsg, "peerUid", peer.peerUid);
                setProp(ctx, fakeMsg, "elements", elems);
                return Codec::hydrateMessageRecord(iso, ctx, fakeMsg, false).rawText;
            },
            false);
}

auto NtEngineServiceBackend::deleteDraft(Nt::Peer peer) -> Async::Future<void> {
    peer = sanitizePeerForContact(std::move(peer));
    return callKernelVoid("MsgService",
                          "deleteDraft",
                          [peer = std::move(peer)](v8::Isolate*                       iso,
                                                   const v8::Local<v8::Context>       ctx,
                                                   std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8Peer(iso, ctx, peer));
                          });
}

auto NtEngineServiceBackend::forwardMessageWithComment(Nt::Peer                        srcPeer,
                                                       Nt::Peer                        dstPeer,
                                                       std::vector<std::string>        msgIds,
                                                       std::vector<Nt::MessageSegment> comment) -> Async::Future<void> {
    if (msgIds.empty()) {
        throw std::runtime_error("msgIds cannot be empty for forward");
    }
    srcPeer = sanitizePeerForContact(std::move(srcPeer));
    if (isTempChatType(dstPeer.chatType) && !dstPeer.peerUid.empty()) {
        std::int64_t fromGroupId = 0;
        if (!dstPeer.guildId.empty()) {
            (void) isPositiveNumericId(dstPeer.guildId, &fromGroupId);
        }
        dstPeer.guildId.clear();
        auto [groupCode, fromNick, sig, exists] =
                (co_await queryExistingTempChatMeta(dstPeer.chatType, dstPeer.peerUid))
                        .value_or(ExistingTempChatMeta{});
        std::string fromGroupCode = fromGroupId > 0 ? std::to_string(fromGroupId) : groupCode;
        if (dstPeer.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp) && fromGroupCode.empty()) {
            dstPeer.chatType = 101;
        }
        if (!exists || (fromGroupId > 0 && groupCode != fromGroupCode)) {
            const auto self = NtStore::instance().getSelfAccount();
            if (auto prep = co_await callKernelVoid("MsgService",
                                                    "prepareTempChat",
                                                    [chatType      = dstPeer.chatType,
                                                     peerUid       = dstPeer.peerUid,
                                                     fromGroupCode = std::move(fromGroupCode),
                                                     nick          = std::move(fromNick),
                                                     sig           = std::move(sig),
                                                     selfUid = self.uid](v8::Isolate*                       iso,
                                                                         const v8::Local<v8::Context>       ctx,
                                                                         std::vector<v8::Local<v8::Value>>& args) {
                                                        const auto preInfo = v8::Object::New(iso);
                                                        setPropInt(ctx, preInfo, "chatType", chatType);
                                                        setPropStr(ctx, preInfo, "peerUid", peerUid);
                                                        setPropStr(ctx, preInfo, "fromGroupCode", fromGroupCode);
                                                        setProp(ctx, preInfo, "sig", makeV8Uint8Array(iso, sig));
                                                        setPropStr(ctx, preInfo, "peerNickname", nick);
                                                        setPropStr(ctx, preInfo, "selfUid", selfUid);
                                                        setPropStr(ctx, preInfo, "selfPhone", "");
                                                        args.emplace_back(preInfo);
                                                    });
                !prep) {
                throw std::runtime_error(prep.error().message);
            }
        }
    } else {
        dstPeer = sanitizePeerForContact(std::move(dstPeer));
    }

    std::map<std::string, std::string> mdMap;
    for (auto& id: msgIds) {
        id = resolveRawMsgId(srcPeer, id);
        if (auto rec = co_await getMessage(srcPeer, id); rec && *rec) {
            for (const auto& s: (*rec)->segments) {
                if (s.type == "markdown" && s.text && !s.text->empty()) {
                    mdMap[id] += *s.text;
                }
            }
        }
    }
    if (!mdMap.empty()) {
        if (auto prep = co_await callKernelVoid("MsgService",
                                                "prepareForward",
                                                [mdMap = std::move(mdMap)](v8::Isolate*                       iso,
                                                                           const v8::Local<v8::Context>       ctx,
                                                                           std::vector<v8::Local<v8::Value>>& args) {
                                                    const auto m = v8::Map::New(iso);
                                                    for (const auto& [mId, txt]: mdMap) {
                                                        (void) m->Set(ctx, v8Str(iso, mId), v8Str(iso, txt));
                                                    }
                                                    const auto info = v8::Object::New(iso);
                                                    setProp(ctx, info, "markdownToText", m);
                                                    setPropInt(ctx, info, "markdownForwardCount", 1);
                                                    args.emplace_back(info);
                                                });
            !prep) {
            throw std::runtime_error(prep.error().message);
        }
    }

    for (auto& seg: comment) {
        if (seg.type == "at" && seg.uin && *seg.uin > 0 && (!seg.uid || seg.uid->empty())) {
            if (auto u = co_await resolveUid(*seg.uin); u && !u->empty()) {
                seg.uid = std::move(*u);
            }
        } else if (seg.type == "image" || seg.type == "record" || seg.type == "video" || seg.type == "file") {
            const auto src = seg.file.value_or(seg.url.value_or(""));
            if (!src.empty() && !isDirectMediaInput(src)) {
                auto dl = co_await downloadMediaByToken(src, "");
                if (!dl || dl->path.empty()) {
                    throw std::runtime_error(dl ? "downloadMediaByToken returned empty path" : dl.error().message);
                }
                seg.file = dl->path;
            }
        }
    }

    auto res = co_await NtSessionBridge::instance().runAsync<void>(
            [srcPeer = std::move(srcPeer),
             dstPeer = std::move(dstPeer),
             msgIds  = std::move(msgIds),
             comment = std::move(comment)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService missing"));
                    return;
                }

                const bool           hasComment   = !comment.empty();
                v8::Local<v8::Array> commentElems = v8::Array::New(iso, 0);
                if (hasComment) {
                    auto pkts = Codec::compileOutboundPackets(iso, ctx, dstPeer, comment);
                    if (!pkts) {
                        p.reject(pkts.error());
                        return;
                    }
                    commentElems = flattenCompiledPackets(iso, ctx, *pkts);
                }

                O3Controller::instance().beforeSelectorOrForward(iso, ctx);
                const auto idsArr     = makeV8StringArray(iso, ctx, msgIds);
                const auto targetsArr = v8::Array::New(iso, 1);
                (void) targetsArr->Set(ctx, 0, makeV8Peer(iso, ctx, dstPeer));
                const auto attrMap = v8::Map::New(iso);

                const std::string_view            method = hasComment ? "forwardMsgWithComment" : "forwardMsg";
                std::vector<v8::Local<v8::Value>> args;
                args.reserve(hasComment ? 5 : 4);
                args.emplace_back(idsArr);
                args.emplace_back(makeV8Peer(iso, ctx, srcPeer));
                args.emplace_back(targetsArr);
                if (hasComment) {
                    args.emplace_back(commentElems);
                }
                args.emplace_back(attrMap);

                auto callRes = callMethod(ctx, msgSvc, method, args);
                if (!callRes) {
                    O3Controller::instance().afterSelectorOrForward(iso, ctx);
                    p.reject(callRes.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, method = std::string{method}, p](const v8::Local<v8::Context> c,
                                                               const v8::Local<v8::Value>   v) mutable {
                            O3Controller::instance().afterSelectorOrForward(iso, c);
                            if (auto ok = checkNtCallResult(iso, c, v, method); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            if (auto detailOk = checkDetailErrMap(iso, c, v, method); !detailOk) {
                                p.reject(detailOk.error());
                                return;
                            }
                            p.resolve();
                        },
                        [iso, p](const std::string& err) mutable {
                            if (const auto c = iso->GetCurrentContext(); !c.IsEmpty()) {
                                O3Controller::instance().afterSelectorOrForward(iso, c);
                            }
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
}

auto NtEngineServiceBackend::forwardMessage(Nt::Peer srcPeer, Nt::Peer dstPeer, std::vector<std::string> msgIds)
        -> Async::Future<void> {
    return forwardMessageWithComment(std::move(srcPeer), std::move(dstPeer), std::move(msgIds), {});
}

auto NtEngineServiceBackend::sendForwardNodes(Nt::Peer                     peer,
                                              std::vector<Nt::ForwardNode> nodes,
                                              std::string                  prompt,
                                              std::string                  summary,
                                              std::string source) -> Async::Future<Nt::SendMessageResult> {
    if (nodes.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "forward node list is empty"));
    }
    peer = sanitizePeerForContact(std::move(peer));

    bool                    allNativeRefs = prompt.empty() && summary.empty() && source.empty();
    std::optional<Nt::Peer> srcPeer;
    std::vector<std::pair<std::string, std::string>> nativeItems;
    std::map<std::string, std::string>               markdownMap;
    nativeItems.reserve(nodes.size());

    for (auto& [senderUin, senderUid, senderName, timestamp, messageId, msgId, segments]: nodes) {
        std::string resolvedMsgId = msgId;
        Nt::Peer    nodePeer      = peer;
        if (messageId != 0) {
            if (const auto stored = NtStore::instance().lookupMessageById(messageId)) {
                resolvedMsgId = stored->msgId;
                nodePeer      = Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid};
            }
        } else if (!msgId.empty()) {
            if (const auto storedRaw = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
                resolvedMsgId = storedRaw->msgId;
                nodePeer      = Nt::Peer{.chatType = storedRaw->chatType, .peerUid = storedRaw->peerUid};
            }
        }
        if (resolvedMsgId.empty()) {
            allNativeRefs = false;
            continue;
        }
        if (segments.empty() || allNativeRefs) {
            if (auto fetched = co_await getMessage(nodePeer, resolvedMsgId); fetched && *fetched) {
                if (segments.empty()) {
                    segments = (*fetched)->segments;
                }
                if (senderUin <= 0) {
                    senderUin = (*fetched)->senderUin;
                }
                if (senderUid.empty()) {
                    senderUid = (*fetched)->senderUid;
                }
                if (senderName.empty()) {
                    senderName = !(*fetched)->senderCard.empty() ? (*fetched)->senderCard : (*fetched)->senderName;
                }
                if (timestamp <= 0) {
                    timestamp = (*fetched)->timestamp;
                }
                for (const auto& seg: (*fetched)->segments) {
                    if (seg.type == "markdown" && seg.text && !seg.text->empty()) {
                        markdownMap[resolvedMsgId] += *seg.text;
                    }
                }
            }
        }
        if (!srcPeer) {
            srcPeer = nodePeer;
        } else if (srcPeer->chatType != nodePeer.chatType || srcPeer->peerUid != nodePeer.peerUid) {
            allNativeRefs = false;
        }
        nativeItems.emplace_back(std::move(resolvedMsgId), senderName);
    }

    if (allNativeRefs && srcPeer && nativeItems.size() == nodes.size()) {
        if (!markdownMap.empty()) {
            if (auto prep = co_await callKernelVoid(
                        "MsgService",
                        "prepareForward",
                        [mdMap = std::move(markdownMap)](v8::Isolate*                       iso,
                                                         const v8::Local<v8::Context>       ctx,
                                                         std::vector<v8::Local<v8::Value>>& args) {
                            const auto m = v8::Map::New(iso);
                            for (const auto& [mId, txt]: mdMap) {
                                (void) m->Set(ctx, v8Str(iso, mId), v8Str(iso, txt));
                            }
                            const auto info = v8::Object::New(iso);
                            setProp(ctx, info, "markdownToText", m);
                            setPropInt(ctx, info, "markdownForwardCount", 1);
                            args.emplace_back(info);
                        });
                !prep) {
                co_return unexpected(prep.error());
            }
        }

        co_return co_await NtSessionBridge::instance().runAsync<Nt::SendMessageResult>(
                [src = sanitizePeerForContact(*srcPeer), dst = peer, items = std::move(nativeItems)](
                        v8::Isolate*                                 iso,
                        const v8::Local<v8::Context>                 ctx,
                        const Async::Promise<Nt::SendMessageResult>& p) {
                    const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                    if (msgSvc.IsEmpty()) {
                        p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService missing"));
                        return;
                    }
                    auto waitFut =
                            NtEventRouter::instance().awaitAddedSendMsg(iso, ctx, dst.chatType, dst.peerUid, 10000);
                    O3Controller::instance().beforeSelectorOrForward(iso, ctx);
                    const auto infoArr = v8::Array::New(iso, static_cast<int>(items.size()));
                    for (std::uint32_t i = 0; i < items.size(); ++i) {
                        const auto itemObj = v8::Object::New(iso);
                        setPropStr(ctx, itemObj, "msgId", items[i].first);
                        if (!items[i].second.empty()) {
                            setPropStr(ctx, itemObj, "senderShowName", items[i].second);
                        }
                        (void) infoArr->Set(ctx, i, itemObj);
                    }
                    v8::Local<v8::Value> args[3] = {
                            infoArr,
                            makeV8Peer(iso, ctx, src),
                            makeV8Peer(iso, ctx, dst),
                    };
                    auto res = callMethod(ctx, msgSvc, "multiForwardMsg", args);
                    if (!res) {
                        O3Controller::instance().afterSelectorOrForward(iso, ctx);
                        NtEventRouter::instance().cancelAddedSendMsg(dst.chatType, dst.peerUid, res.error());
                        p.reject(res.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *res,
                            [iso, dst, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                        const v8::Local<v8::Value>   v) mutable {
                                O3Controller::instance().afterSelectorOrForward(iso, c);
                                if (auto ok = checkNtCallResult(iso, c, v, "multiForwardMsg"); !ok) {
                                    NtEventRouter::instance().cancelAddedSendMsg(dst.chatType, dst.peerUid, ok.error());
                                    p.reject(ok.error());
                                    return;
                                }
                                waitFut.then([dst, p](Expected<Nt::MessageRecord> evRes) mutable {
                                    if (evRes) {
                                        auto fwdId = extractForwardResIdFromRecord(*evRes);
                                        if (!fwdId.empty()) {
                                            NtStore::instance().recordForwardResId(fwdId, evRes->messageId);
                                        }
                                        p.resolve(Nt::SendMessageResult{
                                                .messageId = evRes->messageId,
                                                .msgId     = evRes->msgId,
                                                .msgSeq    = evRes->msgSeq,
                                                .timestamp = evRes->timestamp > 0 ? evRes->timestamp : nowUnixSeconds(),
                                                .chatType  = dst.chatType,
                                                .peerUid   = dst.peerUid,
                                                .forwardResId = std::move(fwdId),
                                        });
                                    } else {
                                        p.reject(evRes.error());
                                    }
                                });
                            },
                            [iso, dst, p](const std::string& errStr) mutable {
                                if (const auto c = iso->GetCurrentContext(); !c.IsEmpty()) {
                                    O3Controller::instance().afterSelectorOrForward(iso, c);
                                }
                                const auto err =
                                        makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                                NtEventRouter::instance().cancelAddedSendMsg(dst.chatType, dst.peerUid, err);
                                p.reject(err);
                            });
                });
    }

    auto arkRes = co_await PacketFallback::uploadAndBuildMultiForwardArk(
            peer, std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
    if (!arkRes) {
        co_return unexpected(arkRes.error());
    }
    Nt::MessageSegment seg;
    seg.type = "json";
    seg.text = std::move(arkRes->arkJson);
    co_return co_await sendMessage(std::move(peer), {std::move(seg)});
}

auto NtEngineServiceBackend::getForwardMessages(std::string resId)
        -> Async::Future<std::vector<Nt::ForwardMessageItem>> {
    if (resId.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "resId cannot be empty"));
    }

    auto recordsToForwardItems = [](std::vector<Nt::MessageRecord> recs) -> std::vector<Nt::ForwardMessageItem> {
        std::vector<Nt::ForwardMessageItem> out;
        out.reserve(recs.size());
        for (auto& rec: recs) {
            out.push_back(Nt::ForwardMessageItem{
                    .msgId      = std::move(rec.msgId),
                    .msgSeq     = rec.msgSeq,
                    .timestamp  = rec.timestamp,
                    .senderUin  = rec.senderUin,
                    .senderUid  = std::move(rec.senderUid),
                    .senderName = !rec.senderCard.empty() ? std::move(rec.senderCard) : std::move(rec.senderName),
                    .rawText    = std::move(rec.rawText),
                    .segments   = std::move(rec.segments),
            });
        }
        return out;
    };

    std::optional<StoredForwardRef> fwdRef = NtStore::instance().lookupForwardResId(resId);
    if (!fwdRef) {
        if (const auto byRaw = NtStore::instance().lookupMessageByRawMsgId(resId)) {
            fwdRef = StoredForwardRef{
                    .chatType    = byRaw->chatType,
                    .peerUid     = byRaw->peerUid,
                    .rootMsgId   = byRaw->msgId,
                    .parentMsgId = byRaw->msgId,
                    .messageId   = byRaw->messageId,
            };
        } else {
            std::int64_t maybeShort = 0;
            if (isPositiveNumericId(resId, &maybeShort) && maybeShort <= INT32_MAX) {
                if (const auto byId = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(maybeShort))) {
                    fwdRef = StoredForwardRef{
                            .chatType    = byId->chatType,
                            .peerUid     = byId->peerUid,
                            .rootMsgId   = byId->msgId,
                            .parentMsgId = byId->msgId,
                            .messageId   = byId->messageId,
                    };
                }
            }
        }
    }

    if (fwdRef && !fwdRef->peerUid.empty() && isPositiveNumericId(fwdRef->rootMsgId)) {
        const std::string parentId = isPositiveNumericId(fwdRef->parentMsgId) ? fwdRef->parentMsgId : fwdRef->rootMsgId;
        const Nt::Peer    contact{.chatType = fwdRef->chatType, .peerUid = fwdRef->peerUid};
        auto              kernelRes = co_await callKernel<std::vector<Nt::MessageRecord>>(
                "MsgService",
                "getMultiMsg",
                [contact, rootId = fwdRef->rootMsgId, parentId](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8Peer(iso, ctx, contact));
                    args.emplace_back(v8Str(iso, rootId));
                    args.emplace_back(v8Str(iso, parentId));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    return extractMessageRecordList(iso, c, v);
                });
        if (kernelRes && !kernelRes->empty()) {
            for (const auto& rec: *kernelRes) {
                for (const auto& s: rec.segments) {
                    if (s.type == "forward" && s.id && !s.id->empty() && isPositiveNumericId(rec.msgId)) {
                        NtStore::instance().recordForwardResId(*s.id,
                                                               StoredForwardRef{
                                                                       .chatType    = contact.chatType,
                                                                       .peerUid     = contact.peerUid,
                                                                       .rootMsgId   = fwdRef->rootMsgId,
                                                                       .parentMsgId = rec.msgId,
                                                                       .messageId   = rec.messageId,
                                                               });
                    }
                }
            }
            co_return recordsToForwardItems(std::move(*kernelRes));
        }
    }

    auto ssoRes = co_await PacketFallback::fetchMultiForwardByResId(resId);
    if (!ssoRes) {
        co_return unexpected(ssoRes.error());
    }
    co_return recordsToForwardItems(std::move(*ssoRes));
}

auto NtEngineServiceBackend::fetchLongMsg(Nt::Peer peer, std::string msgId) -> Async::Future<void> {
    peer  = sanitizePeerForContact(std::move(peer));
    msgId = resolveRawMsgId(peer, msgId);
    return callKernelVoid("MsgService",
                          "fetchLongMsgWithCb",
                          [peer = std::move(peer), msgId = std::move(msgId)](v8::Isolate*                       iso,
                                                                             const v8::Local<v8::Context>       ctx,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8Peer(iso, ctx, peer));
                              args.emplace_back(v8Str(iso, msgId));
                          });
}

auto NtEngineServiceBackend::addLocalRecordMessage(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
        -> Async::Future<void> {
    peer = sanitizePeerForContact(std::move(peer));
    return NtSessionBridge::instance().runAsync<void>([peer     = std::move(peer),
                                                       segments = std::move(segments)](v8::Isolate*                 iso,
                                                                                       const v8::Local<v8::Context> ctx,
                                                                                       const Async::Promise<>&      p) {
        const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
        if (msgSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
            return;
        }
        auto pkts = Codec::compileOutboundPackets(iso, ctx, peer, segments);
        if (!pkts) {
            p.reject(pkts.error());
            return;
        }
        const auto flat = flattenCompiledPackets(iso, ctx, *pkts);
        if (flat->Length() == 0) {
            p.reject(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty local message"));
            return;
        }

        auto elemsGlobal = std::make_shared<std::vector<v8::Global<v8::Object>>>();
        elemsGlobal->reserve(flat->Length());
        for (std::uint32_t i = 0; i < flat->Length(); ++i) {
            v8::Local<v8::Value> elVal;
            if (flat->Get(ctx, i).ToLocal(&elVal) && elVal->IsObject()) {
                elemsGlobal->emplace_back(iso, elVal.As<v8::Object>());
            }
        }
        if (elemsGlobal->empty()) {
            p.reject(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty local message"));
            return;
        }

        auto idxPtr  = std::make_shared<std::size_t>(0);
        auto addNext = std::make_shared<std::function<void()>>();
        auto cleanup = [elemsGlobal, addNext]() noexcept {
            elemsGlobal->clear();
            *addNext = nullptr;
        };

        *addNext = [iso, peer, elemsGlobal, idxPtr, addNext, cleanup, p]() mutable {
            const auto c      = iso->GetCurrentContext();
            const auto msgSvc = NtSessionBridge::instance().getService(iso, c, "getMsgService");
            if (msgSvc.IsEmpty()) {
                cleanup();
                p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                return;
            }
            const auto           elemLocal = (*elemsGlobal)[*idxPtr].Get(iso);
            const int            elType    = toInt32(c, getProp(c, elemLocal, "elementType"), 1);
            const int            msgType   = mapElementTypeToMsgType(elType);
            v8::Local<v8::Value> args[5]   = {
                    makeV8Peer(iso, c, peer),
                    v8::Integer::New(iso, msgType),
                    elemLocal,
                    v8::Map::New(iso),
                    v8::Boolean::New(iso, false),
            };
            const auto res = callMethod(c, msgSvc, "addLocalRecordMsg", args);
            if (!res) {
                cleanup();
                p.reject(res.error());
                return;
            }
            attachV8PromiseContinuation(
                    iso,
                    c,
                    *res,
                    [iso, elemsGlobal, idxPtr, addNext, cleanup, p](const v8::Local<v8::Context> c2,
                                                                    const v8::Local<v8::Value>   v) mutable {
                        if (auto ok = checkNtCallResult(iso, c2, v, "addLocalRecordMsg"); !ok) {
                            cleanup();
                            p.reject(ok.error());
                            return;
                        }
                        ++(*idxPtr);
                        if (*idxPtr < elemsGlobal->size()) {
                            (*addNext)();
                        } else {
                            cleanup();
                            p.resolve();
                        }
                    },
                    [cleanup, p](const std::string& err) mutable {
                        cleanup();
                        p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    });
        };
        (*addNext)();
    });
}

auto NtEngineServiceBackend::setEmojiLike(Nt::Peer peer, std::string msgId, std::string emojiId, const bool set)
        -> Async::Future<void> {
    peer               = sanitizePeerForContact(std::move(peer));
    const auto typeRes = classifyEmojiType(emojiId);
    if (!typeRes) {
        throw std::runtime_error(typeRes.error().message);
    }
    const int emojiType = *typeRes;

    std::int64_t msgSeq = 0;
    if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
        msgSeq = stored->msgSeq;
        msgId  = stored->msgId;
    } else if (const auto byRaw = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
        msgSeq = byRaw->msgSeq;
        msgId  = byRaw->msgId;
    } else {
        std::int64_t maybeShort = 0;
        if (isPositiveNumericId(msgId, &maybeShort) && maybeShort <= INT32_MAX) {
            if (const auto byId = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(maybeShort))) {
                msgSeq = byId->msgSeq;
                msgId  = byId->msgId;
            }
        }
    }
    if (msgSeq <= 0 && !msgId.empty()) {
        if (auto rec = co_await getMessage(peer, msgId); rec && *rec && (*rec)->msgSeq > 0) {
            msgSeq = (*rec)->msgSeq;
        }
    }
    if (msgSeq <= 0) {
        throw std::runtime_error("msgSeq not found for setEmojiLike");
    }

    if (auto r = co_await callKernelVoid(
                "MsgService",
                "setMsgEmojiLikes",
                [peer = std::move(peer), msgSeq, emojiId = std::move(emojiId), emojiType, set](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8Peer(iso, ctx, peer));
                    args.emplace_back(v8Str(iso, std::to_string(msgSeq)));
                    args.emplace_back(v8Str(iso, emojiId));
                    args.emplace_back(v8Str(iso, std::to_string(emojiType)));
                    args.emplace_back(v8::Boolean::New(iso, set));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setEmojiLikeById(const std::int32_t messageId, std::string emojiId, const bool set)
        -> Async::Future<void> {
    const auto stored = NtStore::instance().lookupMessageById(messageId);
    if (!stored) {
        return Async::Future<void>::rejected(makeError(
                ErrorCategory::General, CommonErrorCode::NotFound, std::format("messageId {} not found", messageId)));
    }
    return setEmojiLike(
            Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId, std::move(emojiId), set);
}

auto NtEngineServiceBackend::getEmojiLikesList(Nt::Peer           peer,
                                               const std::int64_t msgSeq,
                                               std::string        emojiId,
                                               const std::int32_t count)
        -> Async::Future<std::vector<Nt::EmojiLikeUserInfo>> {
    if (msgSeq <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "msgSeq must be positive"));
    }
    const auto typeRes = classifyEmojiType(emojiId);
    if (!typeRes) {
        co_return unexpected(typeRes.error());
    }
    const int  emojiType   = *typeRes;
    const auto targetCount = static_cast<std::size_t>(count > 0 ? count : 50);
    const bool isGuild     = (peer.chatType == 4);
    peer                   = sanitizePeerForContact(std::move(peer));

    struct EmojiPage {
        std::vector<Nt::EmojiLikeUserInfo> items;
        std::string                        cookie;
        bool                               isLastPage{true};
    };

    std::vector<Nt::EmojiLikeUserInfo> all;
    std::string                        cookie;
    bool                               isFirst = true;

    for (int pageIdx = 0; pageIdx < 20 && all.size() < targetCount; ++pageIdx) {
        const auto pageSize = static_cast<std::int32_t>(std::min<std::size_t>(targetCount - all.size(), 50));
        auto       pageRes  = co_await callKernel<EmojiPage>(
                "MsgService",
                "getMsgEmojiLikesList",
                [peer, msgSeq, emojiId, emojiType, cookie, isFirst, pageSize](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8Peer(iso, ctx, peer));
                    args.emplace_back(v8Str(iso, std::to_string(msgSeq)));
                    args.emplace_back(v8Str(iso, emojiId));
                    args.emplace_back(v8Str(iso, std::to_string(emojiType)));
                    args.emplace_back(v8Str(iso, cookie));
                    args.emplace_back(v8::Boolean::New(iso, isFirst));
                    args.emplace_back(v8::Integer::New(iso, pageSize));
                },
                [emojiId, emojiType, isGuild](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    EmojiPage page{};
                    if (!val->IsObject()) {
                        return page;
                    }
                    const auto root = val.As<v8::Object>();
                    page.cookie     = toUtf8(iso, getProp(ctx, root, "cookie"));
                    page.isLastPage = toBool(iso, getProp(ctx, root, "isLastPage"), true);

                    if (const auto arrVal = getProp(ctx, root, "emojiLikesList"); arrVal->IsArray()) {
                        const auto arr = arrVal.As<v8::Array>();
                        page.items.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> item;
                            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                                continue;
                            }
                            const auto   io     = item.As<v8::Object>();
                            const auto   tinyId = toUtf8(iso, getProp(ctx, io, "tinyId"));
                            std::int64_t uin    = 0;
                            std::string  uid;
                            if (isGuild) {
                                uid = tinyId;
                            } else if (isPositiveNumericId(tinyId, &uin)) {
                                uid = resolveUidFromKernelSync(iso, ctx, uin);
                            }
                            page.items.push_back(Nt::EmojiLikeUserInfo{
                                    .uid       = std::move(uid),
                                    .uin       = uin,
                                    .nickName  = toUtf8(iso, getProp(ctx, io, "nickName")),
                                    .emojiId   = emojiId,
                                    .emojiType = emojiType,
                            });
                        }
                    }
                    return page;
                });
        if (!pageRes) {
            co_return unexpected(pageRes.error());
        }
        const bool emptyItems = pageRes->items.empty();
        for (auto& entry: pageRes->items) {
            if (all.size() >= targetCount) {
                break;
            }
            all.push_back(std::move(entry));
        }
        if (pageRes->isLastPage || pageRes->cookie.empty() || emptyItems) {
            break;
        }
        cookie  = std::move(pageRes->cookie);
        isFirst = false;
    }

    if (!isGuild) {
        std::vector<std::int64_t> missingUins;
        for (const auto& u: all) {
            if (u.uid.empty() && u.uin > 0) {
                missingUins.push_back(u.uin);
            }
        }
        if (!missingUins.empty()) {
            if (auto uidMap = co_await resolveUids(missingUins); uidMap) {
                for (auto& u: all) {
                    if (u.uid.empty() && u.uin > 0) {
                        if (const auto it = uidMap->find(std::to_string(u.uin)); it != uidMap->end()) {
                            u.uid = it->second;
                        }
                    }
                }
            }
        }
    }
    co_return all;
}

auto NtEngineServiceBackend::markPeerRead(Nt::Peer peer) -> Async::Future<void> {
    peer = sanitizePeerForContact(std::move(peer));
    return callKernelVoid("MsgService",
                          "setMsgRead",
                          [peer = std::move(peer)](v8::Isolate*                       iso,
                                                   const v8::Local<v8::Context>       ctx,
                                                   std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8Peer(iso, ctx, peer));
                          });
}

auto NtEngineServiceBackend::markAllRead() -> Async::Future<void> {
    return callKernelVoid("MsgService",
                          "setAllC2CAndGroupMsgRead",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto NtEngineServiceBackend::sendPoke(const std::int64_t targetUin, const std::int64_t groupId) -> Async::Future<void> {
    if (targetUin <= 0) {
        throw std::runtime_error("Invalid targetUin for sendPoke");
    }
    Nt::Peer    peer;
    std::string chatUin;
    if (groupId > 0) {
        chatUin = std::to_string(groupId);
        peer    = Nt::Peer::groupPeer(chatUin);
    } else {
        auto uid = co_await resolveUid(targetUin);
        if (!uid || uid->empty()) {
            throw std::runtime_error("failed to resolve target uid for poke");
        }
        peer    = Nt::Peer::privatePeer(*uid);
        chatUin = std::to_string(targetUin);
    }

    if (auto r = co_await callKernelVoid(
                "MsgService",
                "sendNudge",
                [peer = std::move(peer), targetUin, chatUin = std::move(chatUin)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8Peer(iso, ctx, peer));
                    args.emplace_back(v8Str(iso, std::to_string(targetUin)));
                    args.emplace_back(v8Str(iso, chatUin));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::recallPoke(Nt::Peer peer, std::string msgId) -> Async::Future<void> {
    peer  = sanitizePeerForContact(std::move(peer));
    msgId = resolveRawMsgId(peer, msgId);
    return callKernelVoid("MsgService",
                          "recallNudge",
                          [peer = std::move(peer), msgId = std::move(msgId)](v8::Isolate*                       iso,
                                                                             const v8::Local<v8::Context>       ctx,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8Peer(iso, ctx, peer));
                              args.emplace_back(v8Str(iso, msgId));
                          });
}

auto NtEngineServiceBackend::sendTypingStatus(const std::int64_t userUin, const bool typing) -> Async::Future<void> {
    if (userUin <= 0) {
        throw std::runtime_error("Invalid userUin for sendTypingStatus");
    }
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        throw std::runtime_error("failed to resolve target uid for sendTypingStatus");
    }
    if (auto r = co_await callKernelVoid("MsgService",
                                         "sendShowInputStatusReq",
                                         [uid = *uid, typing](v8::Isolate* iso,
                                                              v8::Local<v8::Context>,
                                                              std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8::Integer::New(iso, 1));
                                             args.emplace_back(v8::Integer::New(iso, typing ? 1 : 2));
                                             args.emplace_back(v8Str(iso, uid));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::translateVoiceToText(Nt::Peer peer, std::string msgId) -> Async::Future<std::string> {
    if (msgId.empty() || msgId == "0") {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid msgId"));
    }
    peer  = sanitizePeerForContact(std::move(peer));
    msgId = resolveRawMsgId(peer, msgId);

    co_return co_await NtSessionBridge::instance().runAsync<std::string>([peer  = std::move(peer),
                                                                          msgId = std::move(msgId)](
                                                                                 v8::Isolate*                       iso,
                                                                                 const v8::Local<v8::Context>       ctx,
                                                                                 const Async::Promise<std::string>& p) {
        const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
        if (msgSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
            return;
        }
        const std::array     ids        = {msgId};
        v8::Local<v8::Value> getArgs[2] = {makeV8Peer(iso, ctx, peer), makeV8StringArray(iso, ctx, ids)};
        auto                 rawRes     = callMethod(ctx, msgSvc, "getMsgsByMsgId", getArgs);
        if (!rawRes) {
            p.reject(rawRes.error());
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *rawRes,
                [iso, peer, msgId, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = checkNtCallResult(iso, c, v, "getMsgsByMsgId"); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    const auto msgSvc2 = NtSessionBridge::instance().getService(iso, c, "getMsgService");
                    if (!v->IsObject() || msgSvc2.IsEmpty()) {
                        p.reject(makeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                        return;
                    }
                    const auto listVal = getProp(c, v.As<v8::Object>(), "msgList");
                    if (!listVal->IsArray() || listVal.As<v8::Array>()->Length() == 0) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::NotFound,
                                           "Voice message not found: " + msgId));
                        return;
                    }
                    v8::Local<v8::Value> rawMsgVal;
                    if (!listVal.As<v8::Array>()->Get(c, 0).ToLocal(&rawMsgVal) || !rawMsgVal->IsObject()) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::NotFound, "Voice message record invalid"));
                        return;
                    }
                    const auto elems = getProp(c, rawMsgVal.As<v8::Object>(), "elements");
                    if (!elems->IsArray()) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::NotFound, "Voice message has no elements"));
                        return;
                    }
                    const auto           elArr = elems.As<v8::Array>();
                    v8::Local<v8::Value> pttElem;
                    for (std::uint32_t i = 0; i < elArr->Length(); ++i) {
                        v8::Local<v8::Value> elVal;
                        if (!elArr->Get(c, i).ToLocal(&elVal) || !elVal->IsObject()) {
                            continue;
                        }
                        if (const auto elObj = elVal.As<v8::Object>();
                            toInt32(c, getProp(c, elObj, "elementType")) == 4) {
                            if (const auto sub = getProp(c, elObj, "pttElement"); sub->IsObject()) {
                                const auto subObj = sub.As<v8::Object>();
                                if (toInt32(c, getProp(c, subObj, "translateStatus"), 0) == 2) {
                                    if (const auto existing = toUtf8(iso, getProp(c, subObj, "text"));
                                        !existing.empty()) {
                                        p.resolve(existing);
                                        return;
                                    }
                                }
                            }
                            pttElem = elVal;
                            break;
                        }
                    }
                    if (pttElem.IsEmpty()) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::InvalidArgument,
                                           "Message does not contain a PTT voice element"));
                        return;
                    }

                    auto                 waitFut    = NtEventRouter::instance().awaitPttTextTranslation(iso, c, msgId);
                    v8::Local<v8::Value> sttArgs[3] = {v8Str(iso, msgId), makeV8Peer(iso, c, peer), pttElem};
                    const auto           sttRes     = callMethod(c, msgSvc2, "translatePtt2Text", sttArgs);
                    if (!sttRes) {
                        NtEventRouter::instance().cancelPttTextTranslation(msgId, sttRes.error());
                        p.reject(sttRes.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            c,
                            *sttRes,
                            [iso, msgId, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c2,
                                                                          const v8::Local<v8::Value>   v2) mutable {
                                if (auto ok2 = checkNtCallResult(iso, c2, v2, "translatePtt2Text"); !ok2) {
                                    NtEventRouter::instance().cancelPttTextTranslation(msgId, ok2.error());
                                    p.reject(ok2.error());
                                    return;
                                }
                                waitFut.then([p](Expected<std::string> evRes) mutable {
                                    if (evRes) {
                                        p.resolve(std::move(*evRes));
                                    } else {
                                        p.reject(evRes.error());
                                    }
                                });
                            },
                            [msgId, p](const std::string& errStr) mutable {
                                const auto err =
                                        makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                                NtEventRouter::instance().cancelPttTextTranslation(msgId, err);
                                p.reject(err);
                            });
                },
                [p](const std::string& errStr) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr));
                });
    });
}

auto NtEngineServiceBackend::fetchUrlInfo(std::vector<std::string> urls)
        -> Async::Future<std::vector<Nt::UrlPreviewInfo>> {
    if (urls.empty()) {
        co_return std::vector<Nt::UrlPreviewInfo>{};
    }

    co_return co_await NtSessionBridge::instance().runAsync<std::vector<Nt::UrlPreviewInfo>>(
            [urls = std::move(urls)](v8::Isolate*                                           iso,
                                     const v8::Local<v8::Context>                           ctx,
                                     const Async::Promise<std::vector<Nt::UrlPreviewInfo>>& p) {
                static constexpr auto kFetchPreviewsSrc =
                        "(async function(urls) {\n"
                        "  if (typeof globalThis.fetch !== 'function') throw new Error('globalThis.fetch "
                        "unavailable');\n"
                        "  const decodeHtml = (s) => String(s || '')\n"
                        "    .replace(/&amp;/gi, '&').replace(/&lt;/gi, '<').replace(/&gt;/gi, '>')\n"
                        "    .replace(/&quot;/gi, '\"').replace(/&#39;|&apos;/gi, \"'\")\n"
                        "    .replace(/&#x([0-9a-f]+);/gi, (_, h) => String.fromCodePoint(parseInt(h, 16)))\n"
                        "    .replace(/&#(\\d+);/g, (_, d) => String.fromCodePoint(parseInt(d, 10)))\n"
                        "    .trim();\n"
                        "  const pickMeta = (head, keys) => {\n"
                        "    const tags = head.match(/<meta\\b[^>]*>/gi) || [];\n"
                        "    for (const key of keys) {\n"
                        "      const kLower = key.toLowerCase();\n"
                        "      for (const tag of tags) {\n"
                        "        const prop = /(?:property|name|itemprop)\\s*=\\s*[\"']([^\"']+)[\"']/i.exec(tag);\n"
                        "        if (!prop || prop[1].toLowerCase() !== kLower) continue;\n"
                        "        const cont = /content\\s*=\\s*[\"']([^\"']*)[\"']/i.exec(tag);\n"
                        "        if (cont && cont[1]) return decodeHtml(cont[1]);\n"
                        "      }\n"
                        "    }\n"
                        "    return '';\n"
                        "  };\n"
                        "  const out = [];\n"
                        "  for (const rawUrl of urls) {\n"
                        "    const item = { url: String(rawUrl || ''), title: '', summary: '', imageUrl: '', siteName: "
                        "'' };\n"
                        "    if (!item.url) { out.push(item); continue; }\n"
                        "    const res = await globalThis.fetch(item.url, {\n"
                        "      headers: { Accept: 'text/html,application/xhtml+xml' },\n"
                        "      signal: typeof AbortSignal?.timeout === 'function' ? AbortSignal.timeout(8000) : "
                        "undefined,\n"
                        "    });\n"
                        "    if (!res.ok) throw new Error('HTTP ' + res.status + ' for ' + item.url);\n"
                        "    let html = '';\n"
                        "    if (res.body && typeof res.body.getReader === 'function') {\n"
                        "      const reader = res.body.getReader();\n"
                        "      const dec = new TextDecoder();\n"
                        "      let bytes = 0;\n"
                        "      while (bytes < 65536) {\n"
                        "        const { done, value } = await reader.read();\n"
                        "        if (done || !value) break;\n"
                        "        bytes += value.byteLength;\n"
                        "        html += dec.decode(value, { stream: true });\n"
                        "        if (/<\\/head>/i.test(html)) break;\n"
                        "      }\n"
                        "      html += dec.decode();\n"
                        "      await reader.cancel().catch(() => {});\n"
                        "    } else {\n"
                        "      html = (await res.text()).slice(0, 65536);\n"
                        "    }\n"
                        "    const headEnd = html.search(/<\\/head>/i);\n"
                        "    const head = headEnd >= 0 ? html.slice(0, headEnd + 7) : html;\n"
                        "    item.title = pickMeta(head, ['og:title', 'twitter:title']);\n"
                        "    if (!item.title) {\n"
                        "      const tm = /<title[^>]*>([\\s\\S]*?)<\\/title>/i.exec(head);\n"
                        "      if (tm && tm[1]) item.title = decodeHtml(tm[1]);\n"
                        "    }\n"
                        "    item.summary = pickMeta(head, ['og:description', 'twitter:description', 'description']);\n"
                        "    const rawImg = pickMeta(head, ['og:image', 'twitter:image', 'image']);\n"
                        "    if (rawImg) {\n"
                        "      try { item.imageUrl = new URL(rawImg, res.url || item.url).href; } catch (_) { "
                        "item.imageUrl = rawImg; }\n"
                        "    }\n"
                        "    item.siteName = pickMeta(head, ['og:site_name', 'application-name']);\n"
                        "    if (!item.siteName) {\n"
                        "      try { item.siteName = new URL(res.url || item.url).hostname; } catch (_) {}\n"
                        "    }\n"
                        "    out.push(item);\n"
                        "  }\n"
                        "  return out;\n"
                        "})";
                v8::Local<v8::Script> script;
                v8::Local<v8::Value>  fnVal;
                if (!v8::Script::Compile(ctx, v8Str(iso, kFetchPreviewsSrc)).ToLocal(&script) ||
                    !script->Run(ctx).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                    p.reject(makeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       "Failed to compile fetchUrlInfo helper"));
                    return;
                }
                v8::Local<v8::Value> args[1] = {makeV8StringArray(iso, ctx, urls)};
                v8::Local<v8::Value> promVal;
                if (!fnVal.As<v8::Function>()->Call(ctx, ctx->Global(), 1, args).ToLocal(&promVal)) {
                    p.reject(makeError(
                            ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to invoke fetchUrlInfo"));
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        promVal,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            std::vector<Nt::UrlPreviewInfo> out;
                            if (v->IsArray()) {
                                const auto arr = v.As<v8::Array>();
                                out.reserve(arr->Length());
                                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                    v8::Local<v8::Value> item;
                                    if (!arr->Get(c, i).ToLocal(&item) || !item->IsObject()) {
                                        continue;
                                    }
                                    const auto io = item.As<v8::Object>();
                                    out.push_back(Nt::UrlPreviewInfo{
                                            .url      = toUtf8(iso, getProp(c, io, "url")),
                                            .title    = toUtf8(iso, getProp(c, io, "title")),
                                            .summary  = toUtf8(iso, getProp(c, io, "summary")),
                                            .imageUrl = toUtf8(iso, getProp(c, io, "imageUrl")),
                                            .siteName = toUtf8(iso, getProp(c, io, "siteName")),
                                    });
                                }
                            }
                            p.resolve(std::move(out));
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
}

} // namespace CloverNT::Core::NtEngine
