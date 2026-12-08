#pragma once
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


namespace CloverNT::Core::NtEngine::MsgDetail {

[[nodiscard]] constexpr bool isTempChatType(const std::int32_t chatType) noexcept {
    return chatType >= 99 && chatType <= 117;
}

[[nodiscard]] inline auto sanitizePeerForContact(Nt::Peer peer) -> Nt::Peer {
    if (peer.chatType != 4) {
        peer.guildId.clear();
    }
    return peer;
}

[[nodiscard]] inline auto makeV8ChatInfo(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const Nt::Peer& peer)
        -> v8::Local<v8::Object> {
    const auto obj = v8::Object::New(isolate);
    setPropInt(ctx, obj, "chatType", peer.chatType);
    setPropStr(ctx, obj, "peerUid", peer.peerUid);
    return obj;
}

[[nodiscard]] inline bool isPositiveNumericId(const std::string_view s, std::int64_t* outVal = nullptr) noexcept {
    if (s.empty()) {
        return false;
    }
    std::int64_t parsed = 0;
    if (const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
        ec != std::errc{} || ptr != s.data() + s.size() || parsed <= 0) {
        return false;
    }
    if (outVal != nullptr) {
        *outVal = parsed;
    }
    return true;
}

[[nodiscard]] inline auto resolveRawMsgId(const Nt::Peer& peer, const std::string_view idOrShort) -> std::string {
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

[[nodiscard]] inline auto extractForwardResIdFromArk(const std::string_view arkJson) -> std::string {
    if (arkJson.empty()) {
        return {};
    }
    if (const auto parsed = nlohmann::json::parse(arkJson, nullptr, false);
        parsed.is_object() && parsed.contains("meta") && parsed["meta"].is_object() &&
        parsed["meta"].contains("detail") && parsed["meta"]["detail"].is_object()) {
        return parsed["meta"]["detail"].value("resid", std::string{});
    }
    return {};
}

[[nodiscard]] inline auto extractForwardResIdFromRecord(const Nt::MessageRecord& rec) -> std::string {
    for (const auto& s: rec.segments) {
        if (s.type == "forward" && s.id && !s.id->empty()) {
            return *s.id;
        }
    }
    return {};
}

[[nodiscard]] inline auto extractForwardResIdFromV8Packet(v8::Isolate*                 isolate,
                                                          const v8::Local<v8::Context> ctx,
                                                          const v8::Local<v8::Array>   pkt) -> std::string {
    for (std::uint32_t i = 0; i < pkt->Length(); ++i) {
        v8::Local<v8::Value> elVal;
        if (!pkt->Get(ctx, i).ToLocal(&elVal) || !elVal->IsObject()) {
            continue;
        }
        const auto elObj = elVal.As<v8::Object>();
        if (const int elType = toInt32(ctx, getProp(ctx, elObj, "elementType")); elType == 16) {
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

[[nodiscard]] inline auto generateMsgId(v8::Isolate*                 isolate,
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

[[nodiscard]] inline auto extractMessageRecordList(v8::Isolate*                 isolate,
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

[[nodiscard]] inline auto flattenCompiledPackets(v8::Isolate*                             isolate,
                                                 const v8::Local<v8::Context>             ctx,
                                                 const std::vector<v8::Local<v8::Array>>& pkts)
        -> v8::Local<v8::Array> {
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

[[nodiscard]] inline auto isDirectMediaInput(const std::string_view src) noexcept -> bool {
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

[[nodiscard]] inline auto classifyEmojiType(const std::string_view emojiId) -> Expected<int> {
    std::int64_t parsed = 0;
    if (const auto [ptr, ec] = std::from_chars(emojiId.data(), emojiId.data() + emojiId.size(), parsed);
        ec != std::errc{} || ptr != emojiId.data() + emojiId.size() || parsed < 0) {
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

[[nodiscard]] inline auto queryExistingTempChatMeta(const std::int32_t chatType, const std::string& peerUid)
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

[[nodiscard]] inline auto
resolveAnchorOrderParam(NtEngineServiceBackend& backend, const Nt::Peer& peer, const std::string_view anchorMsgId)
        -> Async::Future<AnchorOrderParam> {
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

[[nodiscard]] inline auto checkDetailErrMap(v8::Isolate*                 isolate,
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
    forEachV8MapOrObject(isolate, ctx, detailMap, [&](const std::string& msgId, const v8::Local<v8::Value> codeVal) {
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

} // namespace CloverNT::Core::NtEngine::MsgDetail
