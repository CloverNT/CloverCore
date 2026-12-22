#include <CloverNT/Core/Nt/Services/MessageServiceInternal.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::MessageDetail;

auto MessageService::prepareTempChat(const std::int64_t groupId,
                                     const std::int64_t userUin,
                                     std::string        peerNickname) const -> Async::Future<> {
    if (userUin <= 0) {
        co_return Unexpected(
                ErrorCategory::Nt, CommonErrorCode::InvalidArgument, "Invalid userUin for prepareTempChat");
    }
    std::string peerUid;
    if (auto resolved = co_await Client().user().resolveUid(userUin); resolved && !resolved->empty()) {
        peerUid = std::move(*resolved);
    }
    if (peerUid.empty() && groupId > 0) {
        if (auto mem = co_await Client().group().getMemberInfo(groupId, userUin, true);
            mem && *mem && !(*mem)->uid.empty()) {
            peerUid = std::move((*mem)->uid);
            if (peerNickname.empty()) {
                peerNickname = !(*mem)->card.empty() ? (*mem)->card : (*mem)->nickname;
            }
        }
    }
    if (peerUid.empty()) {
        co_return Unexpected(
                ErrorCategory::Nt, CommonErrorCode::NotFound, "failed to resolve peerUid for prepareTempChat");
    }

    const std::int32_t chatType =
            groupId > 0 ? static_cast<std::int32_t>(ChatType::Temp) : 101 /* kChatTypeTempVerify */;
    auto existing = (co_await QueryExistingTempChatMeta(chatType, peerUid)).value_or(ExistingTempChatMeta{});
    if (peerNickname.empty()) {
        peerNickname = existing.fromNick;
    }
    std::string fromGroupCode = groupId > 0 ? std::to_string(groupId) : existing.groupCode;

    auto self = NtStore::instance().getSelfAccount();
    if (self.uid.empty()) {
        if (auto selfRes = co_await Client().auth().getSelfInfo(); selfRes) {
            self = *selfRes;
        }
    }

    if (auto r = co_await CallKernelVoid("MsgService",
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
                                             SetPropertyInt(ctx, preInfo, "chatType", chatType);
                                             SetPropertyStr(ctx, preInfo, "peerUid", peerUid);
                                             SetPropertyStr(ctx, preInfo, "fromGroupCode", fromGroupCode);
                                             SetProperty(ctx, preInfo, "sig", MakeV8Uint8Array(iso, sig));
                                             SetPropertyStr(ctx, preInfo, "peerNickname", nick);
                                             SetPropertyStr(ctx, preInfo, "selfUid", selfUid);
                                             SetPropertyStr(ctx, preInfo, "selfPhone", "");
                                             args.emplace_back(preInfo);
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto MessageService::sendPrivateMessage(const std::int64_t userUin, SendableMessage content) const
        -> Async::Future<SendMessageResult> {
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("cannot resolve uid for uin {}", userUin)));
    }
    co_return co_await sendMessage(Peer::privatePeer(*uid), std::move(content));
}

auto MessageService::sendGroupMessage(const std::int64_t groupId, SendableMessage content) const
        -> Async::Future<SendMessageResult> {
    return sendMessage(Peer::groupPeer(std::to_string(groupId)), std::move(content));
}

auto MessageService::sendTempMessage(const std::int64_t groupId,
                                     const std::int64_t userUin,
                                     SendableMessage    content) const -> Async::Future<SendMessageResult> {
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("cannot resolve uid for uin {}", userUin)));
    }
    (void) co_await prepareTempChat(groupId, userUin);
    co_return co_await sendMessage(Peer::tempPeer(*uid, std::to_string(groupId)), std::move(content));
}

auto MessageService::sendMessage(Peer peer, SendableMessage content) const -> Async::Future<SendMessageResult> {
    auto segments = std::move(content).take();
    if (segments.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "cannot send empty message"));
    }

    if (auto prep = co_await EnsureTempChatPrepared(peer); !prep) {
        co_return Unexpected(prep.error());
    }

    if (segments.size() == 1) {
        if (const auto* fwd = segments[0].asIf<ForwardSeg>(); fwd != nullptr && !fwd->nodesJson.empty()) {
            auto nodes = DecodeForwardNodesJson(fwd->nodesJson);
            co_return co_await sendForwardNodes(
                    std::move(peer), std::move(nodes), fwd->prompt, fwd->summary, fwd->source);
        }
    }

    {
        std::size_t forwardCount = 0;
        std::size_t forwardIdx   = 0;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].is<ForwardSeg>()) {
                ++forwardCount;
                forwardIdx = i;
            }
        }
        if (segments.size() > 1 && forwardCount == 1) {
            const auto& fwdSeg = segments[forwardIdx].as<ForwardSeg>();
            if (!fwdSeg.nodesJson.empty() && fwdSeg.prompt.empty() && fwdSeg.summary.empty()) {
                auto                                             nodes     = DecodeForwardNodesJson(fwdSeg.nodesJson);
                bool                                             allNative = !nodes.empty();
                std::optional<Peer>                              srcPeer;
                std::vector<std::pair<std::string, std::string>> nativeItems;
                std::map<std::string, std::string>               mdMap;

                for (const auto& nd: nodes) {
                    std::string resolvedId = nd.msgId;
                    Peer        ndPeer     = peer;
                    if (nd.messageId != 0) {
                        if (const auto st = NtStore::instance().lookupMessageById(nd.messageId)) {
                            resolvedId = st->msgId;
                            ndPeer     = Peer{.chatType = st->chatType, .peerUid = st->peerUid};
                        }
                    } else if (!nd.msgId.empty()) {
                        if (const auto st = NtStore::instance().lookupMessageByRawMsgId(nd.msgId)) {
                            resolvedId = st->msgId;
                            ndPeer     = Peer{.chatType = st->chatType, .peerUid = st->peerUid};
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
                            if (const auto* md = s.asIf<MarkdownSeg>(); md != nullptr && !md->content.empty()) {
                                mdMap[resolvedId] += md->content;
                            }
                        }
                    }
                    nativeItems.emplace_back(std::move(resolvedId), std::move(showName));
                }

                if (allNative && srcPeer && nativeItems.size() == nodes.size()) {
                    std::vector<MessageSegment> commentSegs;
                    commentSegs.reserve(segments.size() - 1);
                    for (std::size_t i = 0; i < segments.size(); ++i) {
                        if (i != forwardIdx) {
                            commentSegs.push_back(segments[i]);
                        }
                    }
                    if (auto r = co_await ResolveBasicOutboundSegments(commentSegs); !r) {
                        co_return Unexpected(r.error());
                    }
                    if (auto prep = co_await PrepareMarkdownForward(std::move(mdMap)); !prep) {
                        co_return Unexpected(prep.error());
                    }
                    auto preparedMediaRes = co_await PrepareOutboundMediaAsync(commentSegs);
                    if (!preparedMediaRes) {
                        co_return Unexpected(preparedMediaRes.error());
                    }
                    co_return co_await NtSessionBridge::instance().runAsync<SendMessageResult>(
                            [src           = SanitizePeerForContact(*srcPeer),
                             dst           = peer,
                             items         = std::move(nativeItems),
                             commentSegs   = std::move(commentSegs),
                             preparedMedia = std::move(*preparedMediaRes)](v8::Isolate*                             iso,
                                                                           const v8::Local<v8::Context>             ctx,
                                                                           const Async::Promise<SendMessageResult>& p) {
                                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                                if (msgSvc.IsEmpty()) {
                                    p.reject(MakeError(ErrorCategory::Plugin,
                                                       CommonErrorCode::InvalidState,
                                                       "MsgService unavailable"));
                                    return;
                                }
                                auto pkts =
                                        Codec::CompileOutboundPackets(iso, ctx, dst, commentSegs, preparedMedia.get());
                                if (!pkts) {
                                    p.reject(pkts.error());
                                    return;
                                }
                                const auto commentElems = FlattenCompiledPackets(iso, ctx, *pkts);
                                const auto infoArr      = v8::Array::New(iso, static_cast<int>(items.size()));
                                for (std::uint32_t i = 0; i < items.size(); ++i) {
                                    const auto itemObj = v8::Object::New(iso);
                                    SetPropertyStr(ctx, itemObj, "msgId", items[i].first);
                                    if (!items[i].second.empty()) {
                                        SetPropertyStr(ctx, itemObj, "senderShowName", items[i].second);
                                    }
                                    (void) infoArr->Set(ctx, i, itemObj);
                                }
                                auto waitFut = NtEventRouter::instance().awaitAddedSendMsg(
                                        iso, ctx, dst.chatType, dst.peerUid, 10000);
                                UiTelemetrySimulator::instance().beforeSelectorOrForward(iso, ctx);
                                v8::Local<v8::Value> args[5] = {
                                        infoArr,
                                        MakeV8Peer(iso, ctx, src),
                                        MakeV8Peer(iso, ctx, dst),
                                        commentElems,
                                        v8::Map::New(iso),
                                };
                                const auto res = CallMethod(ctx, msgSvc, "multiForwardMsgWithComment", args);
                                if (!res) {
                                    UiTelemetrySimulator::instance().afterSelectorOrForward(iso, ctx);
                                    NtEventRouter::instance().cancelAddedSendMsg(
                                            dst.chatType, dst.peerUid, res.error());
                                    p.reject(res.error());
                                    return;
                                }
                                AttachV8PromiseContinuation(
                                        iso,
                                        ctx,
                                        *res,
                                        [iso, dst, waitFut = std::move(waitFut), p](
                                                const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                            UiTelemetrySimulator::instance().afterSelectorOrForward(iso, c);
                                            if (auto ok = CheckNtCallResult(iso, c, v, "multiForwardMsgWithComment");
                                                !ok) {
                                                NtEventRouter::instance().cancelAddedSendMsg(
                                                        dst.chatType, dst.peerUid, ok.error());
                                                p.reject(ok.error());
                                                return;
                                            }
                                            waitFut.then([dst, p](Expected<MessageRecord> evRes) mutable {
                                                if (evRes) {
                                                    auto fwdId = ExtractForwardResIdFromRecord(*evRes);
                                                    if (!fwdId.empty()) {
                                                        NtStore::instance().recordForwardResId(fwdId, evRes->messageId);
                                                    }
                                                    p.resolve(SendMessageResult{
                                                            .messageId    = evRes->messageId,
                                                            .msgId        = evRes->msgId,
                                                            .msgSeq       = evRes->msgSeq,
                                                            .timestamp    = evRes->timestamp > 0 ? evRes->timestamp
                                                                                                 : NowUnixSeconds(),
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
                                                UiTelemetrySimulator::instance().afterSelectorOrForward(iso, c);
                                            }
                                            const auto err = MakeError(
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
        if (auto* rep = seg.asIf<ReplySeg>();
            rep != nullptr && (rep->messageId > 0 || !rep->msgId.empty() || rep->msgSeq > 0) &&
            (rep->senderUid.empty() || rep->msgSeq <= 0 || rep->text.empty() || rep->msgId.empty())) {
            std::optional<MessageRecord> refRec;
            if (rep->messageId > 0) {
                if (auto byId = co_await getMessageById(rep->messageId); byId && *byId) {
                    refRec = std::move(*byId);
                }
            }
            if (!refRec && !rep->msgId.empty()) {
                if (auto byPeer = co_await getMessage(peer, rep->msgId); byPeer && *byPeer) {
                    refRec = std::move(*byPeer);
                }
            }
            if (!refRec && rep->msgSeq > 0) {
                if (auto bySeq = co_await getSingleMessageBySeq(peer, rep->msgSeq); bySeq && *bySeq) {
                    refRec = std::move(*bySeq);
                }
            }
            if (refRec) {
                if (rep->msgSeq <= 0 && refRec->msgSeq > 0) {
                    rep->msgSeq = refRec->msgSeq;
                }
                if (rep->senderUin <= 0) {
                    rep->senderUin = refRec->senderUin;
                }
                if (rep->senderUid.empty()) {
                    rep->senderUid = refRec->senderUid;
                }
                if (rep->text.empty()) {
                    rep->text = refRec->rawText;
                }
                rep->msgId = refRec->msgId;
            }
        } else if (const auto* contact = seg.asIf<ContactSeg>()) {
            if (contact->id <= 0) {
                co_return Unexpected(MakeError(ErrorCategory::Plugin,
                                               CommonErrorCode::InvalidArgument,
                                               "contact segment requires positive target uin/groupId"));
            }
            auto arkRes = contact->contactType == "group"
                                  ? co_await Client().group().getShareCardArkJson(contact->id)
                                  : co_await Client().friends().getShareCardArkJson(contact->id);
            if (!arkRes) {
                co_return Unexpected(arkRes.error());
            }
            if (arkRes->empty()) {
                co_return Unexpected(MakeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "Kernel returned empty share card Ark JSON"));
            }
            seg = ToSegment(JsonSeg{.data = std::move(*arkRes)});
        } else if (auto* fwd = seg.asIf<ForwardSeg>()) {
            if (!fwd->resId.empty()) {
                fallbackForwardResId = fwd->resId;
            }
            if (!fwd->nodesJson.empty()) {
                auto nodes  = DecodeForwardNodesJson(fwd->nodesJson);
                auto arkRes = co_await Protocol::UploadAndBuildMultiForwardArk(
                        peer, std::move(nodes), fwd->prompt, fwd->summary, fwd->source);
                if (!arkRes) {
                    co_return Unexpected(arkRes.error());
                }
                fallbackForwardResId = arkRes->resId;
                fwd->resId           = arkRes->resId;
                fwd->arkJson         = std::move(arkRes->arkJson);
            }
        } else if (const auto* js = seg.asIf<JsonSeg>()) {
            if (auto r = ExtractForwardResIdFromArk(js->data); !r.empty()) {
                fallbackForwardResId = std::move(r);
            }
        } else if (auto r = co_await ResolveAtOrMediaSegment(seg); !r) {
            co_return Unexpected(r.error());
        }
    }

    auto preparedMediaRes = co_await PrepareOutboundMediaAsync(segments);
    if (!preparedMediaRes) {
        co_return Unexpected(preparedMediaRes.error());
    }

    co_return co_await NtSessionBridge::instance().runAsync<SendMessageResult>([peer     = std::move(peer),
                                                                                segments = std::move(segments),
                                                                                preparedMedia =
                                                                                        std::move(*preparedMediaRes),
                                                                                fallbackForwardResId = std::move(
                                                                                        fallbackForwardResId)](
                                                                                       v8::Isolate*                 iso,
                                                                                       const v8::Local<v8::Context> ctx,
                                                                                       Async::Promise<SendMessageResult>
                                                                                               p) {
        if (const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService"); msgSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
            return;
        }

        auto packets = Codec::CompileOutboundPackets(iso, ctx, peer, segments, preparedMedia.get());
        if (!packets) {
            p.reject(packets.error());
            return;
        }
        if (packets->empty()) {
            p.reject(MakeError(
                    ErrorCategory::General, CommonErrorCode::InvalidArgument, "message compiled to 0 elements"));
            return;
        }

        UiTelemetrySimulator::instance().beforeSendMessage(iso, ctx, peer.chatType, peer.peerUid);

        const auto v8Peer  = MakeV8Peer(iso, ctx, peer);
        const auto attrMap = v8::Map::New(iso);

        auto idxPtr         = std::make_shared<std::size_t>(0);
        auto globalPkts     = std::make_shared<std::vector<v8::Global<v8::Array>>>();
        auto packetFwdResId = std::make_shared<std::vector<std::string>>();
        globalPkts->reserve(packets->size());
        packetFwdResId->reserve(packets->size());
        for (const auto& arr: *packets) {
            auto pktResId = ExtractForwardResIdFromV8Packet(iso, ctx, arr);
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
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService lost"));
                return;
            }
            const auto curIdx   = *idxPtr;
            const auto msgIdRes = GenerateMsgId(iso, c, msgSvc, peer.chatType);
            if (!msgIdRes) {
                releaseJsHandles();
                p.reject(msgIdRes.error());
                return;
            }
            const auto&          msgId    = *msgIdRes;
            const auto           pktResId = (*packetFwdResId)[curIdx];
            v8::Local<v8::Value> args[4]  = {
                    V8Str(iso, msgId),
                    v8PeerGlobal->Get(iso),
                    (*globalPkts)[curIdx].Get(iso),
                    attrMapGlobal->Get(iso),
            };
            auto callRes = CallMethod(c, msgSvc, "sendMsg", args);
            if (!callRes) {
                releaseJsHandles();
                p.reject(callRes.error());
                return;
            }
            AttachV8PromiseContinuation(
                    iso,
                    c,
                    *callRes,
                    [iso, peer, pktResId, msgId, idxPtr, globalPkts, v8PeerGlobal, sendNext, releaseJsHandles, p](
                            const v8::Local<v8::Context> c2, const v8::Local<v8::Value> v) mutable {
                        if (auto ok = CheckNtCallResult(iso, c2, v, "sendMsg"); !ok) {
                            releaseJsHandles();
                            p.reject(ok.error());
                            return;
                        }

                        std::int64_t groupId = 0;
                        if (peer.chatType == 2) {
                            (void) IsPositiveNumericId(peer.peerUid, &groupId);
                        }
                        const auto self    = NtStore::instance().getSelfAccount();
                        const auto now     = NowUnixSeconds();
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
                        UiTelemetrySimulator::instance().afterSendMessage(iso, c2, peer.chatType, peer.peerUid);

                        auto resolveFallback = [peer, pktResId, msgId, shortId, now, p]() mutable {
                            const auto stored = NtStore::instance().lookupMessageByRawMsgId(msgId);
                            p.resolve(SendMessageResult{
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
                                MakeV8StringArray(iso, c2, ids),
                        };
                        auto qRes = CallMethod(c2, ms2, "getMsgsByMsgId", qArgs);
                        if (!qRes) {
                            resolveFallback();
                            return;
                        }
                        AttachV8PromiseContinuation(
                                iso,
                                c2,
                                *qRes,
                                [iso, peer, pktResId, msgId, resolveFallback, p](
                                        const v8::Local<v8::Context> c3, const v8::Local<v8::Value> qv) mutable {
                                    if (CheckNtCallResult(iso, c3, qv, "getMsgsByMsgId")) {
                                        if (const auto list = ExtractMessageRecordList(iso, c3, qv); !list.empty()) {
                                            const auto& rec   = list[0];
                                            auto        fwdId = ExtractForwardResIdFromRecord(rec);
                                            if (fwdId.empty()) {
                                                fwdId = pktResId;
                                            }
                                            if (!fwdId.empty()) {
                                                NtStore::instance().recordForwardResId(fwdId, rec.messageId);
                                            }
                                            p.resolve(SendMessageResult{
                                                    .messageId = rec.messageId,
                                                    .msgId     = !rec.msgId.empty() ? rec.msgId : msgId,
                                                    .msgSeq    = rec.msgSeq,
                                                    .timestamp = rec.timestamp > 0 ? rec.timestamp : NowUnixSeconds(),
                                                    .chatType  = rec.chatType != 0 ? rec.chatType : peer.chatType,
                                                    .peerUid   = !rec.peerUid.empty() ? rec.peerUid : peer.peerUid,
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
                        p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    });
        };
        (*sendNext)();
    });
}

auto MessageService::recallMessage(Peer peer, std::string msgId) const -> Async::Future<> {
    peer  = SanitizePeerForContact(std::move(peer));
    msgId = ResolveRawMsgId(peer, msgId);
    return CallKernelVoid("MsgService",
                          "recallMsg",
                          [peer = std::move(peer), msgId = std::move(msgId)](v8::Isolate*                       iso,
                                                                             const v8::Local<v8::Context>       ctx,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                              const std::array ids = {msgId};
                              args.emplace_back(MakeV8Peer(iso, ctx, peer));
                              args.emplace_back(MakeV8StringArray(iso, ctx, ids));
                          });
}

auto MessageService::recallMessageById(const std::int32_t messageId) const -> Async::Future<> {
    const auto stored = NtStore::instance().lookupMessageById(messageId);
    if (!stored) {
        return Async::Future<>::rejected(MakeError(
                ErrorCategory::General, CommonErrorCode::NotFound, std::format("messageId {} not found", messageId)));
    }
    return recallMessage(Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
}

auto MessageService::recallMessageByRawId(std::string msgId) const -> Async::Future<> {
    if (const auto stored = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
        return recallMessage(Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
    }
    std::int64_t maybeShort = 0;
    if (IsPositiveNumericId(msgId, &maybeShort) && maybeShort <= std::numeric_limits<std::int32_t>::max()) {
        return recallMessageById(static_cast<std::int32_t>(maybeShort));
    }
    return Async::Future<>::rejected(
            MakeError(ErrorCategory::General, CommonErrorCode::NotFound, std::format("msgId {} not found", msgId)));
}

auto MessageService::deleteMessages(Peer peer, std::vector<std::string> msgIds) const -> Async::Future<> {
    if (msgIds.empty()) {
        return Async::Future<>::resolved();
    }
    peer = SanitizePeerForContact(std::move(peer));
    for (auto& id: msgIds) {
        id = ResolveRawMsgId(peer, id);
    }
    return CallKernelVoid(
            "MsgService",
            "deleteMsg",
            [peer = std::move(peer), msgIds = std::move(msgIds)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(MakeV8StringArray(iso, ctx, msgIds));
            });
}

auto MessageService::getMessage(Peer peer, std::string msgId) const -> Async::Future<std::optional<MessageRecord>> {
    if (msgId.empty() || msgId == "0") {
        return Async::Future<std::optional<MessageRecord>>::resolved(std::nullopt);
    }
    peer  = SanitizePeerForContact(std::move(peer));
    msgId = ResolveRawMsgId(peer, msgId);
    return CallKernel<std::optional<MessageRecord>>(
            "MsgService",
            "getMsgsByMsgId",
            [peer = std::move(peer), msgId = std::move(msgId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array ids = {msgId};
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(MakeV8StringArray(iso, ctx, ids));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c,
               const v8::Local<v8::Value>   v) -> std::optional<MessageRecord> {
                if (auto list = ExtractMessageRecordList(iso, c, v); !list.empty()) {
                    return std::move(list[0]);
                }
                return std::nullopt;
            });
}

auto MessageService::getMessageById(const std::int32_t messageId) const -> Async::Future<std::optional<MessageRecord>> {
    const auto stored = NtStore::instance().lookupMessageById(messageId);
    if (!stored) {
        return Async::Future<std::optional<MessageRecord>>::resolved(std::nullopt);
    }
    return getMessage(Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
}

auto MessageService::getMessageByRawId(std::string msgId) const -> Async::Future<std::optional<MessageRecord>> {
    if (const auto stored = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
        return getMessage(Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId);
    }
    std::int64_t maybeShort = 0;
    if (IsPositiveNumericId(msgId, &maybeShort) && maybeShort <= std::numeric_limits<std::int32_t>::max()) {
        return getMessageById(static_cast<std::int32_t>(maybeShort));
    }
    return Async::Future<std::optional<MessageRecord>>::resolved(std::nullopt);
}

auto MessageService::getSingleMessageBySeq(Peer peer, const std::int64_t msgSeq) const
        -> Async::Future<std::optional<MessageRecord>> {
    if (msgSeq <= 0) {
        return Async::Future<std::optional<MessageRecord>>::resolved(std::nullopt);
    }
    peer = SanitizePeerForContact(std::move(peer));
    return CallKernel<std::optional<MessageRecord>>(
            "MsgService",
            "getSingleMsg",
            [peer = std::move(peer),
             msgSeq](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(V8Str(iso, std::to_string(msgSeq)));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> std::optional<MessageRecord> {
                if (auto list = ExtractMessageRecordList(iso, ctx, val); !list.empty()) {
                    return std::move(list[0]);
                }
                return std::nullopt;
            });
}

auto MessageService::getHistoryMessages(Peer peer, std::string anchorMsgId, const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    peer        = SanitizePeerForContact(std::move(peer));
    anchorMsgId = anchorMsgId.empty() ? "0" : ResolveRawMsgId(peer, anchorMsgId);
    return CallKernel<std::vector<MessageRecord>>(
            "MsgService",
            "getMsgsIncludeSelf",
            [peer = std::move(peer), anchor = std::move(anchorMsgId), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(V8Str(iso, anchor.empty() ? "0" : anchor));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, true));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ExtractMessageRecordList(iso, ctx, val);
            });
}

auto MessageService::getMessagesBySeqAndCount(Peer               peer,
                                              const std::int64_t startMsgSeq,
                                              const std::int32_t count,
                                              const bool         queryDown,
                                              const bool         includeDeleted) const
        -> Async::Future<std::vector<MessageRecord>> {
    peer = SanitizePeerForContact(std::move(peer));
    return CallKernel<std::vector<MessageRecord>>(
            "MsgService",
            "getMsgsBySeqAndCount",
            [peer = std::move(peer), startMsgSeq, count, queryDown, includeDeleted](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(V8Str(iso, std::to_string(startMsgSeq)));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, !queryDown));
                args.emplace_back(v8::Boolean::New(iso, includeDeleted));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ExtractMessageRecordList(iso, ctx, val);
            });
}

auto MessageService::getGroupHistoryMessages(const std::int64_t groupId,
                                             const std::int64_t startMsgSeq,
                                             const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    const auto peer = Peer::groupPeer(std::to_string(groupId));
    if (startMsgSeq <= 0) {
        return getHistoryMessages(peer, "0", count);
    }
    return getMessagesBySeqAndCount(peer, startMsgSeq, count, /*queryDown=*/false, /*includeDeleted=*/false);
}

auto MessageService::getFriendHistoryMessages(const std::int64_t userUin,
                                              std::string        anchorMsgId,
                                              const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return std::vector<MessageRecord>{};
    }
    co_return co_await getHistoryMessages(Peer::privatePeer(*uid), std::move(anchorMsgId), count);
}

auto MessageService::queryPicOrVideoMessages(Peer peer, std::string anchorMsgId, const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    peer           = SanitizePeerForContact(std::move(peer));
    auto anchorRes = co_await ResolveAnchorOrderParam(peer, anchorMsgId);
    if (!anchorRes) {
        co_return Unexpected(anchorRes.error());
    }

    auto res = co_await CallKernel<std::vector<MessageRecord>>(
            "MsgService",
            "queryPicOrVideoMsgsDesktop",
            [peer = std::move(peer), anchor = std::move(*anchorRes), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto curMsg = v8::Object::New(iso);
                SetPropertyStr(ctx, curMsg, "msgId", anchor.msgId);
                SetPropertyStr(ctx, curMsg, "msgTime", anchor.msgTime);
                SetPropertyStr(ctx, curMsg, "msgSeq", anchor.msgSeq);
                args.emplace_back(MakeV8ChatInfo(iso, ctx, peer));
                args.emplace_back(curMsg);
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
                args.emplace_back(v8::Boolean::New(iso, false));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ExtractMessageRecordList(iso, ctx, val);
            });
    if (!res) {
        co_return Unexpected(res.error());
    }
    co_return std::move(*res);
}

auto MessageService::queryFileMessages(Peer peer, std::string anchorMsgId, const std::int32_t count) const
        -> Async::Future<std::vector<MessageRecord>> {
    peer           = SanitizePeerForContact(std::move(peer));
    auto anchorRes = co_await ResolveAnchorOrderParam(peer, anchorMsgId);
    if (!anchorRes) {
        co_return Unexpected(anchorRes.error());
    }

    auto res = co_await CallKernel<std::vector<MessageRecord>>(
            "MsgService",
            "queryMsgsWithFilterEx",
            [peer = std::move(peer), anchor = std::move(*anchorRes), count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                static constexpr std::array kFileTypes = {3 /* kFile */, 21 /* kOnlineFile */, 27 /* kOnlineFolder */};
                const auto                  typeArr    = v8::Array::New(iso, kFileTypes.size());
                for (std::uint32_t i = 0; i < kFileTypes.size(); ++i) {
                    const auto filterObj = v8::Object::New(iso);
                    SetPropertyInt(ctx, filterObj, "type", kFileTypes[i]);
                    SetProperty(ctx, filterObj, "subType", v8::Array::New(iso, 0));
                    (void) typeArr->Set(ctx, i, filterObj);
                }

                const auto params = v8::Object::New(iso);
                SetProperty(ctx, params, "chatInfo", MakeV8ChatInfo(iso, ctx, peer));
                SetProperty(ctx, params, "filterMsgType", typeArr);
                SetProperty(ctx, params, "filterSendersUid", v8::Array::New(iso, 0));
                SetPropertyStr(ctx, params, "filterMsgFromTime", "0");
                SetPropertyStr(ctx, params, "filterMsgToTime", "0");
                SetPropertyInt(ctx, params, "pageLimit", count > 0 ? count : 20);
                SetPropertyBool(ctx, params, "isReverseOrder", false);
                SetPropertyBool(ctx, params, "isIncludeCurrent", false);
                SetProperty(ctx, params, "filterSubsAndRemind", v8::Array::New(iso, 0));

                args.emplace_back(V8Str(iso, anchor.msgId));
                args.emplace_back(V8Str(iso, anchor.msgTime));
                args.emplace_back(V8Str(iso, anchor.msgSeq));
                args.emplace_back(params);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ExtractMessageRecordList(iso, ctx, val);
            });
    if (!res) {
        co_return Unexpected(res.error());
    }
    co_return std::move(*res);
}

auto MessageService::queryFirstMsgSeq(Peer peer, const std::int64_t timestampSec) const -> Async::Future<std::int64_t> {
    peer                     = SanitizePeerForContact(std::move(peer));
    const auto normalizedSec = timestampSec >= 10'000'000'000LL ? timestampSec / 1000LL : timestampSec;
    return CallKernel<std::int64_t>(
            "MsgService",
            "queryFirstMsgSeq",
            [peer = std::move(peer), normalizedSec](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(V8Str(iso, std::to_string(normalizedSec)));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    return ToInt64(ctx, GetProperty(ctx, val.As<v8::Object>(), "msgSeq"), 0);
                }
                return std::int64_t{0};
            });
}

auto MessageService::setDraft(Peer peer, SendableMessage content) const -> Async::Future<> {
    peer          = SanitizePeerForContact(std::move(peer));
    auto segments = std::move(content).take();
    if (segments.empty()) {
        co_return co_await deleteDraft(std::move(peer));
    }

    if (auto r = co_await ResolveBasicOutboundSegments(segments); !r) {
        co_return Unexpected(r.error());
    }

    auto preparedMediaRes = co_await PrepareOutboundMediaAsync(segments);
    if (!preparedMediaRes) {
        co_return Unexpected(preparedMediaRes.error());
    }

    auto res = co_await NtSessionBridge::instance().runAsync<void>(
            [peer = std::move(peer), segments = std::move(segments), preparedMedia = std::move(*preparedMediaRes)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }
                auto pkts = Codec::CompileOutboundPackets(iso, ctx, peer, segments, preparedMedia.get());
                if (!pkts) {
                    p.reject(pkts.error());
                    return;
                }
                const auto           elems   = FlattenCompiledPackets(iso, ctx, *pkts);
                v8::Local<v8::Value> args[2] = {MakeV8Peer(iso, ctx, peer), elems};
                const auto           r       = CallMethod(ctx, msgSvc, "setDraft", args);
                if (!r) {
                    p.reject(r.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *r,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "setDraft"); !ok) {
                                p.reject(ok.error());
                            } else {
                                p.resolve();
                            }
                        },
                        [p](const std::string& err) mutable {
                            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    co_return res;
}

auto MessageService::getDraft(Peer peer) const -> Async::Future<std::string> {
    peer = SanitizePeerForContact(std::move(peer));
    return CallKernel<std::string>(
            "MsgService",
            "getDraft",
            [peer](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
            },
            [peer](v8::Isolate*                 iso,
                   const v8::Local<v8::Context> ctx,
                   const v8::Local<v8::Value>   val) -> Expected<std::string> {
                if (!val->IsObject()) {
                    return std::string{};
                }
                const auto o   = val.As<v8::Object>();
                const auto res = ToInt32(ctx, GetProperty(ctx, o, "result"), 0);
                if (res == 4) {
                    return std::string{};
                }
                if (res != 0) {
                    const auto errMsg = ToUtf8(iso, GetProperty(ctx, o, "errMsg"));
                    return Unexpected(MakeError(ErrorCategory::General,
                                                CommonErrorCode::OperationFailed,
                                                std::format("getDraft failed (result={}): {}", res, errMsg)));
                }
                const auto elems = GetProperty(ctx, o, "msgElements");
                if (!elems->IsArray() || elems.As<v8::Array>()->Length() == 0) {
                    return std::string{};
                }
                const auto fakeMsg = v8::Object::New(iso);
                SetPropertyInt(ctx, fakeMsg, "chatType", peer.chatType);
                SetPropertyStr(ctx, fakeMsg, "peerUid", peer.peerUid);
                SetProperty(ctx, fakeMsg, "elements", elems);
                return Codec::HydrateMessageRecord(iso, ctx, fakeMsg, false).rawText;
            },
            false);
}

auto MessageService::deleteDraft(Peer peer) const -> Async::Future<> {
    peer = SanitizePeerForContact(std::move(peer));
    return CallKernelVoid("MsgService",
                          "deleteDraft",
                          [peer = std::move(peer)](v8::Isolate*                       iso,
                                                   const v8::Local<v8::Context>       ctx,
                                                   std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(MakeV8Peer(iso, ctx, peer));
                          });
}

} // namespace CloverNT::Nt
