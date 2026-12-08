#include <CloverNT/Core/Nt/Session/NtEventRouterInternal.hpp>

namespace CloverNT::Core::NtEngine::RouterDetail {

namespace {

    void inspectGrayTipAndFileElements(v8::Isolate*             isolate,
                                       v8::Local<v8::Context>   ctx,
                                       v8::Local<v8::Object>    rawMsg,
                                       const Nt::MessageRecord& hydrated) {
        const auto elemsVal = getProp(ctx, rawMsg, "elements");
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

            if (const int elemType = toInt32(ctx, getProp(ctx, el, "elementType"), 0); elemType == 3) { // FileElement
                if (const auto self = NtStore::instance().getSelfAccount();
                    self.uin > 0 && hydrated.senderUin == self.uin) {
                    continue;
                }
                if (const auto fVal = getProp(ctx, el, "fileElement"); fVal->IsObject()) {
                    const auto fObj     = fVal.As<v8::Object>();
                    const auto fileUuid = toUtf8(isolate, getProp(ctx, fObj, "fileUuid"));
                    if (!markFileUploadSeen(hydrated.chatType, hydrated.peerUid, hydrated.msgId, fileUuid)) {
                        continue;
                    }
                    if (hydrated.chatType == 2) {
                        (void) emitNtEvent<CloverNT::Event::Events::GroupFileUpload>(
                                CloverNT::Event::GroupFileUploadEvent{
                                        .groupId   = hydrated.groupId,
                                        .userUin   = hydrated.senderUin,
                                        .fileId    = fileUuid,
                                        .fileName  = toUtf8(isolate, getProp(ctx, fObj, "fileName")),
                                        .fileSize  = toInt64(ctx, getProp(ctx, fObj, "fileSize")),
                                        .busId     = toInt32(ctx, getProp(ctx, fObj, "fileBizId"), 102),
                                        .timestamp = hydrated.timestamp,
                                });
                    } else if (hydrated.chatType == 1) {
                        (void) emitNtEvent<CloverNT::Event::Events::FriendFileUpload>(
                                CloverNT::Event::FriendFileUploadEvent{
                                        .userUin   = hydrated.senderUin,
                                        .fileId    = fileUuid,
                                        .fileName  = toUtf8(isolate, getProp(ctx, fObj, "fileName")),
                                        .fileSize  = toInt64(ctx, getProp(ctx, fObj, "fileSize")),
                                        .fileHash  = toUtf8(isolate, getProp(ctx, fObj, "fileMd5")),
                                        .timestamp = hydrated.timestamp,
                                });
                    }
                }
            } else if (elemType == 8) { // GrayTipElement
                const auto gVal = getProp(ctx, el, "grayTipElement");
                if (!gVal->IsObject())
                    continue;
                const auto gObj = gVal.As<v8::Object>();

                if (const int subType = toInt32(ctx, getProp(ctx, gObj, "subElementType"), 0);
                    subType == 1) { // revokeElement
                    if (const auto revVal = getProp(ctx, gObj, "revokeElement");
                        revVal->IsObject() &&
                        markRecallSeen(hydrated.chatType, hydrated.peerUid, hydrated.msgSeq, hydrated.msgId)) {
                        const auto revObj  = revVal.As<v8::Object>();
                        const auto opUid   = toUtf8(isolate, getProp(ctx, revObj, "operatorUid"));
                        const auto origUid = toUtf8(isolate, getProp(ctx, revObj, "origMsgSenderUid"));
                        const auto wording = toUtf8(isolate, getProp(ctx, revObj, "wording"));
                        (void) emitNtEvent<CloverNT::Event::Events::MessageRecalled>(
                                CloverNT::Event::MessageRecalledEvent{
                                        .messageId   = hydrated.messageId,
                                        .msgId       = hydrated.msgId,
                                        .msgSeq      = hydrated.msgSeq,
                                        .chatType    = hydrated.chatType,
                                        .peerUid     = hydrated.peerUid,
                                        .groupId     = hydrated.groupId,
                                        .senderUin   = resolveUinFromKernelSync(isolate, ctx, origUid),
                                        .senderUid   = origUid,
                                        .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                                        .operatorUid = opUid,
                                        .timestamp   = hydrated.timestamp,
                                        .wording     = wording,
                                });
                    }
                } else if (subType == 4 && hydrated.chatType == 2) { // groupElement (GroupGrayElementType)
                    if (const auto grpVal = getProp(ctx, gObj, "groupElement"); grpVal->IsObject()) {
                        const auto grpObj = grpVal.As<v8::Object>();
                        const int  gType  = toInt32(ctx, getProp(ctx, grpObj, "type"), 0);
                        const auto memUid = toUtf8(isolate, getProp(ctx, grpObj, "memberUid"));
                        const auto admUid = toUtf8(isolate, getProp(ctx, grpObj, "adminUid"));
                        if (gType == 1) { // kMemberAdd
                            std::string addedUid = memUid;
                            std::string opUid    = admUid;
                            std::string incSub   = "approve";
                            if (const auto maVal = getProp(ctx, grpObj, "memberAdd"); maVal->IsObject()) {
                                const auto maObj       = maVal.As<v8::Object>();
                                const int  showType    = toInt32(ctx, getProp(ctx, maObj, "showType"), 0);
                                auto       readUserUid = [&](const std::string_view key) -> std::string {
                                    if (const auto u = getProp(ctx, maObj, key); u->IsObject()) {
                                        return toUtf8(isolate, getProp(ctx, u.As<v8::Object>(), "uid"));
                                    }
                                    return {};
                                };
                                if (showType == 0) {
                                    addedUid = readUserUid("otherAdd");
                                } else if (showType == 1) {
                                    addedUid = NtStore::instance().getSelfAccount().uid;
                                } else if (showType == 2) {
                                    if (const auto sub = getProp(ctx, maObj, "otherAddByOtherQRCode");
                                        sub->IsObject()) {
                                        const auto sObj = sub.As<v8::Object>();
                                        if (const auto inv = getProp(ctx, sObj, "inviter"); inv->IsObject())
                                            opUid = toUtf8(isolate, getProp(ctx, inv.As<v8::Object>(), "uid"));
                                        if (const auto ivd = getProp(ctx, sObj, "invited"); ivd->IsObject())
                                            addedUid = toUtf8(isolate, getProp(ctx, ivd.As<v8::Object>(), "uid"));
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
                                    if (const auto sub = getProp(ctx, maObj, "otherInviteOther"); sub->IsObject()) {
                                        const auto sObj = sub.As<v8::Object>();
                                        if (const auto inv = getProp(ctx, sObj, "inviter"); inv->IsObject())
                                            opUid = toUtf8(isolate, getProp(ctx, inv.As<v8::Object>(), "uid"));
                                        if (const auto ivd = getProp(ctx, sObj, "invited"); ivd->IsObject())
                                            addedUid = toUtf8(isolate, getProp(ctx, ivd.As<v8::Object>(), "uid"));
                                    }
                                    incSub = "invite";
                                } else if (showType == 7) {
                                    addedUid = readUserUid("youInviteOther");
                                    opUid    = NtStore::instance().getSelfAccount().uid;
                                    incSub   = "invite";
                                }
                            }
                            if (!addedUid.empty()) {
                                (void) emitNtEvent<CloverNT::Event::Events::GroupMemberIncrease>(
                                        CloverNT::Event::GroupMemberIncreaseEvent{
                                                .groupId     = hydrated.groupId,
                                                .userUin     = resolveUinFromKernelSync(isolate, ctx, addedUid),
                                                .userUid     = addedUid,
                                                .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                                                .operatorUid = opUid,
                                                .subType     = std::move(incSub),
                                                .timestamp   = hydrated.timestamp,
                                        });
                            }
                        } else if (gType == 2 || gType == 9 || gType == 10) { // kDisbanded / kBeRecycled
                            (void) emitNtEvent<CloverNT::Event::Events::GroupDisband>(
                                    CloverNT::Event::GroupDisbandEvent{
                                            .groupId     = hydrated.groupId,
                                            .operatorUin = resolveUinFromKernelSync(isolate, ctx, admUid),
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (gType == 3) { // kQuitted (self removed)
                            const auto self   = NtStore::instance().getSelfAccount();
                            const auto tgtUid = !memUid.empty() ? memUid : self.uid;
                            const auto tgtUin = tgtUid == self.uid && self.uin > 0
                                                        ? self.uin
                                                        : resolveUinFromKernelSync(isolate, ctx, tgtUid);
                            (void) emitNtEvent<CloverNT::Event::Events::GroupMemberDecrease>(
                                    CloverNT::Event::GroupMemberDecreaseEvent{
                                            .groupId     = hydrated.groupId,
                                            .userUin     = tgtUin,
                                            .userUid     = tgtUid,
                                            .operatorUin = resolveUinFromKernelSync(isolate, ctx, admUid),
                                            .operatorUid = admUid,
                                            .subType     = tgtUid == self.uid ? "kick_me" : "kick",
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (gType == 5) { // kGroupNameModified
                            const auto newName = toUtf8(isolate, getProp(ctx, grpObj, "groupName"));
                            const auto opUid   = !memUid.empty() ? memUid : admUid;
                            if (!newName.empty()) {
                                (void) emitNtEvent<CloverNT::Event::Events::GroupNameChange>(
                                        CloverNT::Event::GroupNameChangeEvent{
                                                .groupId     = hydrated.groupId,
                                                .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                                                .newName     = newName,
                                                .timestamp   = hydrated.timestamp,
                                        });
                            }
                        } else if (gType == 8) { // kShutUp
                            if (const auto shutVal = getProp(ctx, grpObj, "shutUp"); shutVal->IsObject()) {
                                const auto  shutObj  = shutVal.As<v8::Object>();
                                const auto  duration = toInt64(ctx, getProp(ctx, shutObj, "duration"), 0);
                                std::string sAdmUid  = admUid;
                                std::string sMemUid;
                                if (const auto adm = getProp(ctx, shutObj, "admin"); adm->IsObject()) {
                                    sAdmUid = toUtf8(isolate, getProp(ctx, adm.As<v8::Object>(), "uid"));
                                }
                                if (const auto mem = getProp(ctx, shutObj, "member"); mem->IsObject()) {
                                    sMemUid = toUtf8(isolate, getProp(ctx, mem.As<v8::Object>(), "uid"));
                                }
                                if (!sMemUid.empty()) {
                                    if (markGroupMuteSeen(hydrated.groupId, sMemUid, duration > 0)) {
                                        (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(
                                                CloverNT::Event::GroupMuteEvent{
                                                        .groupId     = hydrated.groupId,
                                                        .userUin     = resolveUinFromKernelSync(isolate, ctx, sMemUid),
                                                        .userUid     = sMemUid,
                                                        .operatorUin = resolveUinFromKernelSync(isolate, ctx, sAdmUid),
                                                        .operatorUid = sAdmUid,
                                                        .durationSeconds = duration > 0 ? duration : 0,
                                                        .timestamp       = hydrated.timestamp,
                                                });
                                    }
                                } else {
                                    (void) emitNtEvent<CloverNT::Event::Events::GroupWholeMute>(
                                            CloverNT::Event::GroupWholeMuteEvent{
                                                    .groupId     = hydrated.groupId,
                                                    .operatorUin = resolveUinFromKernelSync(isolate, ctx, sAdmUid),
                                                    .operatorUid = sAdmUid,
                                                    .enabled     = duration > 0,
                                                    .timestamp   = hydrated.timestamp,
                                            });
                                }
                            }
                        }
                    }
                } else if (subType == 5) { // buddyElement (type == 1: kNewBuddy)
                    if (const auto budVal = getProp(ctx, gObj, "buddyElement"); budVal->IsObject()) {
                        if (const auto bObj = budVal.As<v8::Object>();
                            toInt32(ctx, getProp(ctx, bObj, "type"), 0) == 1) {
                            std::string uid  = hydrated.peerUid;
                            std::string nick = hydrated.senderName;
                            if (const auto elemVal = getProp(ctx, bObj, "elem"); elemVal->IsObject()) {
                                if (auto bNick = toUtf8(isolate, getProp(ctx, elemVal.As<v8::Object>(), "friendNick"));
                                    !bNick.empty()) {
                                    nick = std::move(bNick);
                                }
                            }
                            if (const auto uin = resolveUinFromKernelSync(isolate, ctx, uid); uin > 0 || !uid.empty()) {
                                (void) emitNtEvent<CloverNT::Event::Events::FriendAdd>(CloverNT::Event::FriendAddEvent{
                                        .userUin   = uin,
                                        .userUid   = std::move(uid),
                                        .nickname  = std::move(nick),
                                        .timestamp = hydrated.timestamp,
                                });
                            }
                        }
                    }
                } else if (subType == 7 && hydrated.chatType == 2) { // essenceElement
                    if (const auto essVal = getProp(ctx, gObj, "essenceElement"); essVal->IsObject()) {
                        const auto   essObj    = essVal.As<v8::Object>();
                        const auto   essSeq    = toInt64(ctx, getProp(ctx, essObj, "msgSeq"), 0);
                        const auto   opUin     = toInt64(ctx, getProp(ctx, essObj, "tinyId"), 0);
                        const bool   added     = toInt32(ctx, getProp(ctx, essObj, "isSetEssence"), 1) != 0;
                        std::int32_t shortId   = 0;
                        std::int64_t senderUin = 0;
                        if (essSeq > 0) {
                            if (const auto ref = NtStore::instance().lookupMessageBySeq(2, hydrated.peerUid, essSeq)) {
                                shortId   = ref->messageId;
                                senderUin = ref->senderUin;
                            }
                        }
                        (void) emitNtEvent<CloverNT::Event::Events::GroupEssenceChange>(
                                CloverNT::Event::GroupEssenceChangeEvent{
                                        .groupId     = hydrated.groupId,
                                        .messageId   = shortId,
                                        .msgSeq      = essSeq,
                                        .senderUin   = senderUin,
                                        .operatorUin = opUin,
                                        .added       = added,
                                        .timestamp   = hydrated.timestamp,
                                });
                    }
                } else if (subType == 17) { // jsonGrayTipElement (busiId 1061 = poke, 2401 = essence, 84 = luckyKing)
                    if (const auto jVal = getProp(ctx, gObj, "jsonGrayTipElement"); jVal->IsObject()) {
                        const auto jObj   = jVal.As<v8::Object>();
                        const auto busiId = toInt64(ctx, getProp(ctx, jObj, "busiId"));
                        const auto jStr   = toUtf8(isolate, getProp(ctx, jObj, "jsonStr"));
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
                            return !uid.empty() ? resolveUinFromKernelSync(isolate, ctx, uid) : 0;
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
                                    (void) emitNtEvent<CloverNT::Event::Events::GroupPoke>(
                                            CloverNT::Event::GroupPokeEvent{
                                                    .groupId   = hydrated.groupId,
                                                    .senderUin = uins[0],
                                                    .targetUin = uins[1],
                                                    .action    = std::move(action),
                                                    .suffix    = std::move(suffix),
                                                    .timestamp = hydrated.timestamp,
                                            });
                                } else {
                                    (void) emitNtEvent<CloverNT::Event::Events::FriendPoke>(
                                            CloverNT::Event::FriendPokeEvent{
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
                            bool                      added  = jStr.find("移出") == std::string::npos;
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
                            std::int32_t shortId = 0;
                            if (essSeq > 0) {
                                if (const auto ref =
                                            NtStore::instance().lookupMessageBySeq(2, hydrated.peerUid, essSeq)) {
                                    shortId = ref->messageId;
                                }
                            }
                            (void) emitNtEvent<CloverNT::Event::Events::GroupEssenceChange>(
                                    CloverNT::Event::GroupEssenceChangeEvent{
                                            .groupId     = hydrated.groupId,
                                            .messageId   = shortId,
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
                            if (uins.size() >= 2 && jStr.find("运气王") != std::string::npos) {
                                (void) emitNtEvent<CloverNT::Event::Events::GroupLuckyKing>(
                                        CloverNT::Event::GroupLuckyKingEvent{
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

void onMsgArrayReceived(const v8::FunctionCallbackInfo<v8::Value>& info) {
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
        const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, rawMsg);
        inspectGrayTipAndFileElements(isolate, ctx, rawMsg, hydrated);

        if (hydrated.segments.empty()) {
            continue;
        }

        NtStore::instance().incrementReceived();
        auto ev = Codec::toMessageEvent(hydrated);
        if (const auto self = NtStore::instance().getSelfAccount(); self.uin > 0 && ev.senderUin == self.uin) {
            if (markSentMsgSeen(ev.msgId)) {
                (void) emitNtEvent<CloverNT::Event::Events::MessageSent>(ev);
            }
            continue;
        }

        if (const auto res = emitNtEvent<CloverNT::Event::Events::Message>(ev); res && *res) {
            continue;
        }
        if (ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Group)) {
            (void) NtEventRouterAccess::publish<CloverNT::Event::Events::GroupMessage>(ev);
        } else if (ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp)) {
            (void) NtEventRouterAccess::publish<CloverNT::Event::Events::TempMessage>(ev);
        } else {
            (void) NtEventRouterAccess::publish<CloverNT::Event::Events::PrivateMessage>(ev);
        }
    }
}

void onOnlineOrOfflineFileMsgCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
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
        const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, rawMsg);
        inspectGrayTipAndFileElements(isolate, ctx, rawMsg, hydrated);
    }
}

void onAddSendMsgReceived(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, info[0].As<v8::Object>());
    NtEventRouter::instance().fulfillAddedSendMsg(hydrated);
    if (!hydrated.segments.empty()) {
        const auto ev = Codec::toMessageEvent(hydrated);
        if (markSentMsgSeen(ev.msgId)) {
            NtStore::instance().incrementSent();
            (void) emitNtEvent<CloverNT::Event::Events::MessageSent>(ev);
        }
    }
}

void onMsgRecallCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 3) {
        return;
    }
    const auto chatType = toInt32(ctx, info[0], 0);
    const auto peerUid  = toUtf8(isolate, info[1]);
    const auto seq      = toInt64(ctx, info[2], 0);
    if (peerUid.empty() || seq <= 0) {
        return;
    }
    const auto stored = NtStore::instance().lookupMessageBySeq(chatType, peerUid, seq);
    const auto msgId  = stored ? stored->msgId : std::string{};
    if (!markRecallSeen(chatType, peerUid, seq, msgId)) {
        return;
    }
    std::int64_t groupId = stored ? stored->groupId : 0;
    if (groupId == 0 && chatType == 2) {
        try {
            groupId = std::stoll(peerUid);
        } catch (...) {}
    }
    const auto senderUid = stored ? stored->senderUid : std::string{};
    const auto senderUin = stored          ? stored->senderUin
                           : chatType == 1 ? resolveUinFromKernelSync(isolate, ctx, peerUid)
                                           : 0;
    (void) emitNtEvent<CloverNT::Event::Events::MessageRecalled>(CloverNT::Event::MessageRecalledEvent{
            .messageId   = stored ? stored->messageId : 0,
            .msgId       = msgId,
            .msgSeq      = seq,
            .chatType    = chatType,
            .peerUid     = peerUid,
            .groupId     = groupId,
            .senderUin   = senderUin,
            .senderUid   = senderUid,
            .operatorUin = 0,
            .operatorUid = {},
            .timestamp   = nowUnixSeconds(),
            .wording     = {},
    });
}

void onInputStatusPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto obj = info[0].As<v8::Object>();
    if (const auto eventType = toInt32(ctx, getProp(ctx, obj, "eventType"), 1);
        eventType != 1) { // 1 = typing, 2 = stop typing
        return;
    }
    const auto   fromStr = toUtf8(isolate, getProp(ctx, obj, "fromUin"));
    std::int64_t uin     = 0;
    std::string  uid;
    if (!fromStr.empty()) {
        if (const auto [ptr, ec] = std::from_chars(fromStr.data(), fromStr.data() + fromStr.size(), uin);
            ec == std::errc{} && ptr == fromStr.data() + fromStr.size() && uin > 0) {
            uid = resolveUidFromKernelSync(isolate, ctx, uin);
        } else {
            uid = fromStr;
            uin = resolveUinFromKernelSync(isolate, ctx, uid);
        }
    }
    const auto ts = toInt64(ctx, getProp(ctx, obj, "timestamp"), 0);
    if (uin > 0 || !uid.empty()) {
        (void) emitNtEvent<CloverNT::Event::Events::FriendTyping>(CloverNT::Event::FriendTypingEvent{
                .userUin   = uin,
                .userUid   = std::move(uid),
                .timestamp = ts > 0 ? ts : nowUnixSeconds(),
        });
    }
}

void onKickedOffLineCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    NtStore::instance().setOnline(false);
    CloverNT::Event::KickedOfflineEvent ev{};
    if (info.Length() >= 1 && info[0]->IsObject()) {
        const auto obj = info[0].As<v8::Object>();
        ev.reason      = toInt32(ctx, getProp(ctx, obj, "kickedType"));
        ev.tipsTitle   = toUtf8(isolate, getProp(ctx, obj, "tipsTitle"));
        ev.tipsContent = toUtf8(isolate, getProp(ctx, obj, "tipsDesc"));
    }
    routerLogger().warn(R"(Session terminated by remote host (reason={}, title="{}", detail="{}"))",
                        ev.reason,
                        ev.tipsTitle,
                        ev.tipsContent);
    (void) NtEventRouterAccess::publish<CloverNT::Event::Events::KickedOffline>(ev);
}

void onBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto data    = info[0].As<v8::Object>();
    const auto reqsVal = getProp(ctx, data, "buddyReqs");
    if (!reqsVal->IsArray()) {
        return;
    }
    const auto                         reqs = reqsVal.As<v8::Array>();
    std::vector<Nt::FriendRequestInfo> allReqs;
    std::vector<Nt::FriendRequestInfo> pendingOut;
    std::unordered_set<std::string>    pendingFlags;
    allReqs.reserve(reqs->Length());
    for (std::uint32_t i = 0; i < reqs->Length(); ++i) {
        v8::Local<v8::Value> v;
        if (!reqs->Get(ctx, i).ToLocal(&v) || !v->IsObject())
            continue;
        const auto r         = v.As<v8::Object>();
        const auto friendUid = toUtf8(isolate, getProp(ctx, r, "friendUid"));
        if (friendUid.empty())
            continue;
        const auto reqTime     = toInt64(ctx, getProp(ctx, r, "reqTime"), 0);
        const int  reqType     = toInt32(ctx, getProp(ctx, r, "reqType"));
        const bool isDecided   = toBool(isolate, getProp(ctx, r, "isDecide"), false);
        const bool isInitiator = toBool(isolate, getProp(ctx, r, "isInitiator"), false);
        auto       source      = toUtf8(isolate, getProp(ctx, r, "addSource"));
        if (source.empty()) {
            source = toUtf8(isolate, getProp(ctx, r, "nameMore"));
        }
        Nt::FriendRequestInfo req{
                .flag          = std::format("friend:{}:{}", friendUid, reqTime),
                .initiatorUid  = friendUid,
                .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, friendUid),
                .initiatorName = toUtf8(isolate, getProp(ctx, r, "friendNick")),
                .comment       = toUtf8(isolate, getProp(ctx, r, "extWords")),
                .source        = std::move(source),
                .timestamp     = reqTime,
                .state         = reqType,
        };
        if (!isInitiator && !isDecided && (reqType == 1 || reqType == 9)) {
            pendingFlags.insert(req.flag);
            pendingOut.push_back(req);
            if (markFriendReqSeen(req.flag)) {
                (void) emitNtEvent<CloverNT::Event::Events::FriendRequest>(req);
            }
        }
        allReqs.push_back(std::move(req));
    }
    NtStore::instance().replaceFriendRequests(std::move(allReqs), std::move(pendingFlags));
    NtEventRouter::instance().fulfillBuddyReqChange(pendingOut);
}

void onDoubtBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto data   = info[0].As<v8::Object>();
    const auto reqId  = toUtf8(isolate, getProp(ctx, data, "reqId"));
    const auto cookie = toUtf8(isolate, getProp(ctx, data, "cookie"));
    const auto arrVal = getProp(ctx, data, "doubtList");
    if (!arrVal->IsArray()) {
        return;
    }
    const auto                                   arr = arrVal.As<v8::Array>();
    std::vector<Nt::FriendRequestInfo>           parsed;
    std::unordered_map<std::string, std::string> groupCodes;
    parsed.reserve(arr->Length());
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> v;
        if (!arr->Get(ctx, i).ToLocal(&v) || !v->IsObject())
            continue;
        const auto r   = v.As<v8::Object>();
        const auto uid = toUtf8(isolate, getProp(ctx, r, "uid"));
        if (uid.empty())
            continue;
        const auto reqTime = toInt64(ctx, getProp(ctx, r, "reqTime"), 0);
        auto       comment = toUtf8(isolate, getProp(ctx, r, "msg"));
        if (comment.empty()) {
            comment = toUtf8(isolate, getProp(ctx, r, "reason"));
        }
        if (auto groupCode = toUtf8(isolate, getProp(ctx, r, "groupCode")); !groupCode.empty() && groupCode != "0") {
            groupCodes[uid] = groupCode;
        }
        Nt::FriendRequestInfo req{
                .flag          = std::format("doubt:{}:{}", uid, reqTime),
                .initiatorUid  = uid,
                .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, uid),
                .initiatorName = toUtf8(isolate, getProp(ctx, r, "nick")),
                .comment       = std::move(comment),
                .source        = toUtf8(isolate, getProp(ctx, r, "source")),
                .timestamp     = reqTime,
                .state         = 0,
        };
        parsed.push_back(std::move(req));
    }
    if (cookie.empty()) {
        NtStore::instance().replaceDoubtFriendRequests(parsed, std::move(groupCodes));
    } else {
        for (const auto& req: parsed) {
            const auto gcIt = groupCodes.find(req.initiatorUid);
            NtStore::instance().upsertDoubtFriendRequest(
                    req, gcIt != groupCodes.end() ? std::string_view{gcIt->second} : std::string_view{});
        }
    }
    NtEventRouter::instance().fulfillDoubtBuddyReqChange(reqId, NtStore::instance().listDoubtFriendRequests());
}

void onBuddyDeletedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    const auto uid = toUtf8(isolate, info[0]);
    if (uid.empty()) {
        return;
    }
    const auto uin = resolveUinFromKernelSync(isolate, ctx, uid);
    (void) emitNtEvent<CloverNT::Event::Events::FriendDelete>(CloverNT::Event::FriendDeleteEvent{
            .userUin   = uin,
            .userUid   = uid,
            .timestamp = nowUnixSeconds(),
    });
}

void onMsgInfoListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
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
        const auto msgId  = toUtf8(isolate, getProp(ctx, msgObj, "msgId"));
        if (msgId.empty())
            continue;

        // Diff emojiLikesList -> GroupReactionEvent & inspect live revokeElement
        const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, msgObj, /*seedEmojiLikes=*/false);
        inspectGrayTipAndFileElements(isolate, ctx, msgObj, hydrated);
        if (hydrated.chatType == 2) {
            if (const auto likesVal = getProp(ctx, msgObj, "emojiLikesList"); likesVal->IsArray()) {
                const auto                                                       likesArr = likesVal.As<v8::Array>();
                std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> currentLikes;
                currentLikes.reserve(likesArr->Length());
                for (std::uint32_t li = 0; li < likesArr->Length(); ++li) {
                    v8::Local<v8::Value> lv;
                    if (!likesArr->Get(ctx, li).ToLocal(&lv) || !lv->IsObject())
                        continue;
                    const auto lo      = lv.As<v8::Object>();
                    const auto emojiId = toUtf8(isolate, getProp(ctx, lo, "emojiId"));
                    if (emojiId.empty())
                        continue;
                    currentLikes.emplace_back(emojiId,
                                              toInt32(ctx, getProp(ctx, lo, "emojiType"), 1),
                                              toInt64(ctx, getProp(ctx, lo, "likesCnt"), 0));
                }
                if (const auto diffs = NtStore::instance().updateMessageEmojiLikes(msgId, currentLikes);
                    !diffs.empty()) {
                    const auto now = nowUnixSeconds();
                    for (const auto& [emojiId, emojiType, count, added]: diffs) {
                        (void) emitNtEvent<CloverNT::Event::Events::GroupReaction>(CloverNT::Event::GroupReactionEvent{
                                .groupId     = hydrated.groupId,
                                .messageId   = hydrated.messageId,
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

        const auto elems = getProp(ctx, msgObj, "elements");
        if (!elems->IsArray())
            continue;
        const auto elArr = elems.As<v8::Array>();
        for (std::uint32_t j = 0; j < elArr->Length(); ++j) {
            v8::Local<v8::Value> elVal;
            if (!elArr->Get(ctx, j).ToLocal(&elVal) || !elVal->IsObject())
                continue;
            if (const auto elObj = elVal.As<v8::Object>(); toInt32(ctx, getProp(ctx, elObj, "elementType")) == 4) {
                if (const auto ptt = getProp(ctx, elObj, "pttElement"); ptt->IsObject()) {
                    const auto pttObj = ptt.As<v8::Object>();
                    const int  trSt   = toInt32(ctx, getProp(ctx, pttObj, "translateStatus"), 0);
                    if (const auto text = toUtf8(isolate, getProp(ctx, pttObj, "text")); trSt == 2 && !text.empty()) {
                        NtEventRouter::instance().fulfillPttTextTranslation(msgId, text);
                    } else if (trSt == 3) {
                        NtEventRouter::instance().rejectPttTextTranslation(msgId, "PTT translation failed");
                    }
                }
            }
        }
    }
}

void onRichMediaUploadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto obj = info[0].As<v8::Object>();

    UploadedRichMediaResult res{};
    res.errCode   = toInt32(ctx, getProp(ctx, obj, "fileErrCode"), 0);
    res.errMsg    = toUtf8(isolate, getProp(ctx, obj, "fileErrMsg"));
    res.fileId    = toUtf8(isolate, getProp(ctx, obj, "fileId"));
    res.filePath  = toUtf8(isolate, getProp(ctx, obj, "filePath"));
    res.totalSize = toInt64(ctx, getProp(ctx, obj, "totalSize"), 0);
    if (const auto cm = getProp(ctx, obj, "clientMsg"); !cm.IsEmpty()) {
        if (cm->IsArrayBufferView()) {
            res.clientMsg = extractV8Bytes(cm);
        } else if (cm->IsString()) {
            const auto cmStr = toUtf8(isolate, cm);
            if (!cmStr.empty()) {
                bool isHex = cmStr.size() % 2 == 0;
                for (const unsigned char ch: cmStr) {
                    if (!std::isxdigit(ch)) {
                        isHex = false;
                        break;
                    }
                }
                if (isHex) {
                    res.clientMsg = hexToBytes(cmStr);
                } else {
                    res.clientMsg.assign(reinterpret_cast<const std::uint8_t*>(cmStr.data()),
                                         reinterpret_cast<const std::uint8_t*>(cmStr.data()) + cmStr.size());
                }
            }
        }
    }
    if (res.fileId.empty()) {
        if (const auto cfi = getProp(ctx, obj, "commonFileInfo"); cfi->IsObject()) {
            res.fileId = toUtf8(isolate, getProp(ctx, cfi.As<v8::Object>(), "uuid"));
        }
    }

    std::vector<std::string> keys;
    for (const char* k: {"fileModelId", "msgElementId", "msgId", "fileId", "filePath"}) {
        auto s = toUtf8(isolate, getProp(ctx, obj, k));
        if (!s.empty() && s != "0") {
            if (std::string_view{k} == "filePath") {
                keys.push_back(normalizePathKey(s));
            }
            keys.push_back(std::move(s));
        }
    }
    NtEventRouter::instance().fulfillRichMediaUpload(keys, res);
}

void onRichMediaDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto obj     = info[0].As<v8::Object>();
    const auto errCode = toInt64(ctx, getProp(ctx, obj, "fileErrCode"), 0);
    const auto errMsg  = toUtf8(isolate, getProp(ctx, obj, "fileErrMsg"));
    const auto msgId   = toUtf8(isolate, getProp(ctx, obj, "msgId"));
    const auto elemId  = toUtf8(isolate, getProp(ctx, obj, "msgElementId"));
    const auto fileId  = toUtf8(isolate, getProp(ctx, obj, "fileId"));
    const auto modelId = toUtf8(isolate, getProp(ctx, obj, "fileModelId"));
    auto       path    = toUtf8(isolate, getProp(ctx, obj, "filePath"));
    if (path.empty()) {
        path = toUtf8(isolate, getProp(ctx, obj, "saveAsPath"));
    }

    std::vector<std::string> keys;
    if (!msgId.empty() && msgId != "0") {
        if (!elemId.empty() && elemId != "0") {
            keys.push_back(std::format("{}:{}", msgId, elemId));
        }
        keys.push_back(msgId);
    }
    if (!fileId.empty()) {
        keys.push_back(std::format("file:{}", fileId));
    }
    if (!modelId.empty() && modelId != "0") {
        keys.push_back(std::format("model:{}", modelId));
    }
    if (const auto cfi = getProp(ctx, obj, "commonFileInfo"); cfi->IsObject()) {
        const auto cfiObj = cfi.As<v8::Object>();
        if (const auto uuid = toUtf8(isolate, getProp(ctx, cfiObj, "uuid")); !uuid.empty() && uuid != fileId) {
            keys.push_back(std::format("file:{}", uuid));
        }
        if (const auto cModel = toUtf8(isolate, getProp(ctx, cfiObj, "fileModelId"));
            !cModel.empty() && cModel != "0" && cModel != modelId) {
            keys.push_back(std::format("model:{}", cModel));
        }
    }

    if (errCode != 0) {
        NtEventRouter::instance().rejectRichMediaDownload(keys, errCode, errMsg);
        return;
    }
    if (!msgId.empty() && msgId != "0" && !path.empty()) {
        NtStore::instance().updateMediaElementPath(msgId, elemId, path);
    }
    NtEventRouter::instance().fulfillRichMediaDownload(keys, std::move(path));
}

void onEmojiDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto               obj     = info[0].As<v8::Object>();
    const auto               errCode = toInt32(ctx, getProp(ctx, obj, "result"), 0);
    const auto               errMsg  = toUtf8(isolate, getProp(ctx, obj, "errMsg"));
    std::vector<std::string> keys;
    for (const char* k: {"emojiId", "resId", "md5"}) {
        if (auto s = toUtf8(isolate, getProp(ctx, obj, k)); !s.empty()) {
            keys.push_back(std::move(s));
        }
    }
    if (keys.empty()) {
        return;
    }
    if (errCode != 0) {
        NtEventRouter::instance().rejectEmojiDownload(keys, errCode, errMsg);
        return;
    }
    NtEventRouter::instance().fulfillEmojiDownload(keys, toUtf8(isolate, getProp(ctx, obj, "path")));
}

} // namespace CloverNT::Core::NtEngine::RouterDetail
