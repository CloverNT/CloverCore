#include <CloverNT/Core/Nt/Services/MsgServiceInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace MsgDetail;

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
        if (const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService"); msgSvc.IsEmpty()) {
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
                        ++*idxPtr;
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
    const bool isGuild     = peer.chatType == 4;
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
                                if (const auto subObj = sub.As<v8::Object>();
                                    toInt32(c, getProp(c, subObj, "translateStatus"), 0) == 2) {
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
