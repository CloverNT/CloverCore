#pragma once

#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/MessageCodec.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/UiTelemetrySimulator.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/MessageBuilder.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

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

namespace CloverNT::Core::Nt::MessageDetail {

[[nodiscard]] constexpr bool IsTempChatType(const std::int32_t chatType) noexcept {
    return chatType >= 99 && chatType <= 117;
}

enum class DraftOp : std::uint8_t {
    Set,
    Get,
    Delete,
};

[[nodiscard]] constexpr bool IsKernelDraftChatType(const std::int32_t chatType, const DraftOp op) noexcept {
    switch (chatType) {
    case 1:
    case 2:
    case 4:
    case 8:
    case 42:
    case 100:
    case 101:
    case 102:
    case 103:
    case 104:
    case 105:
    case 106:
    case 107:
    case 108:
    case 111:
    case 113:
    case 114:
    case 115:
    case 116:
    case 117:
    case 118:
    case 119:
    case 201:
        return true;
    case 134:
        return op != DraftOp::Get;
    default:
        return false;
    }
}

[[nodiscard]] inline auto SanitizePeerForContact(CloverNT::Nt::Peer peer) -> CloverNT::Nt::Peer {
    if (peer.chatType != 4) {
        peer.guildId.clear();
    }
    return peer;
}

[[nodiscard]] inline auto MakeV8ChatInfo(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const CloverNT::Nt::Peer&    peer) -> v8::Local<v8::Object> {
    const auto obj = v8::Object::New(isolate);
    SetPropertyInt(ctx, obj, "chatType", peer.chatType);
    SetPropertyStr(ctx, obj, "peerUid", peer.peerUid);
    return obj;
}

[[nodiscard]] inline bool IsPositiveNumericId(const std::string_view s, std::int64_t* outVal = nullptr) noexcept {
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

[[nodiscard]] inline auto ExtractForwardResIdFromArk(const std::string_view arkJson) -> std::string {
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

[[nodiscard]] inline auto ExtractForwardResIdFromRecord(const CloverNT::Nt::MessageRecord& rec) -> std::string {
    for (const auto& s: rec.segments) {
        if (const auto* fwd = s.asIf<CloverNT::Nt::ForwardSeg>(); fwd != nullptr && !fwd->resId.empty()) {
            return fwd->resId;
        }
    }
    return {};
}

[[nodiscard]] inline auto ExtractForwardResIdFromV8Packet(v8::Isolate*                 isolate,
                                                          const v8::Local<v8::Context> ctx,
                                                          const v8::Local<v8::Array>   pkt) -> std::string {
    for (std::uint32_t i = 0; i < pkt->Length(); ++i) {
        v8::Local<v8::Value> elVal;
        if (!pkt->Get(ctx, i).ToLocal(&elVal) || !elVal->IsObject()) {
            continue;
        }
        const auto elObj = elVal.As<v8::Object>();
        if (const int elType = ToInt32(ctx, GetProperty(ctx, elObj, "elementType")); elType == 16) {
            if (const auto mf = GetProperty(ctx, elObj, "multiForwardMsgElement"); mf->IsObject()) {
                if (auto r = ToUtf8(isolate, GetProperty(ctx, mf.As<v8::Object>(), "resId")); !r.empty()) {
                    return r;
                }
            }
        } else if (elType == 10) {
            if (const auto ark = GetProperty(ctx, elObj, "arkElement"); ark->IsObject()) {
                if (auto r = ExtractForwardResIdFromArk(
                            ToUtf8(isolate, GetProperty(ctx, ark.As<v8::Object>(), "bytesData")));
                    !r.empty()) {
                    return r;
                }
            }
        }
    }
    return {};
}

[[nodiscard]] inline auto GenerateMsgId(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        const v8::Local<v8::Object>  msgSvc,
                                        const std::int32_t           chatType) -> Expected<std::string> {
    std::int64_t serverMs = 0;
    if (const auto msfSvc = ResolveKernelService(isolate, ctx, "MSFService"); !msfSvc.IsEmpty()) {
        if (const auto stRes = CallMethod(ctx, msfSvc, "getServerTime"); stRes && !stRes->IsEmpty()) {
            serverMs = ToInt64(ctx, *stRes, 0);
        }
    }
    if (serverMs <= 0) {
        serverMs = NowEpochMillis();
    }
    v8::Local<v8::Value> args[2] = {
            v8::Integer::New(isolate, chatType),
            V8Str(isolate, std::to_string(serverMs)),
    };
    const auto res = CallMethod(ctx, msgSvc, "generateMsgUniqueId", args);
    if (!res) {
        return Unexpected(res.error());
    }
    if ((*res)->IsString()) {
        if (auto id = ToUtf8(isolate, *res); !id.empty() && id != "0") {
            return id;
        }
    }
    return Unexpected(MakeError(ErrorCategory::General,
                                CommonErrorCode::OperationFailed,
                                "MsgService.generateMsgUniqueId returned empty or invalid msgId"));
}

[[nodiscard]] inline auto
ExtractMessageRecordList(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val)
        -> std::vector<CloverNT::Nt::MessageRecord> {
    std::vector<CloverNT::Nt::MessageRecord> out;
    if (val.IsEmpty() || !val->IsObject()) {
        return out;
    }
    if (const auto listVal = GetProperty(ctx, val.As<v8::Object>(), "msgList"); listVal->IsArray()) {
        const auto arr = listVal.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                out.push_back(Codec::HydrateMessageRecord(isolate, ctx, elem.As<v8::Object>()));
            }
        }
    }
    return out;
}

[[nodiscard]] inline auto FlattenCompiledPackets(v8::Isolate*                             isolate,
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

[[nodiscard]] inline auto IsDirectMediaInput(const std::string_view src) noexcept -> bool {
    if (src.empty() || src.starts_with("http://") || src.starts_with("https://") || src.starts_with("base64://") ||
        src.starts_with("data:") || src.starts_with("file://")) {
        return true;
    }
    std::error_code ec;
    return std::filesystem::exists(Utf8ToPath(src), ec);
}

[[nodiscard]] constexpr auto MapElementTypeToMsgType(const int elementType) noexcept -> int {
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

[[nodiscard]] inline auto ClassifyEmojiType(const std::string_view emojiId) -> Expected<int> {
    std::int64_t parsed = 0;
    if (const auto [ptr, ec] = std::from_chars(emojiId.data(), emojiId.data() + emojiId.size(), parsed);
        ec != std::errc{} || ptr != emojiId.data() + emojiId.size() || parsed < 0) {
        return Unexpected(MakeError(ErrorCategory::Plugin,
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

[[nodiscard]] inline auto QueryExistingTempChatMeta(const std::int32_t chatType, const std::string& peerUid)
        -> Async::Future<ExistingTempChatMeta> {
    auto res = co_await CallKernel<ExistingTempChatMeta>(
            "MsgService",
            "getTempChatInfo",
            [chatType, peerUid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Integer::New(iso, chatType));
                args.emplace_back(V8Str(iso, peerUid));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                ExistingTempChatMeta meta{};
                if (v->IsObject()) {
                    if (const auto infoVal = GetProperty(c, v.As<v8::Object>(), "tmpChatInfo"); infoVal->IsObject()) {
                        const auto infoObj = infoVal.As<v8::Object>();
                        meta.groupCode     = ToUtf8(iso, GetProperty(c, infoObj, "groupCode"));
                        meta.fromNick      = ToUtf8(iso, GetProperty(c, infoObj, "fromNick"));
                        meta.sig           = ExtractV8Bytes(GetProperty(c, infoObj, "sig"));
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

[[nodiscard]] inline auto EnsureTempChatPrepared(CloverNT::Nt::Peer& peer) -> Async::Future<> {
    if (!IsTempChatType(peer.chatType) || peer.peerUid.empty()) {
        peer = SanitizePeerForContact(std::move(peer));
        co_return {};
    }

    std::int64_t fromGroupId = 0;
    if (!peer.guildId.empty()) {
        (void) IsPositiveNumericId(peer.guildId, &fromGroupId);
    }
    peer.guildId.clear();

    auto existing = (co_await QueryExistingTempChatMeta(peer.chatType, peer.peerUid)).value_or(ExistingTempChatMeta{});
    std::string fromGroupCode = fromGroupId > 0 ? std::to_string(fromGroupId) : existing.groupCode;
    if (peer.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Temp) && fromGroupCode.empty()) {
        peer.chatType = 101; // kChatTypeTempVerify when no group context exists
    }
    if (!existing.exists || (fromGroupId > 0 && existing.groupCode != fromGroupCode)) {
        auto self = NtStore::instance().getSelfAccount();
        if (self.uid.empty()) {
            if (auto selfRes = co_await CloverNT::Nt::Client().auth().getSelfInfo(); selfRes) {
                self = *selfRes;
            }
        }
        if (auto prep =
                    co_await CallKernelVoid("MsgService",
                                            "prepareTempChat",
                                            [chatType      = peer.chatType,
                                             peerUid       = peer.peerUid,
                                             fromGroupCode = std::move(fromGroupCode),
                                             nick          = std::move(existing.fromNick),
                                             sig           = std::move(existing.sig),
                                             selfUid = std::move(self.uid)](v8::Isolate*                       iso,
                                                                            const v8::Local<v8::Context>       ctx,
                                                                            std::vector<v8::Local<v8::Value>>& args) {
                                                const auto preInfo = v8::Object::New(iso);
                                                SetPropertyInt(ctx, preInfo, "chatType", chatType);
                                                SetPropertyStr(ctx, preInfo, "peerUid", peerUid);
                                                SetPropertyStr(ctx, preInfo, "fromGroupCode", fromGroupCode);
                                                SetProperty(ctx, preInfo, "sig", MakeV8Uint8Array(iso, sig));
                                                SetPropertyStr(ctx, preInfo, "peerNickname", nick);
                                                SetPropertyStr(ctx, preInfo, "selfUid", selfUid);
                                                SetPropertyStr(ctx, preInfo, "selfPhone", "");
                                                args.emplace_back(preInfo);
                                            });
            !prep) {
            co_return Unexpected(prep.error());
        }
    }
    co_return {};
}

[[nodiscard]] inline auto ResolveAtOrMediaSegment(CloverNT::Nt::MessageSegment& seg) -> Async::Future<> {
    if (auto* at = seg.asIf<CloverNT::Nt::AtSeg>(); at != nullptr && at->uin > 0 && at->uid.empty()) {
        if (auto u = co_await CloverNT::Nt::Client().user().resolveUid(at->uin); u && !u->empty()) {
            at->uid = std::move(*u);
        }
        co_return {};
    }

    std::string* mediaFile = nullptr;
    std::string  src;
    if (auto* img = seg.asIf<CloverNT::Nt::ImageSeg>()) {
        mediaFile = &img->file;
        src       = !img->file.empty() ? img->file : img->url;
    } else if (auto* voice = seg.asIf<CloverNT::Nt::VoiceSeg>()) {
        mediaFile = &voice->file;
        src       = !voice->file.empty() ? voice->file : voice->url;
    } else if (auto* vid = seg.asIf<CloverNT::Nt::VideoSeg>()) {
        mediaFile = &vid->file;
        src       = !vid->file.empty() ? vid->file : vid->url;
    } else if (auto* fl = seg.asIf<CloverNT::Nt::FileSeg>()) {
        mediaFile = &fl->file;
        src       = !fl->file.empty() ? fl->file : fl->url;
    }
    if (mediaFile != nullptr && !src.empty() && !IsDirectMediaInput(src)) {
        auto dl = co_await CloverNT::Nt::Client().richMedia().downloadMediaByToken(src, "");
        if (!dl) {
            co_return Unexpected(dl.error());
        }
        if (dl->path.empty()) {
            co_return Unexpected(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "downloadMediaByToken returned empty local path"));
        }
        *mediaFile = dl->path;
    }
    co_return {};
}

[[nodiscard]] inline auto ResolveBasicOutboundSegments(std::vector<CloverNT::Nt::MessageSegment>& segments)
        -> Async::Future<> {
    for (auto& seg: segments) {
        if (auto r = co_await ResolveAtOrMediaSegment(seg); !r) {
            co_return Unexpected(r.error());
        }
    }
    co_return {};
}

[[nodiscard]] inline auto PrepareOutboundMediaAsync(const std::vector<CloverNT::Nt::MessageSegment>& segments)
        -> Async::Future<std::shared_ptr<Codec::PreparedOutboundMedia>> {
    if (!Codec::HasOutboundMediaSegments(segments)) {
        co_return std::shared_ptr<Codec::PreparedOutboundMedia>{};
    }
    co_return co_await NtSubsystem::IoPool().submit([segs = segments]() { return Codec::PrepareOutboundMedia(segs); });
}

[[nodiscard]] inline auto PrepareMarkdownForward(std::map<std::string, std::string> mdMap) -> Async::Future<> {
    if (mdMap.empty()) {
        co_return {};
    }
    co_return co_await CallKernelVoid("MsgService",
                                      "prepareForward",
                                      [mdMap = std::move(mdMap)](v8::Isolate*                       iso,
                                                                 const v8::Local<v8::Context>       ctx,
                                                                 std::vector<v8::Local<v8::Value>>& args) {
                                          const auto m = v8::Map::New(iso);
                                          for (const auto& [mId, txt]: mdMap) {
                                              (void) m->Set(ctx, V8Str(iso, mId), V8Str(iso, txt));
                                          }
                                          const auto info = v8::Object::New(iso);
                                          SetProperty(ctx, info, "markdownToText", m);
                                          SetPropertyInt(ctx, info, "markdownForwardCount", 1);
                                          args.emplace_back(info);
                                      });
}

struct AnchorOrderParam {
    std::string msgId{"0"};
    std::string msgTime{"0"};
    std::string msgSeq{"0"};
};

[[nodiscard]] inline auto ResolveAnchorOrderParam(const CloverNT::Nt::Peer& peer, const std::string_view anchorMsgId)
        -> Async::Future<AnchorOrderParam> {
    if (anchorMsgId.empty() || anchorMsgId == "0") {
        co_return AnchorOrderParam{};
    }
    if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, anchorMsgId);
        stored && stored->timestamp > 0) {
        co_return AnchorOrderParam{
                .msgId   = stored->msgId,
                .msgTime = std::to_string(stored->timestamp),
                .msgSeq  = std::to_string(stored->msgSeq),
        };
    }
    if (auto fetched = co_await CloverNT::Nt::Client().message().getMessage(peer, std::string{anchorMsgId});
        fetched && *fetched) {
        co_return AnchorOrderParam{
                .msgId   = (*fetched)->msgId,
                .msgTime = std::to_string((*fetched)->timestamp),
                .msgSeq  = std::to_string((*fetched)->msgSeq),
        };
    }
    co_return Unexpected(MakeError(ErrorCategory::General,
                                   CommonErrorCode::NotFound,
                                   "Anchor message not found: " + std::string{anchorMsgId}));
}

[[nodiscard]] inline auto CheckDetailErrMap(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> ctx,
                                            const v8::Local<v8::Value>   val,
                                            const std::string_view       opName) -> Expected<void> {
    if (!val->IsObject()) {
        return {};
    }
    const auto detailMap = GetProperty(ctx, val.As<v8::Object>(), "detailErr");
    if (detailMap.IsEmpty()) {
        return {};
    }
    std::optional<Error> firstErr;
    ForEachV8MapOrObject(isolate, ctx, detailMap, [&](const std::string& msgId, const v8::Local<v8::Value> codeVal) {
        if (firstErr) {
            return;
        }
        if (const auto code = ToInt64(ctx, codeVal, 0); code != 0) {
            firstErr = MakeError(ErrorCategory::General,
                                 CommonErrorCode::OperationFailed,
                                 std::format("{} failed on msgId={} (detailErr={})", opName, msgId, code));
        }
    });
    if (firstErr) {
        return Unexpected(*firstErr);
    }
    return {};
}

} // namespace CloverNT::Core::Nt::MessageDetail
