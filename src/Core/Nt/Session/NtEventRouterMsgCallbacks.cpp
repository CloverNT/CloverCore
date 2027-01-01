#include <CloverNT/Core/Nt/Session/NtEventRouterInternal.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

namespace CloverNT::Core::Nt::RouterDetail {

namespace {

    void inspectGrayTipAndFileElements(v8::Isolate*                       isolate,
                                       v8::Local<v8::Context>             ctx,
                                       v8::Local<v8::Object>              rawMsg,
                                       const CloverNT::Nt::MessageRecord& hydrated) {
        const auto elemsVal = GetProperty(ctx, rawMsg, "elements");
        if (!elemsVal->IsArray()) {
            return;
        }
        const auto elems = elemsVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < elems->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!elems->Get(ctx, i).ToLocal(&v) || !v->IsObject()) {
                continue;
            }
            const auto el = v.As<v8::Object>();

            if (const int elemType = ToInt32(ctx, GetProperty(ctx, el, "elementType"), 0);
                elemType == 3) { // FileElement
                if (const auto self = NtStore::instance().getSelfAccount();
                    self.uin > 0 && hydrated.senderUin == self.uin) {
                    continue;
                }
                if (const auto fVal = GetProperty(ctx, el, "fileElement"); fVal->IsObject()) {
                    const auto fObj     = fVal.As<v8::Object>();
                    const auto fileUuid = ToUtf8(isolate, GetProperty(ctx, fObj, "fileUuid"));
                    if (!MarkFileUploadSeen(hydrated.chatType, hydrated.peerUid, hydrated.msgId, fileUuid)) {
                        continue;
                    }
                    if (hydrated.chatType == 2) {
                        (void) EmitNtEvent<Event::Events::GroupFileUpload>(Event::GroupFileUploadEvent{
                                .groupId   = hydrated.groupId,
                                .userUin   = hydrated.senderUin,
                                .fileId    = fileUuid,
                                .fileName  = ToUtf8(isolate, GetProperty(ctx, fObj, "fileName")),
                                .fileSize  = ToInt64(ctx, GetProperty(ctx, fObj, "fileSize")),
                                .busId     = ToInt32(ctx, GetProperty(ctx, fObj, "fileBizId"), 102),
                                .timestamp = hydrated.timestamp,
                        });
                    } else if (hydrated.chatType == 1) {
                        (void) EmitNtEvent<Event::Events::FriendFileUpload>(Event::FriendFileUploadEvent{
                                .userUin   = hydrated.senderUin,
                                .fileId    = fileUuid,
                                .fileName  = ToUtf8(isolate, GetProperty(ctx, fObj, "fileName")),
                                .fileSize  = ToInt64(ctx, GetProperty(ctx, fObj, "fileSize")),
                                .fileHash  = ToUtf8(isolate, GetProperty(ctx, fObj, "fileMd5")),
                                .timestamp = hydrated.timestamp,
                        });
                    }
                }
            } else if (elemType == 8) { // GrayTipElement
                const auto gVal = GetProperty(ctx, el, "grayTipElement");
                if (!gVal->IsObject())
                    continue;
                const auto gObj = gVal.As<v8::Object>();

                if (const int subType = ToInt32(ctx, GetProperty(ctx, gObj, "subElementType"), 0);
                    subType == 1) { // revokeElement
                    if (const auto revVal = GetProperty(ctx, gObj, "revokeElement");
                        revVal->IsObject() &&
                        MarkRecallSeen(hydrated.chatType, hydrated.peerUid, hydrated.msgSeq, hydrated.msgId)) {
                        const auto revObj  = revVal.As<v8::Object>();
                        const auto opUid   = ToUtf8(isolate, GetProperty(ctx, revObj, "operatorUid"));
                        const auto origUid = ToUtf8(isolate, GetProperty(ctx, revObj, "origMsgSenderUid"));
                        const auto wording = ToUtf8(isolate, GetProperty(ctx, revObj, "wording"));
                        (void) EmitNtEvent<Event::Events::MessageRecalled>(Event::MessageRecalledEvent{
                                .msgId       = hydrated.msgId,
                                .msgSeq      = hydrated.msgSeq,
                                .chatType    = hydrated.chatType,
                                .peerUid     = hydrated.peerUid,
                                .groupId     = hydrated.groupId,
                                .senderUin   = ResolveUinFromKernelSync(isolate, ctx, origUid),
                                .senderUid   = origUid,
                                .operatorUin = ResolveUinFromKernelSync(isolate, ctx, opUid),
                                .operatorUid = opUid,
                                .timestamp   = hydrated.timestamp,
                                .wording     = wording,
                        });
                    }
                } else if (subType == 4 && hydrated.chatType == 2) { // groupElement (GroupGrayElementType)
                    if (const auto grpVal = GetProperty(ctx, gObj, "groupElement"); grpVal->IsObject()) {
                        const auto grpObj = grpVal.As<v8::Object>();
                        const int  gType  = ToInt32(ctx, GetProperty(ctx, grpObj, "type"), 0);
                        const auto memUid = ToUtf8(isolate, GetProperty(ctx, grpObj, "memberUid"));
                        const auto admUid = ToUtf8(isolate, GetProperty(ctx, grpObj, "adminUid"));
                        if (gType == 1) { // kMemberAdd
                            std::string addedUid = memUid;
                            std::string opUid    = admUid;
                            std::string incSub   = "approve";
                            if (const auto maVal = GetProperty(ctx, grpObj, "memberAdd"); maVal->IsObject()) {
                                const auto maObj       = maVal.As<v8::Object>();
                                const int  showType    = ToInt32(ctx, GetProperty(ctx, maObj, "showType"), 0);
                                auto       readUserUid = [&](const std::string_view key) -> std::string {
                                    if (const auto u = GetProperty(ctx, maObj, key); u->IsObject()) {
                                        return ToUtf8(isolate, GetProperty(ctx, u.As<v8::Object>(), "uid"));
                                    }
                                    return {};
                                };
                                if (showType == 0) {
                                    addedUid = readUserUid("otherAdd");
                                } else if (showType == 1) {
                                    addedUid = NtStore::instance().getSelfAccount().uid;
                                } else if (showType == 2) {
                                    if (const auto sub = GetProperty(ctx, maObj, "otherAddByOtherQRCode");
                                        sub->IsObject()) {
                                        const auto sObj = sub.As<v8::Object>();
                                        if (const auto inv = GetProperty(ctx, sObj, "inviter"); inv->IsObject())
                                            opUid = ToUtf8(isolate, GetProperty(ctx, inv.As<v8::Object>(), "uid"));
                                        if (const auto ivd = GetProperty(ctx, sObj, "invited"); ivd->IsObject())
                                            addedUid = ToUtf8(isolate, GetProperty(ctx, ivd.As<v8::Object>(), "uid"));
                                    }
                                    incSub = "invite";
                                } else if (showType == 3) {
                                    addedUid = readUserUid("otherAddByYourQRCode");
                                    opUid    = NtStore::instance().getSelfAccount().uid;
                                    incSub   = "invite";
                                } else if (showType == 4 || showType == 6) {
                                    addedUid = NtStore::instance().getSelfAccount().uid;
                                    opUid    = readUserUid(showType == 4 ? "youAddByOtherQRCode" : "otherInviteYou");
                                    incSub   = "invite";
                                } else if (showType == 5) {
                                    if (const auto sub = GetProperty(ctx, maObj, "otherInviteOther"); sub->IsObject()) {
                                        const auto sObj = sub.As<v8::Object>();
                                        if (const auto inv = GetProperty(ctx, sObj, "inviter"); inv->IsObject())
                                            opUid = ToUtf8(isolate, GetProperty(ctx, inv.As<v8::Object>(), "uid"));
                                        if (const auto ivd = GetProperty(ctx, sObj, "invited"); ivd->IsObject())
                                            addedUid = ToUtf8(isolate, GetProperty(ctx, ivd.As<v8::Object>(), "uid"));
                                    }
                                    incSub = "invite";
                                } else if (showType == 7) {
                                    addedUid = readUserUid("youInviteOther");
                                    opUid    = NtStore::instance().getSelfAccount().uid;
                                    incSub   = "invite";
                                }
                            }
                            if (!addedUid.empty()) {
                                (void) EmitNtEvent<Event::Events::GroupMemberIncrease>(Event::GroupMemberIncreaseEvent{
                                        .groupId     = hydrated.groupId,
                                        .userUin     = ResolveUinFromKernelSync(isolate, ctx, addedUid),
                                        .userUid     = addedUid,
                                        .operatorUin = ResolveUinFromKernelSync(isolate, ctx, opUid),
                                        .operatorUid = opUid,
                                        .subType     = std::move(incSub),
                                        .timestamp   = hydrated.timestamp,
                                });
                            }
                        } else if (gType == 2 || gType == 9 || gType == 10) { // kDisbanded / kBeRecycled
                            (void) EmitNtEvent<Event::Events::GroupDisband>(Event::GroupDisbandEvent{
                                    .groupId     = hydrated.groupId,
                                    .operatorUin = ResolveUinFromKernelSync(isolate, ctx, admUid),
                                    .timestamp   = hydrated.timestamp,
                            });
                        } else if (gType == 3) { // kQuitted (self removed)
                            const auto self   = NtStore::instance().getSelfAccount();
                            const auto tgtUid = !memUid.empty() ? memUid : self.uid;
                            const auto tgtUin = tgtUid == self.uid && self.uin > 0
                                                        ? self.uin
                                                        : ResolveUinFromKernelSync(isolate, ctx, tgtUid);
                            (void) EmitNtEvent<Event::Events::GroupMemberDecrease>(Event::GroupMemberDecreaseEvent{
                                    .groupId     = hydrated.groupId,
                                    .userUin     = tgtUin,
                                    .userUid     = tgtUid,
                                    .operatorUin = ResolveUinFromKernelSync(isolate, ctx, admUid),
                                    .operatorUid = admUid,
                                    .subType     = tgtUid == self.uid ? "kick_me" : "kick",
                                    .timestamp   = hydrated.timestamp,
                            });
                        } else if (gType == 5) { // kGroupNameModified
                            const auto newName = ToUtf8(isolate, GetProperty(ctx, grpObj, "groupName"));
                            const auto opUid   = !memUid.empty() ? memUid : admUid;
                            if (!newName.empty()) {
                                (void) EmitNtEvent<Event::Events::GroupNameChange>(Event::GroupNameChangeEvent{
                                        .groupId     = hydrated.groupId,
                                        .operatorUin = ResolveUinFromKernelSync(isolate, ctx, opUid),
                                        .newName     = newName,
                                        .timestamp   = hydrated.timestamp,
                                });
                            }
                        } else if (gType == 8) { // kShutUp
                            if (const auto shutVal = GetProperty(ctx, grpObj, "shutUp"); shutVal->IsObject()) {
                                const auto  shutObj  = shutVal.As<v8::Object>();
                                const auto  duration = ToInt64(ctx, GetProperty(ctx, shutObj, "duration"), 0);
                                std::string sAdmUid  = admUid;
                                std::string sMemUid;
                                if (const auto adm = GetProperty(ctx, shutObj, "admin"); adm->IsObject()) {
                                    sAdmUid = ToUtf8(isolate, GetProperty(ctx, adm.As<v8::Object>(), "uid"));
                                }
                                if (const auto mem = GetProperty(ctx, shutObj, "member"); mem->IsObject()) {
                                    sMemUid = ToUtf8(isolate, GetProperty(ctx, mem.As<v8::Object>(), "uid"));
                                }
                                if (!sMemUid.empty()) {
                                    if (MarkGroupMuteSeen(hydrated.groupId, sMemUid, duration > 0)) {
                                        (void) EmitNtEvent<Event::Events::GroupMute>(Event::GroupMuteEvent{
                                                .groupId         = hydrated.groupId,
                                                .userUin         = ResolveUinFromKernelSync(isolate, ctx, sMemUid),
                                                .userUid         = sMemUid,
                                                .operatorUin     = ResolveUinFromKernelSync(isolate, ctx, sAdmUid),
                                                .operatorUid     = sAdmUid,
                                                .durationSeconds = duration > 0 ? duration : 0,
                                                .timestamp       = hydrated.timestamp,
                                        });
                                    }
                                } else {
                                    (void) EmitNtEvent<Event::Events::GroupWholeMute>(Event::GroupWholeMuteEvent{
                                            .groupId     = hydrated.groupId,
                                            .operatorUin = ResolveUinFromKernelSync(isolate, ctx, sAdmUid),
                                            .operatorUid = sAdmUid,
                                            .enabled     = duration > 0,
                                            .timestamp   = hydrated.timestamp,
                                    });
                                }
                            }
                        }
                    }
                } else if (subType == 5) { // buddyElement (type == 1: kNewBuddy)
                    if (const auto budVal = GetProperty(ctx, gObj, "buddyElement"); budVal->IsObject()) {
                        if (const auto bObj = budVal.As<v8::Object>();
                            ToInt32(ctx, GetProperty(ctx, bObj, "type"), 0) == 1) {
                            std::string uid  = hydrated.peerUid;
                            std::string nick = hydrated.senderName;
                            if (const auto elemVal = GetProperty(ctx, bObj, "elem"); elemVal->IsObject()) {
                                if (auto bNick =
                                            ToUtf8(isolate, GetProperty(ctx, elemVal.As<v8::Object>(), "friendNick"));
                                    !bNick.empty()) {
                                    nick = std::move(bNick);
                                }
                            }
                            if (const auto uin = ResolveUinFromKernelSync(isolate, ctx, uid); uin > 0 || !uid.empty()) {
                                (void) EmitNtEvent<Event::Events::FriendAdd>(Event::FriendAddEvent{
                                        .userUin   = uin,
                                        .userUid   = std::move(uid),
                                        .nickname  = std::move(nick),
                                        .timestamp = hydrated.timestamp,
                                });
                            }
                        }
                    }
                } else if (subType == 7 && hydrated.chatType == 2) { // essenceElement
                    if (const auto essVal = GetProperty(ctx, gObj, "essenceElement"); essVal->IsObject()) {
                        const auto   essObj    = essVal.As<v8::Object>();
                        const auto   essSeq    = ToInt64(ctx, GetProperty(ctx, essObj, "msgSeq"), 0);
                        const auto   opUin     = ToInt64(ctx, GetProperty(ctx, essObj, "tinyId"), 0);
                        const bool   added     = ToInt32(ctx, GetProperty(ctx, essObj, "isSetEssence"), 1) != 0;
                        std::int64_t senderUin = 0;
                        if (essSeq > 0) {
                            if (const auto ref = NtStore::instance().lookupMessageBySeq(2, hydrated.peerUid, essSeq)) {
                                senderUin = ref->senderUin;
                            }
                        }
                        (void) EmitNtEvent<Event::Events::GroupEssenceChange>(Event::GroupEssenceChangeEvent{
                                .groupId     = hydrated.groupId,
                                .msgSeq      = essSeq,
                                .senderUin   = senderUin,
                                .operatorUin = opUin,
                                .added       = added,
                                .timestamp   = hydrated.timestamp,
                        });
                    }
                } else if (subType == 17) { // jsonGrayTipElement (busiId 1061 = poke, 2401 = essence, 84 = luckyKing)
                    if (const auto jVal = GetProperty(ctx, gObj, "jsonGrayTipElement"); jVal->IsObject()) {
                        const auto jObj   = jVal.As<v8::Object>();
                        const auto busiId = ToInt64(ctx, GetProperty(ctx, jObj, "busiId"));
                        const auto jStr   = ToUtf8(isolate, GetProperty(ctx, jObj, "jsonStr"));
                        const auto parsed = nlohmann::json::parse(jStr, nullptr, false);
                        if (!parsed.is_object() || !parsed.contains("items") || !parsed["items"].is_array()) {
                            continue;
                        }
                        auto extractQqItemUin = [&](const nlohmann::json& it) -> std::int64_t {
                            if (it.contains("uin")) {
                                if (it["uin"].is_number_integer())
                                    return it["uin"].get<std::int64_t>();
                                if (it["uin"].is_string()) {
                                    try {
                                        return std::stoll(it["uin"].get<std::string>());
                                    } catch (...) {}
                                }
                            }
                            const auto uid = it.value("uid", "");
                            return !uid.empty() ? ResolveUinFromKernelSync(isolate, ctx, uid) : 0;
                        };

                        if (busiId == 1061) {
                            std::vector<std::int64_t> uins;
                            std::string               action = "戳了戳";
                            std::string               suffix;
                            for (const auto& it: parsed["items"]) {
                                if (!it.is_object())
                                    continue;
                                if (const auto type = it.value("type", ""); type == "qq") {
                                    uins.push_back(extractQqItemUin(it));
                                } else if (type == "nor" && uins.size() == 1) {
                                    action = it.value("txt", action);
                                } else if (type == "nor" && uins.size() >= 2) {
                                    suffix += it.value("txt", "");
                                }
                            }
                            if (uins.size() >= 2) {
                                if (hydrated.chatType == 2) {
                                    (void) EmitNtEvent<Event::Events::GroupPoke>(Event::GroupPokeEvent{
                                            .groupId   = hydrated.groupId,
                                            .senderUin = uins[0],
                                            .targetUin = uins[1],
                                            .action    = std::move(action),
                                            .suffix    = std::move(suffix),
                                            .timestamp = hydrated.timestamp,
                                    });
                                } else {
                                    (void) EmitNtEvent<Event::Events::FriendPoke>(Event::FriendPokeEvent{
                                            .senderUin = uins[0],
                                            .targetUin = uins[1],
                                            .action    = std::move(action),
                                            .suffix    = std::move(suffix),
                                            .timestamp = hydrated.timestamp,
                                    });
                                }
                            }
                        } else if (busiId == 2401 && hydrated.chatType == 2) { // Group essence gray tip
                            std::vector<std::int64_t> uins;
                            std::int64_t              essSeq = 0;
                            bool                      added  = !jStr.contains("移出");
                            for (const auto& it: parsed["items"]) {
                                if (!it.is_object())
                                    continue;
                                if (it.value("type", "") == "qq") {
                                    uins.push_back(extractQqItemUin(it));
                                }
                                if (it.contains("jp") && it["jp"].is_string()) {
                                    const auto jp  = it["jp"].get<std::string>();
                                    auto       pos = jp.find("msgSeq=");
                                    if (pos == std::string::npos) {
                                        pos = jp.find("msgseq=");
                                    }
                                    if (pos != std::string::npos) {
                                        const auto valSv = std::string_view{jp}.substr(pos + 7);
                                        const auto amp   = valSv.find('&');
                                        const auto numSv = amp != std::string_view::npos ? valSv.substr(0, amp) : valSv;
                                        (void) std::from_chars(numSv.data(), numSv.data() + numSv.size(), essSeq);
                                    }
                                }
                            }
                            (void) EmitNtEvent<Event::Events::GroupEssenceChange>(Event::GroupEssenceChangeEvent{
                                    .groupId     = hydrated.groupId,
                                    .msgSeq      = essSeq,
                                    .senderUin   = uins.size() >= 2 ? uins[1] : 0,
                                    .operatorUin = !uins.empty() ? uins[0] : 0,
                                    .added       = added,
                                    .timestamp   = hydrated.timestamp,
                            });
                        } else if (busiId == 84 && hydrated.chatType == 2) { // RedBag LuckyKing gray tip
                            std::vector<std::int64_t> uins;
                            for (const auto& it: parsed["items"]) {
                                if (it.is_object() && it.value("type", "") == "qq") {
                                    uins.push_back(extractQqItemUin(it));
                                }
                            }
                            if (uins.size() >= 2 && jStr.contains("运气王")) {
                                (void) EmitNtEvent<Event::Events::GroupLuckyKing>(Event::GroupLuckyKingEvent{
                                        .groupId   = hydrated.groupId,
                                        .senderUin = uins[1],
                                        .targetUin = uins[0],
                                        .timestamp = hydrated.timestamp,
                                });
                            }
                        }
                    }
                }
            }
        }
    }

} // namespace

void OnMsgArrayReceived(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsArray()) {
        return;
    }
    const auto arr = info[0].As<v8::Array>();
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> item;
        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
            continue;
        }
        const auto rawMsg   = item.As<v8::Object>();
        const auto hydrated = Codec::HydrateMessageRecord(isolate, ctx, rawMsg);
        inspectGrayTipAndFileElements(isolate, ctx, rawMsg, hydrated);

        if (hydrated.segments.empty()) {
            continue;
        }

        NtStore::instance().incrementReceived();
        auto ev = Codec::ToMessageEvent(hydrated);
        if (const auto self = NtStore::instance().getSelfAccount(); self.uin > 0 && ev.senderUin == self.uin) {
            if (MarkSentMsgSeen(ev.msgId)) {
                (void) EmitNtEvent<Event::Events::MessageSent>(ev);
            }
            continue;
        }

        if (const auto res = EmitNtEvent<Event::Events::Message>(ev); res && *res) {
            continue;
        }
        if (ev.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group)) {
            (void) NtEventRouterAccess::publish<Event::Events::GroupMessage>(ev);
        } else if (ev.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Temp)) {
            (void) NtEventRouterAccess::publish<Event::Events::TempMessage>(ev);
        } else {
            (void) NtEventRouterAccess::publish<Event::Events::PrivateMessage>(ev);
        }
    }
}

void OnOnlineOrOfflineFileMsgCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsArray()) {
        return;
    }
    const auto arr = info[0].As<v8::Array>();
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> item;
        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
            continue;
        const auto rawMsg   = item.As<v8::Object>();
        const auto hydrated = Codec::HydrateMessageRecord(isolate, ctx, rawMsg);
        inspectGrayTipAndFileElements(isolate, ctx, rawMsg, hydrated);
    }
}

void OnAddSendMsgReceived(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto hydrated = Codec::HydrateMessageRecord(isolate, ctx, info[0].As<v8::Object>());
    NtEventRouter::instance().fulfillAddedSendMsg(hydrated);
    if (!hydrated.segments.empty()) {
        const auto ev = Codec::ToMessageEvent(hydrated);
        if (MarkSentMsgSeen(ev.msgId)) {
            NtStore::instance().incrementSent();
            (void) EmitNtEvent<Event::Events::MessageSent>(ev);
        }
    }
}

void OnMsgRecallCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 3) {
        return;
    }
    const auto chatType = ToInt32(ctx, info[0], 0);
    const auto peerUid  = ToUtf8(isolate, info[1]);
    const auto seq      = ToInt64(ctx, info[2], 0);
    if (peerUid.empty() || seq <= 0) {
        return;
    }
    const auto stored = NtStore::instance().lookupMessageBySeq(chatType, peerUid, seq);
    const auto msgId  = stored ? stored->msgId : std::string{};
    if (!MarkRecallSeen(chatType, peerUid, seq, msgId)) {
        return;
    }
    std::int64_t groupId = stored ? stored->groupId : 0;
    if (groupId == 0 && chatType == 2) {
        try {
            groupId = std::stoll(peerUid);
        } catch (...) {}
    }
    const auto now               = NowUnixSeconds();
    const auto fallbackSenderUin = stored          ? stored->senderUin
                                   : chatType == 1 ? ResolveUinFromKernelSync(isolate, ctx, peerUid)
                                                   : 0;
    auto       emitRecall        = [chatType, peerUid, seq, groupId, now](std::string  resolvedMsgId,
                                                                          std::int64_t resolvedSenderUin,
                                                                          std::string  resolvedSenderUid) {
        (void) EmitNtEvent<Event::Events::MessageRecalled>(Event::MessageRecalledEvent{
                .msgId       = std::move(resolvedMsgId),
                .msgSeq      = seq,
                .chatType    = chatType,
                .peerUid     = peerUid,
                .groupId     = groupId,
                .senderUin   = resolvedSenderUin,
                .senderUid   = std::move(resolvedSenderUid),
                .operatorUin = 0,
                .operatorUid = {},
                .timestamp   = now,
                .wording     = {},
        });
    };

    if (stored) {
        emitRecall(msgId, fallbackSenderUin, stored->senderUid);
        return;
    }

    const auto msgSvc = NtSessionBridge::instance().getService(isolate, ctx, "getMsgService");
    if (msgSvc.IsEmpty()) {
        emitRecall({}, fallbackSenderUin, {});
        return;
    }
    const auto v8Peer = v8::Object::New(isolate);
    SetPropertyInt(ctx, v8Peer, "chatType", chatType);
    SetPropertyStr(ctx, v8Peer, "peerUid", peerUid);
    SetPropertyStr(ctx, v8Peer, "guildId", "");
    v8::Local<v8::Value> args[2] = {v8Peer, V8Str(isolate, std::to_string(seq))};
    auto                 qRes    = CallMethod(ctx, msgSvc, "getSingleMsg", args);
    if (!qRes) {
        emitRecall({}, fallbackSenderUin, {});
        return;
    }
    AttachV8PromiseContinuation(
            isolate,
            ctx,
            *qRes,
            [isolate, emitRecall, fallbackSenderUin](const v8::Local<v8::Context> c,
                                                     const v8::Local<v8::Value>   v) mutable {
                if (!v.IsEmpty() && v->IsObject()) {
                    const auto listVal = GetProperty(c, v.As<v8::Object>(), "msgList");
                    if (!listVal.IsEmpty() && listVal->IsArray()) {
                        const auto arr = listVal.As<v8::Array>();
                        if (arr->Length() > 0) {
                            v8::Local<v8::Value> elem;
                            if (arr->Get(c, 0).ToLocal(&elem) && elem->IsObject()) {
                                const auto rec = Codec::HydrateMessageRecord(
                                        isolate, c, elem.As<v8::Object>(), /*seedEmojiLikes=*/false);
                                emitRecall(rec.msgId,
                                           rec.senderUin > 0 ? rec.senderUin : fallbackSenderUin,
                                           rec.senderUid);
                                return;
                            }
                        }
                    }
                }
                emitRecall({}, fallbackSenderUin, {});
            },
            [emitRecall, fallbackSenderUin](const std::string&) mutable { emitRecall({}, fallbackSenderUin, {}); });
}

void OnInputStatusPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto obj = info[0].As<v8::Object>();
    if (const auto eventType = ToInt32(ctx, GetProperty(ctx, obj, "eventType"), 1);
        eventType != 1) { // 1 = typing, 2 = stop typing
        return;
    }
    const auto   fromStr = ToUtf8(isolate, GetProperty(ctx, obj, "fromUin"));
    std::int64_t uin     = 0;
    std::string  uid;
    if (!fromStr.empty()) {
        if (const auto [ptr, ec] = std::from_chars(fromStr.data(), fromStr.data() + fromStr.size(), uin);
            ec == std::errc{} && ptr == fromStr.data() + fromStr.size() && uin > 0) {
            uid = ResolveUidFromKernelSync(isolate, ctx, uin);
        } else {
            uid = fromStr;
            uin = ResolveUinFromKernelSync(isolate, ctx, uid);
        }
    }
    const auto ts = ToInt64(ctx, GetProperty(ctx, obj, "timestamp"), 0);
    if (uin > 0 || !uid.empty()) {
        (void) EmitNtEvent<Event::Events::FriendTyping>(Event::FriendTypingEvent{
                .userUin   = uin,
                .userUid   = std::move(uid),
                .timestamp = ts > 0 ? ts : NowUnixSeconds(),
        });
    }
}

void OnKickedOffLineCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    NtStore::instance().reset();
    Event::KickedOfflineEvent ev{};
    if (info.Length() >= 1 && info[0]->IsObject()) {
        const auto obj = info[0].As<v8::Object>();
        ev.reason      = ToInt32(ctx, GetProperty(ctx, obj, "kickedType"));
        ev.tipsTitle   = ToUtf8(isolate, GetProperty(ctx, obj, "tipsTitle"));
        ev.tipsContent = ToUtf8(isolate, GetProperty(ctx, obj, "tipsDesc"));
    }
    RouterLogger().warn(R"(Session terminated by remote host (reason={}, title="{}", detail="{}"))",
                        ev.reason,
                        ev.tipsTitle,
                        ev.tipsContent);
    (void) NtEventRouterAccess::publish<Event::Events::KickedOffline>(ev);
}

void OnBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto data    = info[0].As<v8::Object>();
    const auto reqsVal = GetProperty(ctx, data, "buddyReqs");
    if (!reqsVal->IsArray()) {
        return;
    }
    const auto                                   reqs = reqsVal.As<v8::Array>();
    std::vector<CloverNT::Nt::FriendRequestInfo> allReqs;
    std::vector<CloverNT::Nt::FriendRequestInfo> pendingOut;
    std::vector<CloverNT::Nt::FriendRequestInfo> syncEmitReqs;
    std::vector<CloverNT::Nt::FriendRequestInfo> asyncEmitReqs;
    std::vector<std::string>                     missingUids;
    std::unordered_set<std::string>              missingSet;
    std::unordered_set<std::string>              pendingFlags;
    allReqs.reserve(reqs->Length());
    for (std::uint32_t i = 0; i < reqs->Length(); ++i) {
        v8::Local<v8::Value> v;
        if (!reqs->Get(ctx, i).ToLocal(&v) || !v->IsObject())
            continue;
        const auto r         = v.As<v8::Object>();
        const auto friendUid = ToUtf8(isolate, GetProperty(ctx, r, "friendUid"));
        if (friendUid.empty())
            continue;
        const auto reqTime     = ToInt64(ctx, GetProperty(ctx, r, "reqTime"), 0);
        const int  reqType     = ToInt32(ctx, GetProperty(ctx, r, "reqType"));
        const bool isDecided   = ToBool(isolate, GetProperty(ctx, r, "isDecide"), false);
        const bool isInitiator = ToBool(isolate, GetProperty(ctx, r, "isInitiator"), false);
        auto       source      = ToUtf8(isolate, GetProperty(ctx, r, "addSource"));
        if (source.empty()) {
            source = ToUtf8(isolate, GetProperty(ctx, r, "nameMore"));
        }
        auto initiatorUin = ToInt64(ctx, GetProperty(ctx, r, "friendUin"), 0);
        if (initiatorUin <= 0) {
            initiatorUin = ToInt64(ctx, GetProperty(ctx, r, "uin"), 0);
        }
        if (initiatorUin > 0) {
            NtStore::instance().recordUidUin(friendUid, initiatorUin);
        } else {
            initiatorUin = ResolveUinFromKernelSync(isolate, ctx, friendUid);
        }
        CloverNT::Nt::FriendRequestInfo req{
                .flag          = std::format("friend:{}:{}", friendUid, reqTime),
                .initiatorUid  = friendUid,
                .initiatorUin  = initiatorUin,
                .initiatorName = ToUtf8(isolate, GetProperty(ctx, r, "friendNick")),
                .comment       = ToUtf8(isolate, GetProperty(ctx, r, "extWords")),
                .source        = std::move(source),
                .timestamp     = reqTime,
                .state         = reqType,
        };
        if (!isInitiator && !isDecided && (reqType == 1 || reqType == 9)) {
            pendingFlags.insert(req.flag);
            pendingOut.push_back(req);
            if (MarkFriendReqSeen(req.flag)) {
                if (req.initiatorUin > 0 || req.initiatorUid.empty()) {
                    syncEmitReqs.push_back(req);
                } else {
                    if (missingSet.insert(req.initiatorUid).second) {
                        missingUids.push_back(req.initiatorUid);
                    }
                    asyncEmitReqs.push_back(req);
                }
            }
        }
        allReqs.push_back(std::move(req));
    }
    NtStore::instance().replaceFriendRequests(std::move(allReqs), std::move(pendingFlags));
    NtEventRouter::instance().fulfillBuddyReqChange(pendingOut);
    for (const auto& req: syncEmitReqs) {
        (void) EmitNtEvent<Event::Events::FriendRequest>(req);
    }
    if (!asyncEmitReqs.empty()) {
        CloverNT::Nt::Client()
                .user()
                .resolveUins(std::move(missingUids))
                .then([asyncEmitReqs =
                               std::move(asyncEmitReqs)](Expected<std::map<std::string, std::int64_t>> uinRes) mutable {
                    if (!NtSessionBridge::instance().isSessionReady()) {
                        return;
                    }
                    for (auto& req: asyncEmitReqs) {
                        std::int64_t resolvedUin = 0;
                        if (uinRes) {
                            if (const auto it = uinRes->find(req.initiatorUid); it != uinRes->end() && it->second > 0) {
                                resolvedUin = it->second;
                            }
                        }
                        if (resolvedUin <= 0) {
                            resolvedUin = NtStore::instance().getUin(req.initiatorUid);
                        }
                        if (resolvedUin > 0) {
                            req.initiatorUin = resolvedUin;
                            (void) NtStore::instance().patchFriendRequestUin(req.flag, resolvedUin);
                        }
                        (void) EmitNtEvent<Event::Events::FriendRequest>(req);
                    }
                });
    }
}

void OnDoubtBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto data   = info[0].As<v8::Object>();
    const auto reqId  = ToUtf8(isolate, GetProperty(ctx, data, "reqId"));
    const auto arrVal = GetProperty(ctx, data, "doubtList");
    if (!arrVal->IsArray()) {
        return;
    }
    const auto                                   arr = arrVal.As<v8::Array>();
    std::vector<CloverNT::Nt::FriendRequestInfo> parsed;
    std::unordered_map<std::string, std::string> groupCodes;
    parsed.reserve(arr->Length());
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> v;
        if (!arr->Get(ctx, i).ToLocal(&v) || !v->IsObject())
            continue;
        const auto r   = v.As<v8::Object>();
        const auto uid = ToUtf8(isolate, GetProperty(ctx, r, "uid"));
        if (uid.empty())
            continue;
        const auto reqTime = ToInt64(ctx, GetProperty(ctx, r, "reqTime"), 0);
        auto       comment = ToUtf8(isolate, GetProperty(ctx, r, "msg"));
        if (comment.empty()) {
            comment = ToUtf8(isolate, GetProperty(ctx, r, "reason"));
        }
        if (auto groupCode = ToUtf8(isolate, GetProperty(ctx, r, "groupCode"));
            !groupCode.empty() && groupCode != "0") {
            groupCodes[uid] = groupCode;
        }
        CloverNT::Nt::FriendRequestInfo req{
                .flag          = std::format("doubt:{}:{}", uid, reqTime),
                .initiatorUid  = uid,
                .initiatorUin  = ResolveUinFromKernelSync(isolate, ctx, uid),
                .initiatorName = ToUtf8(isolate, GetProperty(ctx, r, "nick")),
                .comment       = std::move(comment),
                .source        = ToUtf8(isolate, GetProperty(ctx, r, "source")),
                .timestamp     = reqTime,
                .state         = 0,
        };
        parsed.push_back(std::move(req));
    }
    auto& router = NtEventRouter::instance();
    if (router.hasDoubtBuddyReqWaiter(reqId)) {
        NtStore::instance().replaceDoubtFriendRequests(parsed, std::move(groupCodes));
        router.fulfillDoubtBuddyReqChange(reqId, parsed);
    } else {
        for (const auto& req: parsed) {
            const auto gcIt = groupCodes.find(req.initiatorUid);
            NtStore::instance().upsertDoubtFriendRequest(
                    req, gcIt != groupCodes.end() ? std::string_view{gcIt->second} : std::string_view{});
        }
    }
}

void OnBuddyDeletedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    const auto uid = ToUtf8(isolate, info[0]);
    if (uid.empty()) {
        return;
    }
    const auto uin = ResolveUinFromKernelSync(isolate, ctx, uid);
    (void) EmitNtEvent<Event::Events::FriendDelete>(Event::FriendDeleteEvent{
            .userUin   = uin,
            .userUid   = uid,
            .timestamp = NowUnixSeconds(),
    });
}

void OnMsgInfoListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsArray()) {
        return;
    }
    const auto arr = info[0].As<v8::Array>();
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> item;
        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
            continue;
        const auto msgObj = item.As<v8::Object>();
        const auto msgId  = ToUtf8(isolate, GetProperty(ctx, msgObj, "msgId"));
        if (msgId.empty())
            continue;

        // Diff emojiLikesList -> GroupReactionEvent & inspect live revokeElement
        const auto hydrated = Codec::HydrateMessageRecord(isolate, ctx, msgObj, /*seedEmojiLikes=*/false);
        inspectGrayTipAndFileElements(isolate, ctx, msgObj, hydrated);
        if (hydrated.chatType == 2) {
            if (const auto likesVal = GetProperty(ctx, msgObj, "emojiLikesList"); likesVal->IsArray()) {
                const auto                                                       likesArr = likesVal.As<v8::Array>();
                std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> currentLikes;
                currentLikes.reserve(likesArr->Length());
                for (std::uint32_t li = 0; li < likesArr->Length(); ++li) {
                    v8::Local<v8::Value> lv;
                    if (!likesArr->Get(ctx, li).ToLocal(&lv) || !lv->IsObject())
                        continue;
                    const auto lo      = lv.As<v8::Object>();
                    const auto emojiId = ToUtf8(isolate, GetProperty(ctx, lo, "emojiId"));
                    if (emojiId.empty())
                        continue;
                    currentLikes.emplace_back(emojiId,
                                              ToInt32(ctx, GetProperty(ctx, lo, "emojiType"), 1),
                                              ToInt64(ctx, GetProperty(ctx, lo, "likesCnt"), 0));
                }
                if (const auto diffs = NtStore::instance().updateMessageEmojiLikes(msgId, currentLikes);
                    !diffs.empty()) {
                    const auto now = NowUnixSeconds();
                    for (const auto& [emojiId, emojiType, count, added]: diffs) {
                        (void) EmitNtEvent<Event::Events::GroupReaction>(Event::GroupReactionEvent{
                                .groupId     = hydrated.groupId,
                                .msgId       = msgId,
                                .msgSeq      = hydrated.msgSeq,
                                .operatorUin = 0,
                                .operatorUid = {},
                                .emojiId     = emojiId,
                                .emojiType   = emojiType,
                                .added       = added,
                                .count       = static_cast<std::int32_t>(count),
                                .timestamp   = now,
                        });
                    }
                }
            }
        }

        const auto elems = GetProperty(ctx, msgObj, "elements");
        if (!elems->IsArray())
            continue;
        const auto elArr = elems.As<v8::Array>();
        for (std::uint32_t j = 0; j < elArr->Length(); ++j) {
            v8::Local<v8::Value> elVal;
            if (!elArr->Get(ctx, j).ToLocal(&elVal) || !elVal->IsObject())
                continue;
            if (const auto elObj = elVal.As<v8::Object>(); ToInt32(ctx, GetProperty(ctx, elObj, "elementType")) == 4) {
                if (const auto ptt = GetProperty(ctx, elObj, "pttElement"); ptt->IsObject()) {
                    const auto pttObj = ptt.As<v8::Object>();
                    const int  trSt   = ToInt32(ctx, GetProperty(ctx, pttObj, "translateStatus"), 0);
                    if (const auto text = ToUtf8(isolate, GetProperty(ctx, pttObj, "text"));
                        trSt == 2 && !text.empty()) {
                        NtEventRouter::instance().settlePttTextTranslation(msgId, text);
                    } else if (trSt == 3) {
                        NtEventRouter::instance().settlePttTextTranslation(
                                msgId,
                                Unexpected(MakeError(ErrorCategory::General,
                                                     CommonErrorCode::OperationFailed,
                                                     "PTT translation failed")));
                    }
                }
            }
        }
    }
}

namespace {

    [[nodiscard]] auto CollectRichMediaUploadKeys(v8::Isolate*                 isolate,
                                                  const v8::Local<v8::Context> ctx,
                                                  const v8::Local<v8::Object>  obj) -> std::vector<std::string> {
        static constexpr std::array kFields = {
                "fileModelId", "msgElementId", "msgId", "fileId", "filePath", "saveAsPath"};
        std::vector<std::string> keys;
        keys.reserve(kFields.size() + 2);
        auto appendUnique = [&keys](std::string key) {
            if (key.empty() || key == "0") {
                return;
            }
            for (const auto& existing: keys) {
                if (existing == key) {
                    return;
                }
            }
            keys.push_back(std::move(key));
        };
        for (const char* k: kFields) {
            appendUnique(ToUtf8(isolate, GetProperty(ctx, obj, k)));
        }
        if (const auto cfi = GetProperty(ctx, obj, "commonFileInfo"); !cfi.IsEmpty() && cfi->IsObject()) {
            const auto cfiObj = cfi.As<v8::Object>();
            appendUnique(ToUtf8(isolate, GetProperty(ctx, cfiObj, "uuid")));
            appendUnique(ToUtf8(isolate, GetProperty(ctx, cfiObj, "fileModelId")));
        }
        return keys;
    }

    [[nodiscard]] auto CollectRichMediaDownloadKeys(v8::Isolate*                 isolate,
                                                    const v8::Local<v8::Context> ctx,
                                                    const v8::Local<v8::Object>  obj,
                                                    const bool                   isThumb) -> std::vector<std::string> {
        constexpr std::size_t    kMaxOriginalKeys = 6;
        std::vector<std::string> keys;
        keys.reserve(isThumb ? 1 : kMaxOriginalKeys);
        const auto msgId  = ToUtf8(isolate, GetProperty(ctx, obj, "msgId"));
        const auto elemId = ToUtf8(isolate, GetProperty(ctx, obj, "msgElementId"));
        if (isThumb) {
            if (!msgId.empty() && msgId != "0" && !elemId.empty() && elemId != "0") {
                const auto thumbSz = ToInt32(ctx, GetProperty(ctx, obj, "thumbSize"), 0);
                keys.push_back(std::format("{}:{}:thumb:{}", msgId, elemId, thumbSz));
            }
            return keys;
        }
        if (!msgId.empty() && msgId != "0") {
            if (!elemId.empty() && elemId != "0") {
                keys.push_back(std::format("{}:{}", msgId, elemId));
            }
            keys.push_back(msgId);
        }
        const auto fileId  = ToUtf8(isolate, GetProperty(ctx, obj, "fileId"));
        const auto modelId = ToUtf8(isolate, GetProperty(ctx, obj, "fileModelId"));
        if (!fileId.empty()) {
            keys.push_back(std::format("file:{}", fileId));
        }
        if (!modelId.empty() && modelId != "0") {
            keys.push_back(std::format("model:{}", modelId));
        }
        if (const auto cfi = GetProperty(ctx, obj, "commonFileInfo"); !cfi.IsEmpty() && cfi->IsObject()) {
            const auto cfiObj = cfi.As<v8::Object>();
            if (const auto uuid = ToUtf8(isolate, GetProperty(ctx, cfiObj, "uuid")); !uuid.empty() && uuid != fileId) {
                keys.push_back(std::format("file:{}", uuid));
            }
            if (const auto cModel = ToUtf8(isolate, GetProperty(ctx, cfiObj, "fileModelId"));
                !cModel.empty() && cModel != "0" && cModel != modelId) {
                keys.push_back(std::format("model:{}", cModel));
            }
        }
        return keys;
    }

} // namespace

void OnRichMediaUploadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto obj = info[0].As<v8::Object>();

    UploadedRichMediaResult res{};
    res.errCode   = ToInt32(ctx, GetProperty(ctx, obj, "fileErrCode"), 0);
    res.errMsg    = ToUtf8(isolate, GetProperty(ctx, obj, "fileErrMsg"));
    res.fileId    = ToUtf8(isolate, GetProperty(ctx, obj, "fileId"));
    res.filePath  = ToUtf8(isolate, GetProperty(ctx, obj, "filePath"));
    res.totalSize = ToInt64(ctx, GetProperty(ctx, obj, "totalSize"), 0);
    if (const auto cm = GetProperty(ctx, obj, "clientMsg"); !cm.IsEmpty()) {
        if (cm->IsArrayBufferView()) {
            res.clientMsg = ExtractV8Bytes(cm);
        } else if (cm->IsString()) {
            const auto cmStr = ToUtf8(isolate, cm);
            if (!cmStr.empty()) {
                bool isHex = cmStr.size() % 2 == 0;
                for (const unsigned char ch: cmStr) {
                    if (!std::isxdigit(ch)) {
                        isHex = false;
                        break;
                    }
                }
                if (isHex) {
                    res.clientMsg = HexToBytes(cmStr);
                } else {
                    res.clientMsg.assign(reinterpret_cast<const std::uint8_t*>(cmStr.data()),
                                         reinterpret_cast<const std::uint8_t*>(cmStr.data()) + cmStr.size());
                }
            }
        }
    }
    if (const auto cfi = GetProperty(ctx, obj, "commonFileInfo"); !cfi.IsEmpty() && cfi->IsObject()) {
        const auto cfiObj = cfi.As<v8::Object>();
        if (res.fileId.empty()) {
            res.fileId = ToUtf8(isolate, GetProperty(ctx, cfiObj, "uuid"));
        }
        if (res.totalSize <= 0) {
            res.totalSize = ToInt64(ctx, GetProperty(ctx, cfiObj, "fileSize"), 0);
        }
        res.md5      = ToUtf8(isolate, GetProperty(ctx, cfiObj, "md5"));
        res.sha1     = ToUtf8(isolate, GetProperty(ctx, cfiObj, "sha"));
        res.fileName = ToUtf8(isolate, GetProperty(ctx, cfiObj, "fileName"));
    }

    const auto keys = CollectRichMediaUploadKeys(isolate, ctx, obj);
    if (res.errCode != 0) {
        NtEventRouter::instance().settleRichMediaUpload(
                keys,
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     std::format("RichMedia upload failed (code={}): {}", res.errCode, res.errMsg),
                                     res.errCode)));
        return;
    }
    NtEventRouter::instance().settleRichMediaUpload(keys, std::move(res));
}

void OnRichMediaDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto obj      = info[0].As<v8::Object>();
    const auto errCode  = ToInt64(ctx, GetProperty(ctx, obj, "fileErrCode"), 0);
    const auto errMsg   = ToUtf8(isolate, GetProperty(ctx, obj, "fileErrMsg"));
    const auto msgId    = ToUtf8(isolate, GetProperty(ctx, obj, "msgId"));
    const auto elemId   = ToUtf8(isolate, GetProperty(ctx, obj, "msgElementId"));
    const auto downType = ToInt32(ctx, GetProperty(ctx, obj, "fileDownType"), 0);
    const bool isThumb  = downType == 2;
    auto       path     = ToUtf8(isolate, GetProperty(ctx, obj, "filePath"));
    if (path.empty()) {
        path = ToUtf8(isolate, GetProperty(ctx, obj, "saveAsPath"));
    }

    const auto keys = CollectRichMediaDownloadKeys(isolate, ctx, obj, isThumb);
    if (errCode != 0) {
        NtEventRouter::instance().settleRichMediaDownload(
                keys,
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     std::format("RichMedia download failed (code={}): {}", errCode, errMsg),
                                     errCode)));
        return;
    }
    if (path.empty()) {
        NtEventRouter::instance().settleRichMediaDownload(
                keys,
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     "onRichMediaDownloadComplete returned empty filePath")));
        return;
    }
    if (!isThumb && !msgId.empty() && msgId != "0") {
        NtStore::instance().updateMediaElementPath(msgId, elemId, path);
    }
    NtEventRouter::instance().settleRichMediaDownload(keys, std::move(path));
}

void OnRichMediaProgressUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto& router                        = NtEventRouter::instance();
    const auto [hasDownload, hasUpload] = router.activeRichMediaWaiters();
    if (!hasDownload && !hasUpload) {
        return;
    }
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto obj = info[0].As<v8::Object>();
    if (ToInt64(ctx, GetProperty(ctx, obj, "fileErrCode"), 0) != 0) {
        return;
    }
    if (hasDownload) {
        const bool isThumb = ToInt32(ctx, GetProperty(ctx, obj, "fileDownType"), 0) == 2;
        if (const auto dlKeys = CollectRichMediaDownloadKeys(isolate, ctx, obj, isThumb); !dlKeys.empty()) {
            router.touchRichMediaDownload(dlKeys);
        }
    }
    if (hasUpload) {
        if (const auto ulKeys = CollectRichMediaUploadKeys(isolate, ctx, obj); !ulKeys.empty()) {
            router.touchRichMediaUpload(ulKeys);
        }
    }
}

void OnEmojiDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto               obj     = info[0].As<v8::Object>();
    const auto               errCode = ToInt32(ctx, GetProperty(ctx, obj, "result"), 0);
    const auto               errMsg  = ToUtf8(isolate, GetProperty(ctx, obj, "errMsg"));
    std::vector<std::string> keys;
    for (const char* k: {"emojiId", "resId", "md5"}) {
        if (auto s = ToUtf8(isolate, GetProperty(ctx, obj, k)); !s.empty()) {
            keys.push_back(std::move(s));
        }
    }
    if (keys.empty()) {
        return;
    }
    if (errCode != 0) {
        NtEventRouter::instance().settleEmojiDownload(
                keys,
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     std::format("Emoji download failed (code={}): {}", errCode, errMsg),
                                     errCode)));
        return;
    }
    auto path = ToUtf8(isolate, GetProperty(ctx, obj, "path"));
    if (path.empty()) {
        NtEventRouter::instance().settleEmojiDownload(
                keys,
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     "Emoji download completed with empty path")));
        return;
    }
    NtEventRouter::instance().settleEmojiDownload(keys, std::move(path));
}

} // namespace CloverNT::Core::Nt::RouterDetail
