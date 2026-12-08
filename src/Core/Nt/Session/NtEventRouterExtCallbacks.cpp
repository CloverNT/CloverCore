#include <CloverNT/Core/Nt/Session/NtEventRouterInternal.hpp>

namespace CloverNT::Core::NtEngine::RouterDetail {

namespace {

    void
    upsertAndDiffGroupObject(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj) {
        bool       hasRole = false;
        const auto grp     = parseGroupObject(isolate, ctx, obj, &hasRole);
        if (grp.groupId <= 0) {
            return;
        }
        if (const auto status = toInt32(ctx, getProp(ctx, obj, "groupStatus"), 0); status == 1 || status == 2) {
            NtStore::instance().removeGroup(grp.groupId);
            return;
        }
        const auto prev = NtStore::instance().getGroup(grp.groupId);
        NtStore::instance().upsertGroup(grp, hasRole);
        if (const auto stored = NtStore::instance().getGroup(grp.groupId)) {
            NtEventRouter::instance().fulfillGroupDetailChange(*stored);
        } else {
            NtEventRouter::instance().fulfillGroupDetailChange(grp);
        }
        if (!prev) {
            return;
        }
        const auto now = nowUnixSeconds();
        if (!grp.groupName.empty() && !prev->groupName.empty() && grp.groupName != prev->groupName) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupNameChange>(CloverNT::Event::GroupNameChangeEvent{
                    .groupId     = grp.groupId,
                    .operatorUin = 0,
                    .newName     = grp.groupName,
                    .timestamp   = now,
            });
        }
        if (grp.wholeMuted != prev->wholeMuted) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupWholeMute>(CloverNT::Event::GroupWholeMuteEvent{
                    .groupId     = grp.groupId,
                    .operatorUin = 0,
                    .operatorUid = {},
                    .enabled     = grp.wholeMuted,
                    .timestamp   = now,
            });
        }
    }

    void
    inspectRecentContactArray(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Array> arr) {
        const auto now = nowUnixSeconds();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                continue;
            const auto io       = item.As<v8::Object>();
            const auto chatType = toInt32(ctx, getProp(ctx, io, "chatType"));
            const auto peerUid  = toUtf8(isolate, getProp(ctx, io, "peerUid"));
            if (peerUid.empty())
                continue;
            const bool pinned = toInt32(ctx, getProp(ctx, io, "topFlag")) != 0;
            const auto prev   = NtStore::instance().getRecentPinnedState(chatType, peerUid);
            NtStore::instance().setRecentPinnedState(chatType, peerUid, pinned);
            if (prev && *prev != pinned) {
                auto peerUin = toInt64(ctx, getProp(ctx, io, "peerUin"));
                if (peerUin == 0) {
                    if (chatType == 2) {
                        try {
                            peerUin = std::stoll(peerUid);
                        } catch (...) {}
                    } else {
                        peerUin = resolveUinFromKernelSync(isolate, ctx, peerUid);
                    }
                }
                (void) emitNtEvent<CloverNT::Event::Events::ContactPinChange>(CloverNT::Event::ContactPinChangeEvent{
                        .chatType  = chatType,
                        .peerUid   = peerUid,
                        .peerUin   = peerUin,
                        .pinned    = pinned,
                        .timestamp = now,
                });
            }
        }
    }

} // namespace

void onGroupNotifiesUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx   = isolate->GetCurrentContext();
    const bool            doubt = info.Length() >= 1 && info[0]->IsBoolean() ? info[0]->BooleanValue(isolate) : false;
    v8::Local<v8::Array>  notifies;
    for (int a = 0; a < info.Length(); ++a) {
        if (info[a]->IsArray()) {
            notifies = info[a].As<v8::Array>();
            break;
        }
    }
    if (notifies.IsEmpty()) {
        return;
    }
    for (std::uint32_t i = 0; i < notifies->Length(); ++i) {
        v8::Local<v8::Value> v;
        if (!notifies->Get(ctx, i).ToLocal(&v) || !v->IsObject())
            continue;
        const auto n      = v.As<v8::Object>();
        const auto seq    = toUtf8(isolate, getProp(ctx, n, "seq"));
        const int  type   = toInt32(ctx, getProp(ctx, n, "type"));
        const int  status = toInt32(ctx, getProp(ctx, n, "status"));

        std::int64_t groupId = 0;
        std::string  groupName;
        if (const auto grpVal = getProp(ctx, n, "group"); grpVal->IsObject()) {
            const auto grpObj  = grpVal.As<v8::Object>();
            const auto grpCode = toUtf8(isolate, getProp(ctx, grpObj, "groupCode"));
            groupName          = toUtf8(isolate, getProp(ctx, grpObj, "groupName"));
            (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), groupId);
        }
        if (!markGroupNotifySeen(groupId, seq, type, status)) {
            continue;
        }
        std::string u1Uid, u1Nick, u2Uid, u2Nick, actUid;
        if (const auto u1 = getProp(ctx, n, "user1"); u1->IsObject()) {
            u1Uid  = toUtf8(isolate, getProp(ctx, u1.As<v8::Object>(), "uid"));
            u1Nick = toUtf8(isolate, getProp(ctx, u1.As<v8::Object>(), "nickName"));
        }
        if (const auto u2 = getProp(ctx, n, "user2"); u2->IsObject()) {
            u2Uid  = toUtf8(isolate, getProp(ctx, u2.As<v8::Object>(), "uid"));
            u2Nick = toUtf8(isolate, getProp(ctx, u2.As<v8::Object>(), "nickName"));
        }
        if (const auto act = getProp(ctx, n, "actionUser"); act->IsObject()) {
            actUid = toUtf8(isolate, getProp(ctx, act.As<v8::Object>(), "uid"));
        }
        auto ts = toInt64(ctx, getProp(ctx, n, "actionTime"), 0);
        if (ts <= 0 && !seq.empty()) {
            if (std::int64_t seqVal = 0;
                std::from_chars(seq.data(), seq.data() + seq.size(), seqVal).ec == std::errc{} && seqVal > 0) {
                ts = seqVal > 10'000'000'000'000LL ? seqVal / 1'000'000LL
                     : seqVal > 10'000'000'000LL   ? seqVal / 1'000LL
                                                   : seqVal;
            }
        }

        if (type == 1 || type == 5 || type == 7 || type == 17) {
            Nt::GroupRequestInfo req{
                    .flag          = std::format("group:{}:{}:{}:{}", groupId, seq, type, doubt ? 1 : 0),
                    .seq           = seq,
                    .groupId       = groupId,
                    .groupName     = groupName,
                    .subType       = type == 7 || type == 17 ? "add" : "invite",
                    .initiatorUid  = u1Uid,
                    .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, u1Uid),
                    .initiatorName = u1Nick,
                    .invitorUid    = u2Uid,
                    .invitorUin    = resolveUinFromKernelSync(isolate, ctx, u2Uid),
                    .invitorName   = u2Nick,
                    .actorUin      = resolveUinFromKernelSync(isolate, ctx, actUid),
                    .comment       = toUtf8(isolate, getProp(ctx, n, "postscript")),
                    .timestamp     = ts,
                    .state         = status,
            };
            NtStore::instance().upsertGroupRequest(req);
            if (status == 1) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupRequest>(req);
            }
        } else if (type == 8 || type == 12 || type == 13) { // SetAdmin / CancelAdminNotify*
            const auto self   = NtStore::instance().getSelfAccount();
            const auto tgtUid = type == 12 && u1Uid.empty() ? self.uid : u1Uid;
            const auto tgtUin =
                    tgtUid == self.uid && self.uin > 0 ? self.uin : resolveUinFromKernelSync(isolate, ctx, tgtUid);
            (void) emitNtEvent<CloverNT::Event::Events::GroupAdminChange>(CloverNT::Event::GroupAdminChangeEvent{
                    .groupId   = groupId,
                    .userUin   = tgtUin,
                    .userUid   = tgtUid,
                    .enabled   = type == 8,
                    .timestamp = ts > 0 ? ts : nowUnixSeconds(),
            });
        } else if (type == 9 || type == 10 ||
                   type == 11) { // kickMemberNotifyAdmin / KickMemberNotifyKicked / MemberLeaveNotifyAdmin
            const auto self   = NtStore::instance().getSelfAccount();
            const auto tgtUid = type == 10 && u1Uid.empty() ? self.uid : u1Uid;
            const auto tgtUin =
                    tgtUid == self.uid && self.uin > 0 ? self.uin : resolveUinFromKernelSync(isolate, ctx, tgtUid);
            const auto opUid = !actUid.empty() ? actUid : u2Uid;
            (void) emitNtEvent<CloverNT::Event::Events::GroupMemberDecrease>(CloverNT::Event::GroupMemberDecreaseEvent{
                    .groupId     = groupId,
                    .userUin     = tgtUin,
                    .userUid     = tgtUid,
                    .operatorUin = type == 11 ? 0 : resolveUinFromKernelSync(isolate, ctx, opUid),
                    .operatorUid = type == 11 ? std::string{} : opUid,
                    .subType     = type == 10  ? "kick_me"
                                   : type == 9 ? "kick"
                                               : "leave",
                    .timestamp   = ts > 0 ? ts : nowUnixSeconds(),
            });
        } else if (type == 16) { // DestroyGroupNotifyAll
            const auto opUid = !actUid.empty() ? actUid : u1Uid;
            (void) emitNtEvent<CloverNT::Event::Events::GroupDisband>(CloverNT::Event::GroupDisbandEvent{
                    .groupId     = groupId,
                    .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                    .timestamp   = ts > 0 ? ts : nowUnixSeconds(),
            });
        }
    }
}

[[nodiscard]] auto parseMemberInfoObj(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> ctx,
                                      const std::int64_t           groupId,
                                      std::string                  fallbackUid,
                                      const v8::Local<v8::Object>  o) -> std::optional<Nt::GroupMemberInfo> {
    if (toBool(isolate, getProp(ctx, o, "isDelete"), false)) {
        return std::nullopt;
    }
    Nt::GroupMemberInfo cur{};
    cur.groupId = groupId;
    cur.uid     = toUtf8(isolate, getProp(ctx, o, "uid"));
    if (cur.uid.empty()) {
        cur.uid = std::move(fallbackUid);
    }
    if (cur.uid.empty()) {
        return std::nullopt;
    }
    cur.uin = toInt64(ctx, getProp(ctx, o, "uin"));
    if (cur.uin == 0) {
        cur.uin = resolveUinFromKernelSync(isolate, ctx, cur.uid);
    } else {
        NtStore::instance().recordUidUin(cur.uid, cur.uin);
    }
    cur.nickname               = toUtf8(isolate, getProp(ctx, o, "nick"));
    cur.card                   = toUtf8(isolate, getProp(ctx, o, "cardName"));
    const int roleNum          = toInt32(ctx, getProp(ctx, o, "role"));
    cur.role                   = roleNum == 4 ? "owner" : roleNum == 3 ? "admin" : "member";
    cur.specialTitle           = toUtf8(isolate, getProp(ctx, o, "memberSpecialTitle"));
    cur.specialTitleExpireTime = toInt64(ctx, getProp(ctx, o, "specialTitleExpireTime"));
    cur.joinTime               = toInt64(ctx, getProp(ctx, o, "joinTime"));
    cur.lastSpeakTime          = toInt64(ctx, getProp(ctx, o, "lastSpeakTime"));
    cur.shutUpTimestamp        = toInt64(ctx, getProp(ctx, o, "shutUpTime"));
    cur.level          = toInt32(ctx, getProp(ctx, o, "memberRealLevel"), toInt32(ctx, getProp(ctx, o, "memberLevel")));
    cur.unfriendly     = toInt32(ctx, getProp(ctx, o, "creditLevel"), 0) == 1;
    cur.cardChangeable = toBool(isolate, getProp(ctx, o, "userShowFlag"), true);
    if (cur.uin > 0) {
        cur.avatarUrl = formatUserAvatarUrl(cur.uin);
    }
    return cur;
}

void onMemberInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 3) {
        return;
    }
    const auto   grpStr  = toUtf8(isolate, info[0]);
    std::int64_t groupId = 0;
    (void) std::from_chars(grpStr.data(), grpStr.data() + grpStr.size(), groupId);
    if (groupId <= 0) {
        return;
    }
    const auto now = nowUnixSeconds();
    forEachV8MapOrObject(isolate, ctx, info[2], [&](std::string mapUid, const v8::Local<v8::Value> val) {
        if (!val->IsObject())
            return;
        const auto curOpt = parseMemberInfoObj(isolate, ctx, groupId, std::move(mapUid), val.As<v8::Object>());
        if (!curOpt) {
            return;
        }
        const auto& cur  = *curOpt;
        const auto  prev = NtStore::instance().upsertGroupMemberSnapshot(groupId, cur);
        if (!prev) {
            return;
        }
        if (prev->card != cur.card) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupCardChange>(CloverNT::Event::GroupCardChangeEvent{
                    .groupId   = groupId,
                    .userUin   = cur.uin,
                    .oldCard   = prev->card,
                    .newCard   = cur.card,
                    .timestamp = now,
            });
        }
        if (prev->specialTitle != cur.specialTitle) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupTitleChange>(CloverNT::Event::GroupTitleChangeEvent{
                    .groupId   = groupId,
                    .userUin   = cur.uin,
                    .title     = cur.specialTitle,
                    .timestamp = now,
            });
        }
        if (prev->role != cur.role && (prev->role == "admin" || cur.role == "admin")) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupAdminChange>(CloverNT::Event::GroupAdminChangeEvent{
                    .groupId   = groupId,
                    .userUin   = cur.uin,
                    .userUid   = cur.uid,
                    .enabled   = cur.role == "admin",
                    .timestamp = now,
            });
        }
        if (prev->shutUpTimestamp != cur.shutUpTimestamp) {
            if (const auto dur = cur.shutUpTimestamp > now ? cur.shutUpTimestamp - now : 0;
                markGroupMuteSeen(groupId, cur.uid, dur > 0)) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(CloverNT::Event::GroupMuteEvent{
                        .groupId         = groupId,
                        .userUin         = cur.uin,
                        .userUid         = cur.uid,
                        .operatorUin     = 0,
                        .operatorUid     = {},
                        .durationSeconds = dur,
                        .timestamp       = now,
                });
            }
        }
    });
}

void onShutUpMemberListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 2 || !info[1]->IsArray()) {
        return;
    }
    const auto   grpStr  = toUtf8(isolate, info[0]);
    std::int64_t groupId = 0;
    (void) std::from_chars(grpStr.data(), grpStr.data() + grpStr.size(), groupId);
    if (groupId <= 0)
        return;
    const auto                       now = nowUnixSeconds();
    const auto                       arr = info[1].As<v8::Array>();
    std::vector<Nt::GroupMemberInfo> activeMuted;
    activeMuted.reserve(arr->Length());
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> elem;
        if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
            continue;
        auto memOpt = parseMemberInfoObj(isolate, ctx, groupId, {}, elem.As<v8::Object>());
        if (!memOpt)
            continue;
        auto mem = std::move(*memOpt);
        if (const auto prev = NtStore::instance().upsertGroupMemberSnapshot(groupId, mem);
            (!prev || prev->shutUpTimestamp != mem.shutUpTimestamp) && mem.shutUpTimestamp > now) {
            const auto dur = mem.shutUpTimestamp - now;
            if (markGroupMuteSeen(groupId, mem.uid, true)) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(CloverNT::Event::GroupMuteEvent{
                        .groupId         = groupId,
                        .userUin         = mem.uin,
                        .userUid         = mem.uid,
                        .operatorUin     = 0,
                        .operatorUid     = {},
                        .durationSeconds = dur,
                        .timestamp       = now,
                });
            }
        }
        if (mem.shutUpTimestamp > now) {
            activeMuted.push_back(std::move(mem));
        }
    }
    for (const auto  unmuted = NtStore::instance().syncGroupShutUpMembers(groupId, activeMuted);
         const auto& um: unmuted) {
        const auto uin = um.uin > 0 ? um.uin : resolveUinFromKernelSync(isolate, ctx, um.uid);
        if (markGroupMuteSeen(groupId, um.uid, false)) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(CloverNT::Event::GroupMuteEvent{
                    .groupId         = groupId,
                    .userUin         = uin,
                    .userUid         = um.uid,
                    .operatorUin     = 0,
                    .operatorUid     = {},
                    .durationSeconds = 0,
                    .timestamp       = now,
            });
        }
    }
    NtEventRouter::instance().fulfillGroupShutUpList(groupId, activeMuted);
}

void onSearchMemberChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::string           sceneId;
    v8::Local<v8::Value>  infosVal;
    if (info.Length() >= 1 && info[0]->IsString()) {
        sceneId = toUtf8(isolate, info[0]);
        if (info.Length() >= 3) {
            infosVal = info[2];
        }
    } else if (info.Length() >= 1 && info[0]->IsObject()) {
        const auto o = info[0].As<v8::Object>();
        sceneId      = toUtf8(isolate, getProp(ctx, o, "sceneId"));
        infosVal     = getProp(ctx, o, "infos");
    }
    if (sceneId.empty()) {
        return;
    }
    std::vector<Nt::GroupMemberInfo> out;
    if (!infosVal.IsEmpty()) {
        forEachV8MapOrObject(isolate, ctx, infosVal, [&](std::string mapUid, const v8::Local<v8::Value> val) {
            if (!val->IsObject())
                return;
            const auto o = val.As<v8::Object>();
            if (auto memOpt = parseMemberInfoObj(isolate, ctx, 0, std::move(mapUid), o)) {
                if (const auto base = queryCachedBaseProfileSync(isolate, ctx, memOpt->uid)) {
                    memOpt->sex = base->sex;
                    memOpt->age = base->age;
                }
                out.push_back(std::move(*memOpt));
            }
        });
    }
    NtEventRouter::instance().fulfillGroupMemberSearch(sceneId, std::move(out));
}

void onGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto updObj = info[0].As<v8::Object>();
    const auto reqId  = toInt32(ctx, getProp(ctx, updObj, "reqId"), -1);
    if (reqId < 0) {
        return;
    }
    if (const auto retCode = toInt32(ctx, getProp(ctx, updObj, "retCode"), 0); retCode != 0) {
        auto msg = toUtf8(isolate, getProp(ctx, updObj, "clientWording"));
        if (msg.empty()) {
            msg = toUtf8(isolate, getProp(ctx, updObj, "retMsg"));
        }
        NtEventRouter::instance().rejectGroupFileUpdate(reqId, retCode, msg);
        return;
    }
    GroupFileBatchResult batch;
    batch.isEnd     = toBool(isolate, getProp(ctx, updObj, "isEnd"), true);
    batch.nextIndex = toInt32(ctx, getProp(ctx, updObj, "nextIndex"), 0);
    if (const auto items = getProp(ctx, updObj, "item"); items->IsArray()) {
        const auto arr = items.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            const auto o = elem.As<v8::Object>();
            if (const int type = toInt32(ctx, getProp(ctx, o, "type"), 1); type == 1) {
                if (const auto fiVal = getProp(ctx, o, "fileInfo"); fiVal->IsObject()) {
                    const auto fi     = fiVal.As<v8::Object>();
                    const auto sha    = getProp(ctx, fi, "sha");
                    const auto md5    = getProp(ctx, fi, "md5");
                    auto       fileId = toUtf8(isolate, getProp(ctx, fi, "fileId"));
                    if (auto modelId = toUtf8(isolate, getProp(ctx, fi, "fileModelId"));
                        !fileId.empty() && !modelId.empty() && modelId != "0") {
                        batch.fileModelIds[fileId] = modelId;
                    }
                    batch.items.files.push_back(Nt::GroupFileInfo{
                            .fileId         = std::move(fileId),
                            .fileName       = toUtf8(isolate, getProp(ctx, fi, "fileName")),
                            .fileSize       = toInt64(ctx, getProp(ctx, fi, "fileSize")),
                            .busId          = toInt32(ctx, getProp(ctx, fi, "busId"), 102),
                            .parentFolderId = toUtf8(isolate, getProp(ctx, fi, "parentFolderId")),
                            .uploadTime     = toInt64(ctx, getProp(ctx, fi, "uploadTime")),
                            .deadTime       = toInt64(ctx, getProp(ctx, fi, "deadTime")),
                            .modifyTime     = toInt64(ctx, getProp(ctx, fi, "modifyTime")),
                            .downloadTimes  = toInt32(ctx, getProp(ctx, fi, "downloadTimes")),
                            .uploaderUin    = toInt64(ctx, getProp(ctx, fi, "uploaderUin")),
                            .uploaderName   = toUtf8(isolate, getProp(ctx, fi, "uploaderName")),
                            .sha1 = sha->IsArrayBufferView() ? bytesToHex(extractV8Bytes(sha)) : toUtf8(isolate, sha),
                            .md5  = md5->IsArrayBufferView() ? bytesToHex(extractV8Bytes(md5)) : toUtf8(isolate, md5),
                            .localPath = toUtf8(isolate, getProp(ctx, fi, "localPath")),
                    });
                }
            } else if (type == 2) {
                if (const auto foVal = getProp(ctx, o, "folderInfo"); foVal->IsObject()) {
                    const auto fo = foVal.As<v8::Object>();
                    batch.items.folders.push_back(Nt::GroupFolderInfo{
                            .folderId       = toUtf8(isolate, getProp(ctx, fo, "folderId")),
                            .parentFolderId = toUtf8(isolate, getProp(ctx, fo, "parentFolderId")),
                            .folderName     = toUtf8(isolate, getProp(ctx, fo, "folderName")),
                            .createTime     = toInt64(ctx, getProp(ctx, fo, "createTime")),
                            .modifyTime     = toInt64(ctx, getProp(ctx, fo, "modifyTime")),
                            .creatorUin     = toInt64(ctx, getProp(ctx, fo, "createUin")),
                            .creatorName    = toUtf8(isolate, getProp(ctx, fo, "creatorName")),
                            .totalFileCount = toInt32(ctx, getProp(ctx, fo, "totalFileCount")),
                    });
                }
            }
        }
    }
    NtEventRouter::instance().fulfillGroupFileUpdate(reqId, std::move(batch));
}

void onSearchGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto                     resObj   = info[0].As<v8::Object>();
    const auto                     searchId = toInt32(ctx, getProp(ctx, resObj, "reqId"), -1);
    std::vector<Nt::GroupFileInfo> files;
    if (const auto items = getProp(ctx, resObj, "item"); items->IsArray()) {
        const auto arr = items.As<v8::Array>();
        files.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            const auto   fi      = elem.As<v8::Object>();
            const auto   grpCode = toUtf8(isolate, getProp(ctx, fi, "groupCode"));
            auto         fileId  = toUtf8(isolate, getProp(ctx, fi, "fileId"));
            auto         modelId = toUtf8(isolate, getProp(ctx, fi, "fileModelId"));
            std::int64_t gid     = 0;
            (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid);
            if (gid > 0 && !fileId.empty() && !modelId.empty() && modelId != "0") {
                NtStore::instance().recordGroupFileModelId(gid, fileId, modelId);
            }
            files.push_back(Nt::GroupFileInfo{
                    .fileId         = std::move(fileId),
                    .fileName       = toUtf8(isolate, getProp(ctx, fi, "fileName")),
                    .fileSize       = toInt64(ctx, getProp(ctx, fi, "fileSize")),
                    .busId          = toInt32(ctx, getProp(ctx, fi, "busId"), 102),
                    .parentFolderId = "/",
                    .uploadTime     = toInt64(ctx, getProp(ctx, fi, "uploadTime")),
                    .deadTime       = toInt64(ctx, getProp(ctx, fi, "deadTime")),
                    .modifyTime     = toInt64(ctx, getProp(ctx, fi, "modifyTime")),
                    .downloadTimes  = toInt32(ctx, getProp(ctx, fi, "downloadTimes")),
                    .uploaderUin    = toInt64(ctx, getProp(ctx, fi, "uploaderUin")),
                    .uploaderName   = toUtf8(isolate, getProp(ctx, fi, "uploaderName")),
                    .localPath      = toUtf8(isolate, getProp(ctx, fi, "localPath")),
            });
        }
    }
    NtEventRouter::instance().fulfillGroupFileSearch(searchId, std::move(files));
}

void onGroupListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx        = isolate->GetCurrentContext();
    const int             updateType = info.Length() >= 1 && info[0]->IsNumber() ? toInt32(ctx, info[0], -1) : -1;
    if (updateType == 0) { // GroupListUpdateType.RefreshAll
        NtStore::instance().clearGroups();
    }
    for (int a = 0; a < info.Length(); ++a) {
        if (!info[a]->IsArray())
            continue;
        const auto arr = info[a].As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                const auto gObj = elem.As<v8::Object>();
                if (updateType == 3) { // GroupListUpdateType.Remove
                    const auto grpCode = toUtf8(isolate, getProp(ctx, gObj, "groupCode"));
                    if (std::int64_t gid = 0;
                        std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid).ec == std::errc{} &&
                        gid > 0) {
                        NtStore::instance().removeGroup(gid);
                    }
                } else {
                    upsertAndDiffGroupObject(isolate, ctx, gObj);
                }
            }
        }
    }
    NtEventRouter::instance().fulfillGroupListUpdate(NtStore::instance().listGroups());
}

void onGroupDetailInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() >= 1 && info[0]->IsObject() && !info[0]->IsArray()) {
        upsertAndDiffGroupObject(isolate, ctx, info[0].As<v8::Object>());
    } else if (info.Length() >= 1 && info[0]->IsArray()) {
        onGroupListUpdateCallback(info);
    }
}

void onGetGroupBulletinListResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx     = isolate->GetCurrentContext();
    std::int64_t          groupId = 0;
    if (info.Length() >= 1) {
        groupId = toInt64(ctx, info[0]);
    }
    v8::Local<v8::Object> resObj;
    for (int a = info.Length() - 1; a >= 0; --a) {
        if (info[a]->IsObject() && !info[a]->IsArray()) {
            resObj = info[a].As<v8::Object>();
            break;
        }
    }
    if (resObj.IsEmpty()) {
        return;
    }
    if (groupId <= 0) {
        groupId = toInt64(ctx, getProp(ctx, resObj, "groupCode"));
    }
    std::vector<Nt::GroupAnnouncementInfo> out;
    std::unordered_set<std::string>        seenIds;
    for (const std::string_view key: {"inst", "feeds"}) {
        const auto feedsVal = getProp(ctx, resObj, key);
        if (!feedsVal->IsArray())
            continue;
        const auto arr = feedsVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                if (auto parsed = parseGroupBulletinFeed(isolate, ctx, elem.As<v8::Object>());
                    parsed.noticeId.empty() || seenIds.insert(parsed.noticeId).second) {
                    out.push_back(std::move(parsed));
                }
            }
        }
    }
    if (groupId > 0) {
        NtStore::instance().setGroupAnnouncements(groupId, out);
        NtEventRouter::instance().fulfillGroupAnnouncements(groupId, std::move(out));
    }
}

void onRecentContactListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    for (int a = 0; a < info.Length(); ++a) {
        if (info[a]->IsArray()) {
            const auto outer = info[a].As<v8::Array>();
            if (outer->Length() > 0) {
                v8::Local<v8::Value> first;
                if (outer->Get(ctx, 0).ToLocal(&first) && first->IsObject()) {
                    const auto fo = first.As<v8::Object>();
                    if (const auto cl = getProp(ctx, fo, "changedList"); cl->IsArray()) {
                        for (std::uint32_t j = 0; j < outer->Length(); ++j) {
                            v8::Local<v8::Value> sub;
                            if (outer->Get(ctx, j).ToLocal(&sub) && sub->IsObject()) {
                                if (const auto subArr = getProp(ctx, sub.As<v8::Object>(), "changedList");
                                    subArr->IsArray()) {
                                    inspectRecentContactArray(isolate, ctx, subArr.As<v8::Array>());
                                }
                            }
                        }
                        continue;
                    }
                }
            }
            inspectRecentContactArray(isolate, ctx, outer);
        } else if (info[a]->IsObject()) {
            if (const auto cl = getProp(ctx, info[a].As<v8::Object>(), "changedList"); cl->IsArray()) {
                inspectRecentContactArray(isolate, ctx, cl.As<v8::Array>());
            }
        }
    }
}

void onGuildSelfTinyIdCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const isolate = info.GetIsolate();
    if (info.Length() >= 1) {
        if (const auto tinyId = toUtf8(isolate, info[0]); !tinyId.empty() && tinyId != "0") {
            NtStore::instance().setGuildSelfTinyId(tinyId);
        }
    }
}

void onSelfStatusChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    auto       st   = parseUserStatusV8(isolate, ctx, info[0].As<v8::Object>());
    const auto self = NtStore::instance().getSelfAccount();
    if (st.uid.empty()) {
        st.uid = self.uid;
    }
    if (st.uin <= 0) {
        st.uin = self.uin;
    }
    if (st.status > 0) {
        NtStore::instance().setSelfStatus(st.status);
    }
    NtEventRouter::instance().fulfillSelfStatus(st);
}

void onStatusUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    forEachV8MapOrObject(isolate, ctx, info[0], [&](std::string mapUid, const v8::Local<v8::Value> val) {
        if (!val->IsObject())
            return;
        auto st = parseUserStatusV8(isolate, ctx, val.As<v8::Object>());
        if (st.uid.empty()) {
            st.uid = std::move(mapUid);
        }
        if (st.uin <= 0 && !st.uid.empty()) {
            st.uin = resolveUinFromKernelSync(isolate, ctx, st.uid);
        }
        if (!st.uid.empty()) {
            NtEventRouter::instance().fulfillUserStatus(st.uid, st);
        }
    });
}

void onSearchResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto                        sr      = info[0].As<v8::Object>();
    const auto                        context = toUtf8(isolate, getProp(ctx, sr, "context"));
    std::vector<Nt::SearchUserResult> out;
    if (const auto rgVal = getProp(ctx, sr, "resultGroup"); rgVal->IsArray()) {
        const auto rgArr = rgVal.As<v8::Array>();
        for (std::uint32_t g = 0; g < rgArr->Length(); ++g) {
            v8::Local<v8::Value> gv;
            if (!rgArr->Get(ctx, g).ToLocal(&gv) || !gv->IsObject())
                continue;
            const auto itemsVal = getProp(ctx, gv.As<v8::Object>(), "resultItem");
            if (!itemsVal->IsArray())
                continue;
            const auto itemsArr = itemsVal.As<v8::Array>();
            for (std::uint32_t i = 0; i < itemsArr->Length(); ++i) {
                v8::Local<v8::Value> iv;
                if (!itemsArr->Get(ctx, i).ToLocal(&iv) || !iv->IsObject())
                    continue;
                const auto           io = iv.As<v8::Object>();
                Nt::SearchUserResult item{};
                const auto           resId = toUtf8(isolate, getProp(ctx, io, "resultId"));
                (void) std::from_chars(resId.data(), resId.data() + resId.size(), item.uin);
                item.nickname  = toUtf8(isolate, getProp(ctx, io, "name"));
                item.avatarUrl = toUtf8(isolate, getProp(ctx, io, "picUrl"));
                if (const auto extStr = toUtf8(isolate, getProp(ctx, io, "extension")); !extStr.empty()) {
                    if (const auto extJson = nlohmann::json::parse(extStr, nullptr, false); extJson.is_object()) {
                        item.uid    = extJson.value("uid", std::string{});
                        item.qid    = extJson.value("qid", std::string{});
                        item.remark = extJson.value("remark", std::string{});
                        if (extJson.contains("sex") && extJson["sex"].is_number_integer()) {
                            item.sex = extJson["sex"].get<std::int32_t>();
                        }
                        if (extJson.contains("age") && extJson["age"].is_number_integer()) {
                            item.age = extJson["age"].get<std::int32_t>();
                        }
                        if (item.uin <= 0 && extJson.contains("uin")) {
                            if (extJson["uin"].is_number_integer()) {
                                item.uin = extJson["uin"].get<std::int64_t>();
                            } else if (extJson["uin"].is_string()) {
                                const auto& s = extJson["uin"].get_ref<const std::string&>();
                                (void) std::from_chars(s.data(), s.data() + s.size(), item.uin);
                            }
                        }
                    }
                }
                if (item.avatarUrl == "0") {
                    item.avatarUrl.clear();
                }
                if (item.avatarUrl.empty() && item.uin > 0) {
                    item.avatarUrl = formatUserAvatarUrl(item.uin);
                }
                if (item.uin > 0 && !item.uid.empty()) {
                    NtStore::instance().recordUidUin(item.uid, item.uin);
                }
                if (item.uin > 0 || !item.uid.empty()) {
                    out.push_back(std::move(item));
                }
            }
        }
    }
    NtEventRouter::instance().fulfillStrangerSearch(context, std::move(out));
}

void onSearchGroupResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto                         sr = info[0].As<v8::Object>();
    std::vector<Nt::SearchGroupResult> out;
    if (const auto arrVal = getProp(ctx, sr, "groupInfos"); arrVal->IsArray()) {
        const auto arr = arrVal.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            const auto   item    = elem.As<v8::Object>();
            const auto   grpCode = toUtf8(isolate, getProp(ctx, item, "groupCode"));
            std::int64_t gid     = 0;
            (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid);
            if (gid <= 0)
                continue;
            Nt::SearchGroupResult res{.groupId = gid, .avatarUrl = formatGroupAvatarUrl(gid)};
            if (const auto sgiVal = getProp(ctx, item, "searchGroupInfo"); sgiVal->IsObject()) {
                const auto sgi     = sgiVal.As<v8::Object>();
                res.groupName      = toUtf8(isolate, getProp(ctx, sgi, "groupName"));
                res.memberCount    = toInt32(ctx, getProp(ctx, sgi, "memberNum"));
                res.maxMemberCount = toInt32(ctx, getProp(ctx, sgi, "maxMemberNum"));
                res.intro          = toUtf8(isolate, getProp(ctx, sgi, "richFingerMemo"));
                if (res.intro.empty()) {
                    res.intro = toUtf8(isolate, getProp(ctx, sgi, "fingerMemo"));
                }
            }
            out.push_back(std::move(res));
        }
    }
    NtEventRouter::instance().fulfillGroupSearch(std::move(out));
}

void onSearchLocalInfoResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    NtEventRouter::instance().fulfillLocalInfoSearch(v8ToJson(isolate, ctx, info[0]).dump());
}

void onCreateNewCollectionItemSuccessCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::string           cid;
    for (int a = info.Length() - 1; a >= 0; --a) {
        if (!info[a]->IsObject())
            continue;
        const auto o = info[a].As<v8::Object>();
        if (const auto cidInfo = getProp(ctx, o, "cidInfo"); cidInfo->IsObject()) {
            cid = toUtf8(isolate, getProp(ctx, cidInfo.As<v8::Object>(), "cid"));
            if (!cid.empty())
                break;
        }
        cid = toUtf8(isolate, getProp(ctx, o, "cid"));
        if (!cid.empty())
            break;
    }
    NtEventRouter::instance().fulfillCollectionCreated(std::move(cid));
}

void onNumSettingChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    auto src = info[0];
    if (src->IsObject() && !src->IsMap()) {
        if (const auto inner = getProp(ctx, src.As<v8::Object>(), "setting");
            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
            src = inner;
        }
    }
    std::unordered_map<std::int32_t, std::int32_t> patch;
    forEachV8MapOrObject(isolate, ctx, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
        if (std::int32_t keyNum = 0; std::from_chars(k.data(), k.data() + k.size(), keyNum).ec == std::errc{}) {
            patch[keyNum] = toInt32(ctx, v, 0);
        }
    });
    NtEventRouter::instance().fulfillNumSettings(patch);
}

void onProfileSimpleChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    auto profilesVal = info[0];
    if (profilesVal->IsObject() && !profilesVal->IsMap()) {
        if (const auto inner = getProp(ctx, profilesVal.As<v8::Object>(), "profiles");
            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
            profilesVal = inner;
        }
    }
    const auto ts = nowUnixSeconds();
    forEachV8MapOrObject(isolate, ctx, profilesVal, [&](const std::string& uidKey, const v8::Local<v8::Value> v) {
        if (!v->IsObject()) {
            return;
        }
        const auto userObj = v.As<v8::Object>();
        const auto vasVal  = getProp(ctx, userObj, "vasInfo");
        if (vasVal.IsEmpty() || !vasVal->IsObject()) {
            return;
        }
        auto parsed = parseUserVasInfoV8(isolate, ctx, vasVal.As<v8::Object>());
        if (parsed.uid.empty()) {
            parsed.uid = toUtf8(isolate, getProp(ctx, userObj, "uid"));
            if (parsed.uid.empty()) {
                parsed.uid = uidKey;
            }
        }
        if (parsed.uin <= 0) {
            parsed.uin = toInt64(ctx, getProp(ctx, userObj, "uin"), 0);
            if (parsed.uin <= 0 && !parsed.uid.empty()) {
                parsed.uin = NtStore::instance().getUin(parsed.uid);
            }
        } else if (!parsed.uid.empty()) {
            NtStore::instance().recordUidUin(parsed.uid, parsed.uin);
        }
        (void) NtEventRouterAccess::publish<CloverNT::Event::Events::VasProfileChange>(
                CloverNT::Event::VasProfileChangedEvent{
                        .vasInfo   = std::move(parsed),
                        .timestamp = ts,
                });
    });
}

void onVipDataFlagChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::int64_t          uin = 0;
    if (info.Length() >= 1) {
        if (info[0]->IsObject()) {
            uin = toInt64(ctx, getProp(ctx, info[0].As<v8::Object>(), "uin"), 0);
        } else {
            uin = toInt64(ctx, info[0], 0);
        }
    }
    (void) NtEventRouterAccess::publish<CloverNT::Event::Events::VasVipDataChange>(
            CloverNT::Event::VasVipDataChangedEvent{
                    .uin       = uin,
                    .timestamp = nowUnixSeconds(),
            });
}

void onVasMaterialChangedByPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::int64_t          bid = 0;
    std::string           scid;
    if (info.Length() >= 2 && (info[0]->IsNumber() || info[0]->IsBigInt()) && info[1]->IsString()) {
        bid  = toInt64(ctx, info[0], 0);
        scid = toUtf8(isolate, info[1]);
    } else if (info.Length() >= 1 && info[0]->IsObject()) {
        const auto o = info[0].As<v8::Object>();
        bid          = toInt64(ctx, getProp(ctx, o, "bid"), 0);
        scid         = toUtf8(isolate, getProp(ctx, o, "scid"));
    }
    if (scid.empty() && bid == 0) {
        return;
    }
    (void) NtEventRouterAccess::publish<CloverNT::Event::Events::VasMaterialPush>(
            CloverNT::Event::VasMaterialChangedEvent{
                    .bid       = bid,
                    .scid      = std::move(scid),
                    .timestamp = nowUnixSeconds(),
            });
}

void onSkinThemeInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    Nt::SkinThemeInfo     theme{};
    if (info.Length() >= 1 && info[0]->IsObject()) {
        theme = parseSkinThemeInfoV8(isolate, ctx, info[0].As<v8::Object>());
    }
    (void) NtEventRouterAccess::publish<CloverNT::Event::Events::VasThemeChange>(CloverNT::Event::VasThemeChangedEvent{
            .theme     = std::move(theme),
            .timestamp = nowUnixSeconds(),
    });
}

void onVasGroupUserQuotasChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const               isolate = info.GetIsolate();
    const v8::HandleScope     hs(isolate);
    const auto                ctx = isolate->GetCurrentContext();
    Nt::GroupUpgradeQuotaInfo quotas{};
    if (info.Length() >= 1 && info[0]->IsObject()) {
        quotas = parseGroupUpgradeQuotasV8(isolate, ctx, info[0].As<v8::Object>());
    }
    (void) NtEventRouterAccess::publish<CloverNT::Event::Events::VasGroupQuotaChange>(
            CloverNT::Event::VasGroupQuotaChangedEvent{
                    .quotas    = std::move(quotas),
                    .timestamp = nowUnixSeconds(),
            });
}

void onGuildUserAvatarPendantsUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    auto src = info[0];
    if (src->IsObject() && !src->IsMap()) {
        if (const auto inner = getProp(ctx, src.As<v8::Object>(), "avatarPendants");
            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
            src = inner;
        }
    }
    std::map<std::string, std::string> urls;
    forEachV8MapOrObject(isolate, ctx, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
        if (!k.empty() && v->IsString()) {
            urls[k] = PacketFallback::buildGuildFullAvatarPendantUrl(toUtf8(isolate, v));
        }
    });
    if (!urls.empty()) {
        (void) NtEventRouterAccess::publish<CloverNT::Event::Events::GuildPendantUpdate>(
                CloverNT::Event::GuildAvatarPendantsUpdatedEvent{
                        .pendantUrls = std::move(urls),
                        .timestamp   = nowUnixSeconds(),
                });
    }
}

} // namespace CloverNT::Core::NtEngine::RouterDetail
