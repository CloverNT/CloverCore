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

#include <array>
#include <filesystem>
#include <format>
#include <memory>
#include <system_error>
#include <utility>

namespace CloverNT::Core::NtEngine {

namespace {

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

    [[nodiscard]] auto generateMsgId(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const v8::Local<v8::Object>  msgSvc,
                                     const std::int32_t           chatType) -> std::string {
        std::int64_t serverMs = 0;
        if (const auto msfSvc = resolveKernelService(isolate, ctx, "MSFService"); !msfSvc.IsEmpty()) {
            if (const auto stRes = callMethod(ctx, msfSvc, "getServerTime"); stRes && !stRes->IsEmpty()) {
                serverMs = toInt64(ctx, *stRes, 0);
                if (serverMs > 0 && serverMs < 10'000'000'000LL) {
                    serverMs *= 1000LL;
                }
            }
        }
        if (serverMs <= 0) {
            serverMs = nowEpochMillis();
        }
        v8::Local<v8::Value> args[2] = {
                v8::Integer::New(isolate, chatType),
                v8Str(isolate, std::to_string(serverMs)),
        };
        if (const auto res = callMethod(ctx, msgSvc, "generateMsgUniqueId", args); res && (*res)->IsString()) {
            if (const auto id = toUtf8(isolate, *res); !id.empty()) {
                return id;
            }
        }
        return "0";
    }

    [[nodiscard]] auto extractMessageRecordList(v8::Isolate*                 isolate,
                                                const v8::Local<v8::Context> ctx,
                                                const v8::Local<v8::Value>   val) -> std::vector<Nt::MessageRecord> {
        std::vector<Nt::MessageRecord> out;
        if (val.IsEmpty() || !val->IsObject()) {
            return out;
        }
        auto listVal = getProp(ctx, val.As<v8::Object>(), "msgList");
        if (!listVal->IsArray() && val->IsArray()) {
            listVal = val;
        }
        if (listVal->IsArray()) {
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

    [[nodiscard]] auto isDirectMediaInput(const std::string_view src) noexcept -> bool {
        if (src.empty() || src.starts_with("http://") || src.starts_with("https://") || src.starts_with("base64://") ||
            src.starts_with("data:") || src.starts_with("file://")) {
            return true;
        }
        std::error_code ec;
        return std::filesystem::exists(std::filesystem::path{src}, ec);
    }

} // namespace

auto NtEngineServiceBackend::prepareTempChat(const std::int64_t groupId,
                                             const std::int64_t userUin,
                                             std::string        peerNickname) -> Async::Future<void> {
    std::string peerUid;
    if (userUin > 0) {
        if (auto resolved = co_await resolveUid(userUin); resolved && !resolved->empty()) {
            peerUid = std::move(*resolved);
        }
    }
    if (peerUid.empty()) {
        throw std::runtime_error("failed to resolve peerUid for prepareTempChat");
    }
    const auto self = NtStore::instance().getSelfAccount();
    if (auto r = co_await callKernelVoid(
                "MsgService",
                "prepareTempChat",
                [groupId, peerUid = std::move(peerUid), nick = std::move(peerNickname), selfUid = self.uid](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto preInfo = v8::Object::New(iso);
                    setPropInt(ctx, preInfo, "chatType", static_cast<std::int32_t>(Nt::ChatType::Temp));
                    setPropStr(ctx, preInfo, "peerUid", peerUid);
                    setPropStr(ctx, preInfo, "fromGroupCode", groupId > 0 ? std::to_string(groupId) : "");
                    setProp(ctx, preInfo, "sig", makeV8Uint8Array(iso, {}));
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

    if (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp) && !peer.peerUid.empty()) {
        std::int64_t fromGroupId = 0;
        if (!peer.guildId.empty()) {
            try {
                fromGroupId = std::stoll(peer.guildId);
            } catch (...) {}
        }
        const auto self = NtStore::instance().getSelfAccount();
        (void) co_await callKernelVoid(
                "MsgService",
                "prepareTempChat",
                [fromGroupId, peerUid = peer.peerUid, selfUid = self.uid](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto preInfo = v8::Object::New(iso);
                    setPropInt(ctx, preInfo, "chatType", static_cast<std::int32_t>(Nt::ChatType::Temp));
                    setPropStr(ctx, preInfo, "peerUid", peerUid);
                    setPropStr(ctx, preInfo, "fromGroupCode", fromGroupId > 0 ? std::to_string(fromGroupId) : "");
                    setProp(ctx, preInfo, "sig", makeV8Uint8Array(iso, {}));
                    setPropStr(ctx, preInfo, "peerNickname", "");
                    setPropStr(ctx, preInfo, "selfUid", selfUid);
                    setPropStr(ctx, preInfo, "selfPhone", "");
                    args.emplace_back(preInfo);
                },
                false);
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

    std::string knownForwardResId;
    for (auto& seg: segments) {
        if (seg.type == "at" && seg.uin && *seg.uin > 0 && (!seg.uid || seg.uid->empty())) {
            if (auto resolvedUid = co_await resolveUid(*seg.uin); resolvedUid && !resolvedUid->empty()) {
                seg.uid = std::move(*resolvedUid);
            }
        } else if (seg.type == "reply" && seg.id && !seg.id->empty() && seg.size.value_or(0) == 0) {
            std::optional<Nt::MessageRecord> refRec;
            try {
                const auto parsed = std::stoll(*seg.id);
                if (parsed > 0 && parsed <= INT32_MAX) {
                    if (auto byId = co_await getMessageById(static_cast<std::int32_t>(parsed)); byId && *byId) {
                        refRec = std::move(*byId);
                    }
                }
            } catch (...) {}
            if (!refRec) {
                if (auto byPeer = co_await getMessage(peer, *seg.id); byPeer && *byPeer) {
                    refRec = std::move(*byPeer);
                }
            }
            if (refRec) {
                seg.size = refRec->msgSeq;
                seg.uin  = refRec->senderUin;
                seg.uid  = refRec->senderUid;
                seg.text = refRec->rawText;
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
            if (idNum > 0) {
                auto arkRes = contactType == "group" ? co_await getGroupShareCardArkJson(idNum)
                                                     : co_await getFriendShareCardArkJson(idNum);
                if (arkRes && !arkRes->empty()) {
                    seg.type = "json";
                    seg.text = std::move(*arkRes);
                }
            }
        } else if (seg.type == "image" || seg.type == "record" || seg.type == "video" || seg.type == "file") {
            const auto src = seg.file.value_or(seg.url.value_or(""));
            if (!src.empty() && !isDirectMediaInput(src)) {
                if (auto dl = co_await downloadMediaByToken(src, ""); dl && !dl->path.empty()) {
                    seg.file = dl->path;
                }
            }
        } else if (seg.type == "forward") {
            if (seg.id && !seg.id->empty()) {
                knownForwardResId = *seg.id;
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
                    knownForwardResId = std::move(arkRes->resId);
                    seg.text          = std::move(arkRes->arkJson);
                }
            }
        } else if (seg.type == "json" && seg.text) {
            if (auto r = extractForwardResIdFromArk(*seg.text); !r.empty()) {
                knownForwardResId = std::move(r);
            }
        }
    }

    co_return co_await NtSessionBridge::instance().runAsync<Nt::SendMessageResult>(
            [peer = std::move(peer), segments = std::move(segments), knownForwardResId = std::move(knownForwardResId)](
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

                auto idxPtr     = std::make_shared<std::size_t>(0);
                auto globalPkts = std::make_shared<std::vector<v8::Global<v8::Array>>>();
                globalPkts->reserve(packets->size());
                for (const auto& arr: *packets) {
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
                             knownForwardResId,
                             idxPtr,
                             globalPkts,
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
                    const auto           curIdx  = *idxPtr;
                    const std::string    msgId   = generateMsgId(iso, c, msgSvc, peer.chatType);
                    v8::Local<v8::Value> args[4] = {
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
                             knownForwardResId,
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
                                ++(*idxPtr);
                                if (*idxPtr < globalPkts->size()) {
                                    (*sendNext)();
                                    return;
                                }
                                const auto v8PeerLocal = v8PeerGlobal->Get(iso);
                                releaseJsHandles();
                                O3Controller::instance().afterSendMessage(iso, c2, peer.chatType, peer.peerUid);

                                auto resolveFallback = [&]() {
                                    const auto   now     = nowUnixSeconds();
                                    std::int64_t groupId = 0;
                                    if (peer.chatType == 2) {
                                        try {
                                            groupId = std::stoll(peer.peerUid);
                                        } catch (...) {}
                                    }
                                    const auto self    = NtStore::instance().getSelfAccount();
                                    const auto shortId = NtStore::instance().internMessage(
                                            peer.chatType, peer.peerUid, groupId, msgId, 0, 0, self.uin, self.uid, now);
                                    if (!knownForwardResId.empty()) {
                                        NtStore::instance().recordForwardResId(knownForwardResId, shortId);
                                    }
                                    const auto stored = NtStore::instance().lookupMessageById(shortId);
                                    p.resolve(Nt::SendMessageResult{
                                            .messageId    = shortId,
                                            .msgId        = msgId,
                                            .msgSeq       = stored ? stored->msgSeq : 0,
                                            .timestamp    = stored && stored->timestamp > 0 ? stored->timestamp : now,
                                            .chatType     = peer.chatType,
                                            .peerUid      = peer.peerUid,
                                            .forwardResId = knownForwardResId,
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
                                        [iso, peer, knownForwardResId, msgId, p](v8::Local<v8::Context> c3,
                                                                                 v8::Local<v8::Value>   qv) mutable {
                                            if (const auto list = extractMessageRecordList(iso, c3, qv);
                                                !list.empty()) {
                                                const auto& rec   = list[0];
                                                auto        fwdId = extractForwardResIdFromRecord(rec);
                                                if (fwdId.empty()) {
                                                    fwdId = knownForwardResId;
                                                }
                                                if (!fwdId.empty()) {
                                                    NtStore::instance().recordForwardResId(fwdId, rec.messageId);
                                                }
                                                p.resolve(Nt::SendMessageResult{
                                                        .messageId = rec.messageId,
                                                        .msgId     = !rec.msgId.empty() ? rec.msgId : msgId,
                                                        .msgSeq    = rec.msgSeq,
                                                        .timestamp =
                                                                rec.timestamp > 0 ? rec.timestamp : nowUnixSeconds(),
                                                        .chatType = rec.chatType != 0 ? rec.chatType : peer.chatType,
                                                        .peerUid  = !rec.peerUid.empty() ? rec.peerUid : peer.peerUid,
                                                        .forwardResId = std::move(fwdId),
                                                });
                                                return;
                                            }
                                            const auto   now     = nowUnixSeconds();
                                            std::int64_t groupId = 0;
                                            if (peer.chatType == 2) {
                                                try {
                                                    groupId = std::stoll(peer.peerUid);
                                                } catch (...) {}
                                            }
                                            const auto self    = NtStore::instance().getSelfAccount();
                                            const auto shortId = NtStore::instance().internMessage(peer.chatType,
                                                                                                   peer.peerUid,
                                                                                                   groupId,
                                                                                                   msgId,
                                                                                                   0,
                                                                                                   0,
                                                                                                   self.uin,
                                                                                                   self.uid,
                                                                                                   now);
                                            if (!knownForwardResId.empty()) {
                                                NtStore::instance().recordForwardResId(knownForwardResId, shortId);
                                            }
                                            p.resolve(Nt::SendMessageResult{
                                                    .messageId    = shortId,
                                                    .msgId        = msgId,
                                                    .msgSeq       = 0,
                                                    .timestamp    = now,
                                                    .chatType     = peer.chatType,
                                                    .peerUid      = peer.peerUid,
                                                    .forwardResId = knownForwardResId,
                                            });
                                        },
                                        [peer, knownForwardResId, msgId, p](const std::string&) mutable {
                                            const auto   now     = nowUnixSeconds();
                                            std::int64_t groupId = 0;
                                            if (peer.chatType == 2) {
                                                try {
                                                    groupId = std::stoll(peer.peerUid);
                                                } catch (...) {}
                                            }
                                            const auto self    = NtStore::instance().getSelfAccount();
                                            const auto shortId = NtStore::instance().internMessage(peer.chatType,
                                                                                                   peer.peerUid,
                                                                                                   groupId,
                                                                                                   msgId,
                                                                                                   0,
                                                                                                   0,
                                                                                                   self.uin,
                                                                                                   self.uid,
                                                                                                   now);
                                            p.resolve(Nt::SendMessageResult{
                                                    .messageId    = shortId,
                                                    .msgId        = msgId,
                                                    .msgSeq       = 0,
                                                    .timestamp    = now,
                                                    .chatType     = peer.chatType,
                                                    .peerUid      = peer.peerUid,
                                                    .forwardResId = knownForwardResId,
                                            });
                                        });
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                };
                (*sendNext)();
            });
}

auto NtEngineServiceBackend::recallMessage(Nt::Peer peer, std::string msgId) -> Async::Future<void> {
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
    try {
        if (const auto maybeShort = std::stoll(msgId); maybeShort > 0 && maybeShort <= INT32_MAX) {
            return recallMessageById(static_cast<std::int32_t>(maybeShort));
        }
    } catch (...) {}
    return Async::Future<void>::rejected(
            makeError(ErrorCategory::General, CommonErrorCode::NotFound, std::format("msgId {} not found", msgId)));
}

auto NtEngineServiceBackend::deleteMessages(Nt::Peer peer, std::vector<std::string> msgIds) -> Async::Future<void> {
    if (msgIds.empty()) {
        return Async::Future<void>::resolved();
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
    return NtSessionBridge::instance().runAsync<std::optional<Nt::MessageRecord>>(
            [peer  = std::move(peer),
             msgId = std::move(msgId)](v8::Isolate*                                            iso,
                                       const v8::Local<v8::Context>                            ctx,
                                       const Async::Promise<std::optional<Nt::MessageRecord>>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.resolve(std::nullopt);
                    return;
                }
                const std::array     ids     = {msgId};
                v8::Local<v8::Value> args[2] = {makeV8Peer(iso, ctx, peer), makeV8StringArray(iso, ctx, ids)};
                const auto           res     = callMethod(ctx, msgSvc, "getMsgsByMsgId", args);
                if (!res) {
                    p.resolve(std::nullopt);
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                            auto list = extractMessageRecordList(iso, c, v);
                            if (!list.empty()) {
                                p.resolve(std::move(list[0]));
                            } else {
                                p.resolve(std::nullopt);
                            }
                        },
                        [p](const std::string&) mutable { p.resolve(std::nullopt); });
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
    try {
        if (const auto maybeShort = std::stoll(msgId); maybeShort > 0 && maybeShort <= INT32_MAX) {
            return getMessageById(static_cast<std::int32_t>(maybeShort));
        }
    } catch (...) {}
    return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
}

auto NtEngineServiceBackend::getSingleMessageBySeq(Nt::Peer peer, const std::int64_t msgSeq)
        -> Async::Future<std::optional<Nt::MessageRecord>> {
    auto res = co_await callKernel<std::optional<Nt::MessageRecord>>(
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
            },
            false);
    co_return res ? std::move(*res) : std::optional<Nt::MessageRecord>{};
}

auto NtEngineServiceBackend::getHistoryMessages(Nt::Peer peer, std::string anchorMsgId, const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    const auto res = co_await callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "getMsgsIncludeSelf",
            [peer = std::move(peer), anchor = std::move(anchorMsgId), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, anchor.empty() ? "0" : anchor));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, true));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            },
            false);
    co_return res.value_or(std::vector<Nt::MessageRecord>{});
}

auto NtEngineServiceBackend::getMessagesBySeqAndCount(Nt::Peer           peer,
                                                      const std::int64_t startMsgSeq,
                                                      const std::int32_t count,
                                                      const bool         queryDown,
                                                      const bool         includeDeleted)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    auto res = co_await callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "getMsgsBySeqAndCount",
            [peer = std::move(peer), startMsgSeq, count, queryDown, includeDeleted](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, std::to_string(startMsgSeq)));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, queryDown));
                args.emplace_back(v8::Boolean::New(iso, includeDeleted));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            },
            false);
    co_return res.value_or(std::vector<Nt::MessageRecord>{});
}

auto NtEngineServiceBackend::getGroupHistoryMessages(const std::int64_t groupId,
                                                     const std::int64_t startMsgSeq,
                                                     const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    const auto peer = Nt::Peer::groupPeer(std::to_string(groupId));
    if (startMsgSeq <= 0) {
        return getHistoryMessages(peer, "0", count);
    }
    return getMessagesBySeqAndCount(peer, startMsgSeq, count, true, true);
}

auto NtEngineServiceBackend::queryPicOrVideoMessages(Nt::Peer peer, std::string anchorMsgId, const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    const auto stored = anchorMsgId.empty()
                                ? std::optional<StoredMessageRef>{}
                                : NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, anchorMsgId);
    const std::string msgId   = anchorMsgId.empty() ? "0" : std::move(anchorMsgId);
    const std::string msgTime = stored ? std::to_string(stored->timestamp) : "0";
    const std::string msgSeq  = stored ? std::to_string(stored->msgSeq) : "0";

    auto res = co_await callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "queryPicOrVideoMsgsDesktop",
            [peer = std::move(peer), msgId, msgTime, msgSeq, count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto curMsg = v8::Object::New(iso);
                setPropStr(ctx, curMsg, "msgId", msgId);
                setPropStr(ctx, curMsg, "msgTime", msgTime);
                setPropStr(ctx, curMsg, "msgSeq", msgSeq);
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(curMsg);
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, true));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            },
            false);
    co_return res.value_or(std::vector<Nt::MessageRecord>{});
}

auto NtEngineServiceBackend::queryFileMessages(Nt::Peer peer, std::string anchorMsgId, const std::int32_t count)
        -> Async::Future<std::vector<Nt::MessageRecord>> {
    const auto stored = anchorMsgId.empty()
                                ? std::optional<StoredMessageRef>{}
                                : NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, anchorMsgId);
    const std::string msgId   = anchorMsgId.empty() ? "0" : std::move(anchorMsgId);
    const std::string msgTime = stored ? std::to_string(stored->timestamp) : "0";
    const std::string msgSeq  = stored ? std::to_string(stored->msgSeq) : "0";

    auto res = co_await callKernel<std::vector<Nt::MessageRecord>>(
            "MsgService",
            "queryFileMsgsDesktop",
            [peer = std::move(peer), msgId, msgTime, msgSeq, count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto params = v8::Object::New(iso);
                setProp(ctx, params, "chatInfo", makeV8Peer(iso, ctx, peer));
                setProp(ctx, params, "filterSendersUid", v8::Array::New(iso, 0));
                setPropStr(ctx, params, "startTime", "0");
                setPropStr(ctx, params, "endTime", "0");
                setPropInt(ctx, params, "pageLimit", count > 0 ? count : 20);
                args.emplace_back(v8Str(iso, msgId));
                args.emplace_back(v8Str(iso, msgTime));
                args.emplace_back(v8Str(iso, msgSeq));
                args.emplace_back(params);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return extractMessageRecordList(iso, ctx, val);
            },
            false);
    co_return res.value_or(std::vector<Nt::MessageRecord>{});
}

auto NtEngineServiceBackend::queryFirstMsgSeq(Nt::Peer peer, const std::int64_t timestampSec)
        -> Async::Future<std::int64_t> {
    return callKernel<std::int64_t>(
            "MsgService",
            "queryFirstMsgSeq",
            [peer = std::move(peer), timestampSec](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, std::to_string(timestampSec)));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    return toInt64(ctx, getProp(ctx, val.As<v8::Object>(), "msgSeq"), 0);
                }
                return toInt64(ctx, val, 0);
            });
}

auto NtEngineServiceBackend::setDraft(Nt::Peer peer, std::vector<Nt::MessageSegment> segments) -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [peer = std::move(peer), segments = std::move(segments)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }
                v8::Local<v8::Array> elems = v8::Array::New(iso, 0);
                if (!segments.empty()) {
                    auto pkts = Codec::compileOutboundPackets(iso, ctx, peer, segments);
                    if (!pkts) {
                        p.reject(pkts.error());
                        return;
                    }
                    if (!pkts->empty()) {
                        elems = (*pkts)[0];
                    }
                }
                v8::Local<v8::Value> args[2] = {makeV8Peer(iso, ctx, peer), elems};
                auto                 res     = callMethod(ctx, msgSvc, "setDraft", args);
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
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
}

auto NtEngineServiceBackend::getDraft(Nt::Peer peer) -> Async::Future<std::string> {
    return callKernel<std::string>(
            "MsgService",
            "getDraft",
            [peer = std::move(peer)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return v8ToJson(iso, ctx, val).dump();
            },
            false);
}

auto NtEngineServiceBackend::deleteDraft(Nt::Peer peer) -> Async::Future<void> {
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
    return NtSessionBridge::instance().runAsync<void>([srcPeer = std::move(srcPeer),
                                                       dstPeer = std::move(dstPeer),
                                                       msgIds  = std::move(msgIds),
                                                       comment = std::move(comment)](v8::Isolate*                 iso,
                                                                                     const v8::Local<v8::Context> ctx,
                                                                                     const Async::Promise<>&      p) {
        const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
        if (msgSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService missing"));
            return;
        }
        v8::Local<v8::Array> commentElems = v8::Array::New(iso, 0);
        if (!comment.empty()) {
            if (const auto pkts = Codec::compileOutboundPackets(iso, ctx, dstPeer, comment); pkts && !pkts->empty()) {
                commentElems = (*pkts)[0];
            }
        }
        O3Controller::instance().beforeSelectorOrForward(iso, ctx);
        const auto idsArr     = makeV8StringArray(iso, ctx, msgIds);
        const auto targetsArr = v8::Array::New(iso, 1);
        (void) targetsArr->Set(ctx, 0, makeV8Peer(iso, ctx, dstPeer));
        const auto           attrMap = v8::Map::New(iso);
        v8::Local<v8::Value> args[5] = {idsArr, makeV8Peer(iso, ctx, srcPeer), targetsArr, commentElems, attrMap};
        auto                 res     = callMethod(ctx, msgSvc, "forwardMsgWithComment", args);
        if (!res) {
            O3Controller::instance().afterSelectorOrForward(iso, ctx);
            p.reject(res.error());
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *res,
                [iso, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                    O3Controller::instance().afterSelectorOrForward(iso, c);
                    if (auto ok = checkNtCallResult(iso, c, v, "forwardMsgWithComment"); !ok) {
                        p.reject(ok.error());
                    } else {
                        p.resolve();
                    }
                },
                [iso, p](const std::string& err) mutable {
                    if (const auto c = iso->GetCurrentContext(); !c.IsEmpty()) {
                        O3Controller::instance().afterSelectorOrForward(iso, c);
                    }
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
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

    bool                    allNativeRefs = prompt.empty() && summary.empty() && source.empty();
    std::optional<Nt::Peer> srcPeer;
    std::vector<std::pair<std::string, std::string>> nativeItems;
    std::vector<std::pair<std::string, std::string>> markdownMap;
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
                if (senderUin <= 0)
                    senderUin = (*fetched)->senderUin;
                if (senderUid.empty())
                    senderUid = (*fetched)->senderUid;
                if (senderName.empty()) {
                    senderName = !(*fetched)->senderCard.empty() ? (*fetched)->senderCard : (*fetched)->senderName;
                }
                if (timestamp <= 0)
                    timestamp = (*fetched)->timestamp;
                for (const auto& seg: (*fetched)->segments) {
                    if (seg.type == "markdown" && seg.text && !seg.text->empty()) {
                        markdownMap.emplace_back(resolvedMsgId, *seg.text);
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
            (void) co_await callKernelVoid(
                    "MsgService",
                    "prepareForward",
                    [mdList = std::move(markdownMap)](v8::Isolate*                       iso,
                                                      const v8::Local<v8::Context>       ctx,
                                                      std::vector<v8::Local<v8::Value>>& args) {
                        const auto mdMap = v8::Map::New(iso);
                        for (const auto& [mId, txt]: mdList) {
                            (void) mdMap->Set(ctx, v8Str(iso, mId), v8Str(iso, txt));
                        }
                        const auto info = v8::Object::New(iso);
                        setProp(ctx, info, "markdownToText", mdMap);
                        setPropInt(ctx, info, "markdownForwardCount", static_cast<std::int64_t>(mdList.size()));
                        args.emplace_back(info);
                    },
                    false);
        }

        auto nativeOk = co_await NtSessionBridge::instance().runAsync<Nt::SendMessageResult>(
                [src = *srcPeer, dst = peer, items = std::move(nativeItems)](
                        v8::Isolate*                                 iso,
                        const v8::Local<v8::Context>                 ctx,
                        const Async::Promise<Nt::SendMessageResult>& p) {
                    const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                    if (msgSvc.IsEmpty()) {
                        p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService missing"));
                        return;
                    }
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
                        p.reject(res.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *res,
                            [iso, dst, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                                O3Controller::instance().afterSelectorOrForward(iso, c);
                                if (auto ok = checkNtCallResult(iso, c, v, "multiForwardMsg"); !ok) {
                                    p.reject(ok.error());
                                    return;
                                }
                                const auto ms2 = NtSessionBridge::instance().getService(iso, c, "getMsgService");
                                if (ms2.IsEmpty()) {
                                    p.reject(makeError(
                                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService lost"));
                                    return;
                                }
                                v8::Local<v8::Value> qArgs[4] = {
                                        makeV8Peer(iso, c, dst),
                                        v8Str(iso, "0"),
                                        v8::Integer::New(iso, 1),
                                        v8::Boolean::New(iso, true),
                                };
                                auto qRes = callMethod(c, ms2, "getMsgsIncludeSelf", qArgs);
                                if (!qRes) {
                                    p.reject(qRes.error());
                                    return;
                                }
                                attachV8PromiseContinuation(
                                        iso,
                                        c,
                                        *qRes,
                                        [iso, dst, p](v8::Local<v8::Context> c2, v8::Local<v8::Value> qv) mutable {
                                            auto list = extractMessageRecordList(iso, c2, qv);
                                            if (!list.empty()) {
                                                auto& rec   = list[0];
                                                auto  fwdId = extractForwardResIdFromRecord(rec);
                                                if (!fwdId.empty()) {
                                                    NtStore::instance().recordForwardResId(fwdId, rec.messageId);
                                                }
                                                p.resolve(Nt::SendMessageResult{
                                                        .messageId = rec.messageId,
                                                        .msgId     = rec.msgId,
                                                        .msgSeq    = rec.msgSeq,
                                                        .timestamp =
                                                                rec.timestamp > 0 ? rec.timestamp : nowUnixSeconds(),
                                                        .chatType     = dst.chatType,
                                                        .peerUid      = dst.peerUid,
                                                        .forwardResId = std::move(fwdId),
                                                });
                                                return;
                                            }
                                            p.reject(
                                                    makeError(ErrorCategory::General,
                                                              CommonErrorCode::NotFound,
                                                              "multiForwardMsg sent message record not yet available"));
                                        },
                                        [p](const std::string& err) mutable {
                                            p.reject(makeError(
                                                    ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                                        });
                            },
                            [iso, p](const std::string& err) mutable {
                                if (const auto c = iso->GetCurrentContext(); !c.IsEmpty()) {
                                    O3Controller::instance().afterSelectorOrForward(iso, c);
                                }
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                });
        if (nativeOk) {
            co_return std::move(*nativeOk);
        }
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
    return NtSessionBridge::instance().runAsync<std::vector<Nt::ForwardMessageItem>>(
            [resId = std::move(resId)](v8::Isolate*                                               iso,
                                       v8::Local<v8::Context>                                     ctx,
                                       const Async::Promise<std::vector<Nt::ForwardMessageItem>>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.resolve({});
                    return;
                }
                const auto  self      = NtStore::instance().getSelfAccount();
                Nt::Peer    contact   = Nt::Peer::privatePeer(self.uid);
                std::string rootMsgId = resId;

                if (const auto byRes = NtStore::instance().lookupMessageByForwardResId(resId)) {
                    contact   = Nt::Peer{.chatType = byRes->chatType, .peerUid = byRes->peerUid};
                    rootMsgId = byRes->msgId;
                } else if (const auto byRaw = NtStore::instance().lookupMessageByRawMsgId(resId)) {
                    contact   = Nt::Peer{.chatType = byRaw->chatType, .peerUid = byRaw->peerUid};
                    rootMsgId = byRaw->msgId;
                } else {
                    try {
                        const auto maybeShort = std::stoll(resId);
                        if (maybeShort > 0 && maybeShort <= INT32_MAX) {
                            if (const auto byId =
                                        NtStore::instance().lookupMessageById(static_cast<std::int32_t>(maybeShort))) {
                                contact   = Nt::Peer{.chatType = byId->chatType, .peerUid = byId->peerUid};
                                rootMsgId = byId->msgId;
                            }
                        }
                    } catch (...) {}
                }

                v8::Local<v8::Value> args[3] = {
                        makeV8Peer(iso, ctx, contact),
                        v8Str(iso, rootMsgId),
                        v8Str(iso, rootMsgId),
                };
                auto res = callMethod(ctx, msgSvc, "getMultiMsg", args);
                if (!res) {
                    p.resolve({});
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                            auto                                recs = extractMessageRecordList(iso, c, v);
                            std::vector<Nt::ForwardMessageItem> out;
                            out.reserve(recs.size());
                            for (auto& rec: recs) {
                                out.push_back(Nt::ForwardMessageItem{
                                        .msgId      = std::move(rec.msgId),
                                        .msgSeq     = rec.msgSeq,
                                        .timestamp  = rec.timestamp,
                                        .senderUin  = rec.senderUin,
                                        .senderUid  = std::move(rec.senderUid),
                                        .senderName = !rec.senderCard.empty() ? std::move(rec.senderCard)
                                                                              : std::move(rec.senderName),
                                        .rawText    = std::move(rec.rawText),
                                        .segments   = std::move(rec.segments),
                                });
                            }
                            p.resolve(std::move(out));
                        },
                        [p](const std::string&) mutable { p.resolve({}); });
            });
}

auto NtEngineServiceBackend::fetchLongMsg(Nt::Peer peer, std::string msgId) -> Async::Future<void> {
    return callKernelVoid("MsgService",
                          "fetchLongMsg",
                          [peer = std::move(peer), msgId = std::move(msgId)](v8::Isolate*                       iso,
                                                                             const v8::Local<v8::Context>       ctx,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8Peer(iso, ctx, peer));
                              args.emplace_back(v8Str(iso, msgId));
                          });
}

auto NtEngineServiceBackend::addLocalRecordMessage(Nt::Peer peer, std::vector<Nt::MessageSegment> segments)
        -> Async::Future<void> {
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
        if (pkts->empty() || (*pkts)[0]->Length() == 0) {
            p.reject(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty local message"));
            return;
        }
        v8::Local<v8::Value> firstElem;
        (void) (*pkts)[0]->Get(ctx, 0).ToLocal(&firstElem);
        const auto           attrMap = v8::Map::New(iso);
        v8::Local<v8::Value> args[5] = {
                makeV8Peer(iso, ctx, peer),
                v8::Integer::New(iso, 2),
                firstElem,
                attrMap,
                v8::Boolean::New(iso, false),
        };
        auto res = callMethod(ctx, msgSvc, "addLocalRecordMsg", args);
        if (!res) {
            p.reject(res.error());
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *res,
                [iso, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                    if (auto ok = checkNtCallResult(iso, c, v, "addLocalRecordMsg"); !ok) {
                        p.reject(ok.error());
                    } else {
                        p.resolve();
                    }
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto NtEngineServiceBackend::setEmojiLike(Nt::Peer peer, std::string msgId, std::string emojiId, const bool set)
        -> Async::Future<void> {
    std::int64_t msgSeq = 0;
    if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
        msgSeq = stored->msgSeq;
    } else if (const auto byRaw = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
        msgSeq = byRaw->msgSeq;
    }
    if (msgSeq <= 0) {
        if (auto rec = co_await getMessage(peer, msgId); rec && *rec && (*rec)->msgSeq > 0) {
            msgSeq = (*rec)->msgSeq;
        }
    }
    if (msgSeq <= 0) {
        try {
            msgSeq = std::stoll(msgId);
        } catch (...) {}
    }
    if (msgSeq <= 0) {
        throw std::runtime_error("msgSeq not found for setEmojiLike");
    }

    if (auto r = co_await callKernelVoid(
                "MsgService",
                "setMsgEmojiLikes",
                [peer = std::move(peer), msgSeq, emojiId = std::move(emojiId), set](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    int emojiNum = 0;
                    try {
                        emojiNum = std::stoi(emojiId);
                    } catch (...) {}
                    const int emojiType = (emojiNum > 999) ? 2 : 1; // 1=QQ face, 2=Unicode codepoint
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
    auto listRes = co_await callKernel<std::vector<Nt::EmojiLikeUserInfo>>(
            "MsgService",
            "getMsgEmojiLikesList",
            [peer = std::move(peer), msgSeq, emojiId = std::move(emojiId), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                int emojiNum = 0;
                try {
                    emojiNum = std::stoi(emojiId);
                } catch (...) {}
                const int emojiType = (emojiNum > 999) ? 2 : 1;
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, std::to_string(msgSeq)));
                args.emplace_back(v8Str(iso, emojiId));
                args.emplace_back(v8Str(iso, std::to_string(emojiType)));
                args.emplace_back(v8Str(iso, ""));
                args.emplace_back(v8::Boolean::New(iso, true));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 50));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> val) {
                std::vector<Nt::EmojiLikeUserInfo> out;
                if (!val->IsObject()) {
                    return out;
                }
                const auto arrVal = getProp(ctx, val.As<v8::Object>(), "emojiLikesList");
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                            continue;
                        const auto io  = item.As<v8::Object>();
                        auto       uid = toUtf8(iso, getProp(ctx, io, "tinyId"));
                        if (uid.empty()) {
                            uid = toUtf8(iso, getProp(ctx, io, "uid"));
                        }
                        std::int64_t uin = toInt64(ctx, getProp(ctx, io, "uin"), 0);
                        if (uin == 0 && !uid.empty()) {
                            try {
                                uin = std::stoll(uid);
                            } catch (...) {
                                uin = resolveUinFromKernelSync(iso, ctx, uid);
                            }
                        }
                        out.push_back(Nt::EmojiLikeUserInfo{
                                .uid       = std::move(uid),
                                .uin       = uin,
                                .nickName  = toUtf8(iso, getProp(ctx, io, "nickName")),
                                .emojiId   = toUtf8(iso, getProp(ctx, io, "emojiId")),
                                .emojiType = toInt32(ctx, getProp(ctx, io, "emojiType"), 1),
                        });
                    }
                }
                return out;
            });
    co_return listRes.value_or(std::vector<Nt::EmojiLikeUserInfo>{});
}

auto NtEngineServiceBackend::markPeerRead(Nt::Peer peer) -> Async::Future<void> {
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
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return;
    }
    (void) co_await callKernelVoid(
            "MsgService",
            "sendShowInputStatusReq",
            [uid = *uid, typing](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Integer::New(iso, 1));
                args.emplace_back(v8::Integer::New(iso, typing ? 1 : 2));
                args.emplace_back(v8Str(iso, uid));
            },
            false);
}

auto NtEngineServiceBackend::translateVoiceToText(Nt::Peer peer, std::string msgId) -> Async::Future<std::string> {
    co_return co_await NtSessionBridge::instance().runAsync<std::string>(
            [peer = std::move(peer), msgId = std::move(msgId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.resolve(std::string{});
                    return;
                }
                const std::array     ids        = {msgId};
                v8::Local<v8::Value> getArgs[2] = {makeV8Peer(iso, ctx, peer), makeV8StringArray(iso, ctx, ids)};
                auto                 rawRes     = callMethod(ctx, msgSvc, "getMsgsByMsgId", getArgs);
                if (!rawRes) {
                    p.resolve(std::string{});
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *rawRes,
                        [iso, peer, msgId, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                            const auto msgSvc2 = NtSessionBridge::instance().getService(iso, c, "getMsgService");
                            if (!v->IsObject() || msgSvc2.IsEmpty()) {
                                p.resolve(std::string{});
                                return;
                            }
                            const auto listVal = getProp(c, v.As<v8::Object>(), "msgList");
                            if (!listVal->IsArray() || listVal.As<v8::Array>()->Length() == 0) {
                                p.resolve(std::string{});
                                return;
                            }
                            v8::Local<v8::Value> rawMsgVal;
                            if (!listVal.As<v8::Array>()->Get(c, 0).ToLocal(&rawMsgVal) || !rawMsgVal->IsObject()) {
                                p.resolve(std::string{});
                                return;
                            }
                            const auto elems = getProp(c, rawMsgVal.As<v8::Object>(), "elements");
                            if (!elems->IsArray()) {
                                p.resolve(std::string{});
                                return;
                            }
                            const auto           elArr = elems.As<v8::Array>();
                            v8::Local<v8::Value> pttElem;
                            for (std::uint32_t i = 0; i < elArr->Length(); ++i) {
                                v8::Local<v8::Value> elVal;
                                if (!elArr->Get(c, i).ToLocal(&elVal) || !elVal->IsObject())
                                    continue;
                                if (const auto elObj = elVal.As<v8::Object>();
                                    toInt32(c, getProp(c, elObj, "elementType")) == 4) {
                                    if (const auto sub = getProp(c, elObj, "pttElement"); sub->IsObject()) {
                                        if (const auto existing = toUtf8(iso, getProp(c, sub.As<v8::Object>(), "text"));
                                            !existing.empty()) {
                                            p.resolve(existing);
                                            return;
                                        }
                                    }
                                    pttElem = elVal;
                                    break;
                                }
                            }
                            if (pttElem.IsEmpty()) {
                                p.resolve(std::string{});
                                return;
                            }

                            auto waitFut = NtEventRouter::instance().awaitPttTextTranslation(iso, c, msgId);
                            v8::Local<v8::Value> sttArgs[3] = {v8Str(iso, msgId), makeV8Peer(iso, c, peer), pttElem};
                            if (auto sttRes = callMethod(c, msgSvc2, "translatePtt2Text", sttArgs); !sttRes) {
                                p.resolve(std::string{});
                                return;
                            }
                            std::move(waitFut).then([p](const Expected<std::string>& res) mutable {
                                p.resolve(res.value_or(std::string{}));
                            });
                        },
                        [p](const std::string&) mutable { p.resolve(std::string{}); });
            });
}

auto NtEngineServiceBackend::fetchUrlInfo(std::vector<std::string> urls)
        -> Async::Future<std::vector<Nt::UrlPreviewInfo>> {
    if (urls.empty()) {
        co_return std::vector<Nt::UrlPreviewInfo>{};
    }
    auto res = co_await callKernel<std::vector<Nt::UrlPreviewInfo>>(
            "MsgService",
            "checkMsgWithUrl",
            [urls](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto info = v8::Object::New(iso);
                setProp(ctx, info, "urls", makeV8StringArray(iso, ctx, urls));
                setPropStr(ctx, info, "qqPfTo", "qq_builtin");
                args.emplace_back(info);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, v8::Local<v8::Value> val) {
                std::vector<Nt::UrlPreviewInfo> out;
                if (!val->IsObject()) {
                    return out;
                }
                const auto arrVal = getProp(ctx, val.As<v8::Object>(), "checkUrlsResult");
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                            continue;
                        const auto io      = item.As<v8::Object>();
                        const auto origUrl = toUtf8(iso, getProp(ctx, io, "url"));
                        const auto jumpUrl = toUtf8(iso, getProp(ctx, io, "jumpUrl"));
                        out.push_back(Nt::UrlPreviewInfo{
                                .url      = origUrl,
                                .title    = toUtf8(iso, getProp(ctx, io, "wordingTitle")),
                                .summary  = !jumpUrl.empty() ? jumpUrl : toUtf8(iso, getProp(ctx, io, "wording")),
                                .imageUrl = toUtf8(iso, getProp(ctx, io, "iconUrl")),
                                .siteName = toUtf8(iso, getProp(ctx, io, "strSource")),
                        });
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::UrlPreviewInfo>{});
}

} // namespace CloverNT::Core::NtEngine
