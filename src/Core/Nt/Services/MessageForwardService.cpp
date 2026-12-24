#include <CloverNT/Core/Nt/Services/MessageServiceInternal.hpp>

#include <Alka/Js/Value.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::MessageDetail;

namespace {

    [[nodiscard]] auto RecordsToForwardItems(std::vector<MessageRecord> recs) -> std::vector<ForwardMessageItem> {
        std::vector<ForwardMessageItem> out;
        out.reserve(recs.size());
        for (auto& rec: recs) {
            out.push_back(ForwardMessageItem{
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
    }

    struct AddLocalRecordState final : std::enable_shared_from_this<AddLocalRecordState> {
        v8::Isolate*             iso{};
        Peer                     peer;
        Async::Promise<>         promise;
        std::vector<Alka::Value> elements;
        std::size_t              index{0};

        void step(const v8::Local<v8::Context> c) {
            const auto msgSvc = NtSessionBridge::instance().getService(iso, c, "getMsgService");
            if (msgSvc.IsEmpty()) {
                promise.reject(
                        MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                return;
            }
            const auto elemVal = elements[index].local(iso);
            if (elemVal.IsEmpty() || !elemVal->IsObject()) {
                promise.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "QQNT session stopped"));
                return;
            }
            const auto           elemLocal = elemVal.As<v8::Object>();
            const int            elType    = ToInt32(c, GetProperty(c, elemLocal, "elementType"), 1);
            const int            msgType   = MapElementTypeToMsgType(elType);
            v8::Local<v8::Value> args[5]   = {
                    MakeV8Peer(iso, c, peer),
                    v8::Integer::New(iso, msgType),
                    elemLocal,
                    v8::Map::New(iso),
                    v8::Boolean::New(iso, false),
            };
            const auto res = CallMethod(c, msgSvc, "addLocalRecordMsg", args);
            if (!res) {
                promise.reject(res.error());
                return;
            }
            AttachV8PromiseContinuation(
                    iso,
                    c,
                    *res,
                    [self = shared_from_this()](const v8::Local<v8::Context> c2, const v8::Local<v8::Value> v) {
                        if (const auto ok = CheckNtCallResult(self->iso, c2, v, "addLocalRecordMsg"); !ok) {
                            self->promise.reject(ok.error());
                            return;
                        }
                        ++self->index;
                        if (self->index < self->elements.size()) {
                            self->step(c2);
                        } else {
                            self->elements.clear();
                            self->promise.resolve();
                        }
                    },
                    [promise = promise](const std::string& err) {
                        promise.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    });
        }
    };

} // namespace

auto MessageService::forwardMessageWithComment(Peer                     srcPeer,
                                               Peer                     dstPeer,
                                               std::vector<std::string> msgIds,
                                               SendableMessage          comment) const -> Async::Future<> {
    if (msgIds.empty()) {
        co_return Unexpected(MakeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "msgIds cannot be empty for forward"));
    }
    srcPeer = SanitizePeerForContact(std::move(srcPeer));
    if (auto prep = co_await EnsureTempChatPrepared(dstPeer); !prep) {
        co_return Unexpected(prep.error());
    }

    std::map<std::string, std::string> mdMap;
    for (const auto& id: msgIds) {
        if (auto rec = co_await getMessage(srcPeer, id); rec && *rec) {
            for (const auto& s: (*rec)->segments) {
                if (const auto* md = s.asIf<MarkdownSeg>(); md != nullptr && !md->content.empty()) {
                    mdMap[id] += md->content;
                }
            }
        }
    }
    if (auto prep = co_await PrepareMarkdownForward(std::move(mdMap)); !prep) {
        co_return Unexpected(prep.error());
    }

    auto commentSegs = std::move(comment).take();
    if (auto r = co_await ResolveBasicOutboundSegments(commentSegs); !r) {
        co_return Unexpected(r.error());
    }

    auto preparedMediaRes = co_await PrepareOutboundMediaAsync(commentSegs);
    if (!preparedMediaRes) {
        co_return Unexpected(preparedMediaRes.error());
    }

    auto res = co_await NtSessionBridge::instance().runAsync<void>(
            [srcPeer       = std::move(srcPeer),
             dstPeer       = std::move(dstPeer),
             msgIds        = std::move(msgIds),
             comment       = std::move(commentSegs),
             preparedMedia = std::move(*preparedMediaRes)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService missing"));
                    return;
                }

                const bool           hasComment   = !comment.empty();
                v8::Local<v8::Array> commentElems = v8::Array::New(iso, 0);
                if (hasComment) {
                    auto pkts = Codec::CompileOutboundPackets(iso, ctx, dstPeer, comment, preparedMedia.get());
                    if (!pkts) {
                        p.reject(pkts.error());
                        return;
                    }
                    commentElems = FlattenCompiledPackets(iso, ctx, *pkts);
                }

                UiTelemetrySimulator::instance().beforeSelectorOrForward(iso, ctx);
                const auto idsArr     = MakeV8StringArray(iso, ctx, msgIds);
                const auto targetsArr = v8::Array::New(iso, 1);
                (void) targetsArr->Set(ctx, 0, MakeV8Peer(iso, ctx, dstPeer));
                const auto attrMap = v8::Map::New(iso);

                const std::string_view            method = hasComment ? "forwardMsgWithComment" : "forwardMsg";
                std::vector<v8::Local<v8::Value>> args;
                args.reserve(hasComment ? 5 : 4);
                args.emplace_back(idsArr);
                args.emplace_back(MakeV8Peer(iso, ctx, srcPeer));
                args.emplace_back(targetsArr);
                if (hasComment) {
                    args.emplace_back(commentElems);
                }
                args.emplace_back(attrMap);

                auto callRes = CallMethod(ctx, msgSvc, method, args);
                if (!callRes) {
                    UiTelemetrySimulator::instance().afterSelectorOrForward(iso, ctx);
                    p.reject(callRes.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, method = std::string{method}, p](const v8::Local<v8::Context> c,
                                                               const v8::Local<v8::Value>   v) mutable {
                            UiTelemetrySimulator::instance().afterSelectorOrForward(iso, c);
                            if (auto ok = CheckNtCallResult(iso, c, v, method); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            if (auto detailOk = CheckDetailErrMap(iso, c, v, method); !detailOk) {
                                p.reject(detailOk.error());
                                return;
                            }
                            p.resolve();
                        },
                        [iso, p](const std::string& err) mutable {
                            UiTelemetrySimulator::instance().afterSelectorOrForwardIfCurrent(iso);
                            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    co_return res;
}

auto MessageService::forwardMessage(Peer srcPeer, Peer dstPeer, std::vector<std::string> msgIds) const
        -> Async::Future<> {
    return forwardMessageWithComment(
            std::move(srcPeer), std::move(dstPeer), std::move(msgIds), SendableMessage{std::vector<MessageSegment>{}});
}

auto MessageService::sendForwardNodes(Peer                     peer,
                                      std::vector<ForwardNode> nodes,
                                      std::string              prompt,
                                      std::string              summary,
                                      std::string              source) const -> Async::Future<SendMessageResult> {
    if (nodes.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "forward node list is empty"));
    }
    peer = SanitizePeerForContact(std::move(peer));

    bool                allNativeRefs = prompt.empty() && summary.empty() && source.empty();
    std::optional<Peer> srcPeer;
    std::vector<std::pair<std::string, std::string>> nativeItems;
    std::map<std::string, std::string>               markdownMap;
    nativeItems.reserve(nodes.size());

    for (auto& [senderUin, senderUid, senderName, timestamp, nodePeerOpt, msgId, segments]: nodes) {
        const std::string& resolvedMsgId = msgId;
        const Peer         nodePeer      = nodePeerOpt.value_or(peer);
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
                    if (const auto* md = seg.asIf<MarkdownSeg>(); md != nullptr && !md->content.empty()) {
                        markdownMap[resolvedMsgId] += md->content;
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
        if (auto prep = co_await PrepareMarkdownForward(std::move(markdownMap)); !prep) {
            co_return Unexpected(prep.error());
        }

        co_return co_await NtSessionBridge::instance().runAsync<SendMessageResult>(
                [src = SanitizePeerForContact(*srcPeer), dst = peer, items = std::move(nativeItems)](
                        v8::Isolate*                             iso,
                        const v8::Local<v8::Context>             ctx,
                        const Async::Promise<SendMessageResult>& p) {
                    const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                    if (msgSvc.IsEmpty()) {
                        p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService missing"));
                        return;
                    }
                    auto [waitFut, cancelWait] = NtEventRouter::instance().awaitAddedSendMsgIf(
                            iso,
                            ctx,
                            dst.chatType,
                            dst.peerUid,
                            [](const MessageRecord& r) {
                                return std::ranges::any_of(r.segments,
                                                           [](const MessageSegment& s) { return s.is<ForwardSeg>(); });
                            },
                            10000);
                    UiTelemetrySimulator::instance().beforeSelectorOrForward(iso, ctx);
                    const auto infoArr = v8::Array::New(iso, static_cast<int>(items.size()));
                    for (std::uint32_t i = 0; i < items.size(); ++i) {
                        const auto itemObj = v8::Object::New(iso);
                        SetPropertyStr(ctx, itemObj, "msgId", items[i].first);
                        if (!items[i].second.empty()) {
                            SetPropertyStr(ctx, itemObj, "senderShowName", items[i].second);
                        }
                        (void) infoArr->Set(ctx, i, itemObj);
                    }
                    v8::Local<v8::Value> args[3] = {
                            infoArr,
                            MakeV8Peer(iso, ctx, src),
                            MakeV8Peer(iso, ctx, dst),
                    };
                    auto res = CallMethod(ctx, msgSvc, "multiForwardMsg", args);
                    if (!res) {
                        UiTelemetrySimulator::instance().afterSelectorOrForward(iso, ctx);
                        cancelWait(res.error());
                        p.reject(res.error());
                        return;
                    }
                    AttachV8PromiseContinuation(
                            iso,
                            ctx,
                            *res,
                            [iso, dst, cancelWait, waitFut = std::move(waitFut), p](
                                    const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                UiTelemetrySimulator::instance().afterSelectorOrForward(iso, c);
                                if (auto ok = CheckNtCallResult(iso, c, v, "multiForwardMsg"); !ok) {
                                    cancelWait(ok.error());
                                    p.reject(ok.error());
                                    return;
                                }
                                waitFut.then([dst, p](Expected<MessageRecord> evRes) mutable {
                                    if (evRes) {
                                        auto fwdId = ExtractForwardResIdFromRecord(*evRes);
                                        if (!fwdId.empty()) {
                                            NtStore::instance().recordForwardResId(
                                                    fwdId,
                                                    StoredForwardRef{
                                                            .chatType    = dst.chatType,
                                                            .peerUid     = dst.peerUid,
                                                            .rootMsgId   = evRes->msgId,
                                                            .parentMsgId = evRes->msgId,
                                                            .senderUid   = evRes->senderUid,
                                                    });
                                        }
                                        p.resolve(SendMessageResult{
                                                .msgId        = evRes->msgId,
                                                .msgSeq       = evRes->msgSeq,
                                                .timestamp    = evRes->timestamp > 0 ? evRes->timestamp : NowUnixSeconds(),
                                                .chatType     = dst.chatType,
                                                .peerUid      = dst.peerUid,
                                                .forwardResId = std::move(fwdId),
                                        });
                                    } else {
                                        p.reject(evRes.error());
                                    }
                                });
                            },
                            [iso, cancelWait, p](const std::string& errStr) mutable {
                                UiTelemetrySimulator::instance().afterSelectorOrForwardIfCurrent(iso);
                                const auto err =
                                        MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                                cancelWait(err);
                                p.reject(err);
                            });
                });
    }

    auto arkRes = co_await Protocol::UploadAndBuildMultiForwardArk(
            peer, std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
    if (!arkRes) {
        co_return Unexpected(arkRes.error());
    }
    co_return co_await sendMessage(
            std::move(peer), SendableMessage{std::vector{ToSegment(JsonSeg{.data = std::move(arkRes->arkJson)})}});
}

auto MessageService::sendGroupForwardMessage(const std::int64_t       groupId,
                                             std::vector<ForwardNode> nodes,
                                             std::string              prompt,
                                             std::string              summary,
                                             std::string source) const -> Async::Future<SendMessageResult> {
    return sendForwardNodes(Peer::groupPeer(std::to_string(groupId)),
                            std::move(nodes),
                            std::move(prompt),
                            std::move(summary),
                            std::move(source));
}

auto MessageService::sendPrivateForwardMessage(const std::int64_t       userUin,
                                               std::vector<ForwardNode> nodes,
                                               std::string              prompt,
                                               std::string              summary,
                                               std::string source) const -> Async::Future<SendMessageResult> {
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::NotFound,
                                       std::format("cannot resolve uid for uin {}", userUin)));
    }
    co_return co_await sendForwardNodes(
            Peer::privatePeer(*uid), std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
}

auto MessageService::getForwardMessages(std::string resId) const -> Async::Future<std::vector<ForwardMessageItem>> {
    if (resId.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "resId cannot be empty"));
    }

    const std::optional<StoredForwardRef> fwdRef = NtStore::instance().lookupForwardResId(resId);

    if (fwdRef && !fwdRef->peerUid.empty() && IsPositiveNumericId(fwdRef->rootMsgId)) {
        const std::string parentId = IsPositiveNumericId(fwdRef->parentMsgId) ? fwdRef->parentMsgId : fwdRef->rootMsgId;
        const Peer        contact{.chatType = fwdRef->chatType, .peerUid = fwdRef->peerUid};
        auto              kernelRes = co_await CallKernel<std::vector<MessageRecord>>(
                "MsgService",
                "getMultiMsg",
                [contact, rootId = fwdRef->rootMsgId, parentId](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8Peer(iso, ctx, contact));
                    args.emplace_back(V8Str(iso, rootId));
                    args.emplace_back(V8Str(iso, parentId));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    return ExtractMessageRecordList(iso, c, v);
                });
        if (!kernelRes) {
            if (kernelRes.error().nativeCode == 196) {
                co_return Unexpected(MakeError(ErrorCategory::General,
                                               CommonErrorCode::NotFound,
                                               "getMultiMsg failed (code=196): forward message expired",
                                               std::int64_t{196}));
            }
            co_return Unexpected(kernelRes.error());
        }
        for (const auto& rec: *kernelRes) {
            for (const auto& s: rec.segments) {
                if (const auto* fwd = s.asIf<ForwardSeg>();
                    fwd != nullptr && !fwd->resId.empty() && IsPositiveNumericId(rec.msgId)) {
                    NtStore::instance().recordForwardResId(fwd->resId,
                                                           StoredForwardRef{
                                                                   .chatType    = contact.chatType,
                                                                   .peerUid     = contact.peerUid,
                                                                   .rootMsgId   = fwdRef->rootMsgId,
                                                                   .parentMsgId = rec.msgId,
                                                                   .senderUid   = rec.senderUid,
                                                           });
                }
            }
        }
        co_return RecordsToForwardItems(std::move(*kernelRes));
    }

    auto ssoRes = co_await Protocol::FetchMultiForwardByResId(resId);
    if (!ssoRes) {
        co_return Unexpected(ssoRes.error());
    }
    co_return RecordsToForwardItems(std::move(*ssoRes));
}

auto MessageService::fetchLongMsg(Peer peer, std::string msgId) const -> Async::Future<> {
    peer = SanitizePeerForContact(std::move(peer));
    return CallKernelVoid("MsgService",
                          "fetchLongMsgWithCb",
                          [peer = std::move(peer), msgId = std::move(msgId)](v8::Isolate*                       iso,
                                                                             const v8::Local<v8::Context>       ctx,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(MakeV8Peer(iso, ctx, peer));
                              args.emplace_back(V8Str(iso, msgId));
                          });
}

auto MessageService::addLocalRecordMessage(Peer peer, SendableMessage content) const -> Async::Future<> {
    peer          = SanitizePeerForContact(std::move(peer));
    auto segments = std::move(content).take();
    if (auto r = co_await ResolveBasicOutboundSegments(segments); !r) {
        co_return Unexpected(r.error());
    }
    auto preparedMediaRes = co_await PrepareOutboundMediaAsync(segments);
    if (!preparedMediaRes) {
        co_return Unexpected(preparedMediaRes.error());
    }
    co_return co_await NtSessionBridge::instance().runAsync<void>([peer          = std::move(peer),
                                                                   segments      = std::move(segments),
                                                                   preparedMedia = std::move(*preparedMediaRes)](
                                                                          v8::Isolate*                 iso,
                                                                          const v8::Local<v8::Context> ctx,
                                                                          const Async::Promise<>&      p) {
        if (const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService"); msgSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
            return;
        }
        auto pkts = Codec::CompileOutboundPackets(iso, ctx, peer, segments, preparedMedia.get());
        if (!pkts) {
            p.reject(pkts.error());
            return;
        }
        const auto flat = FlattenCompiledPackets(iso, ctx, *pkts);
        if (flat->Length() == 0) {
            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty local message"));
            return;
        }

        Alka::ConvertCtx cx{iso, ctx};
        const auto       state = std::make_shared<AddLocalRecordState>();
        state->iso             = iso;
        state->peer            = peer;
        state->promise         = p;
        state->elements.reserve(flat->Length());
        for (std::uint32_t i = 0; i < flat->Length(); ++i) {
            v8::Local<v8::Value> elVal;
            if (flat->Get(ctx, i).ToLocal(&elVal) && elVal->IsObject()) {
                state->elements.emplace_back(cx, elVal);
            }
        }
        if (state->elements.empty()) {
            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty local message"));
            return;
        }
        state->step(ctx);
    });
}

} // namespace CloverNT::Nt
