#include <CloverNT/Core/Nt/Services/MsgServiceInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace MsgDetail;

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

                                ++*idxPtr;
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

auto NtEngineServiceBackend::getMessageByRawId(const std::string msgId)
        -> Async::Future<std::optional<Nt::MessageRecord>> {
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

} // namespace CloverNT::Core::NtEngine
