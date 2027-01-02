#include <CloverNT/Core/Nt/Session/NtEventRouterInternal.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

namespace CloverNT::Core::Nt::RouterDetail {

namespace {

    void UpsertAndDiffGroupObject(v8::Isolate*                 isolate,
                                  const v8::Local<v8::Context> ctx,
                                  const v8::Local<v8::Object>  obj,
                                  const bool                   fromGroupList,
                                  const bool                   fulfillDetail) {
        bool       hasRole = false;
        const auto grp     = ParseGroupObject(isolate, ctx, obj, &hasRole);
        if (grp.groupId <= 0) {
            return;
        }
        if (const auto status = ToInt32(ctx, GetProperty(ctx, obj, "groupStatus"), 0); status == 1 || status == 2) {
            NtStore::instance().removeGroup(grp.groupId);
            return;
        }
        const auto prev = NtStore::instance().getGroup(grp.groupId);
        if (!prev && !fromGroupList) {
            if (fulfillDetail) {
                NtEventRouter::instance().fulfillGroupDetailChange(grp);
            }
            return;
        }
        NtStore::instance().upsertGroup(grp, hasRole);
        if (fulfillDetail) {
            if (const auto stored = NtStore::instance().getGroup(grp.groupId)) {
                NtEventRouter::instance().fulfillGroupDetailChange(*stored);
            } else {
                NtEventRouter::instance().fulfillGroupDetailChange(grp);
            }
        }
        if (!prev) {
            return;
        }
        const auto now = NowUnixSeconds();
        if (!grp.groupName.empty() && !prev->groupName.empty() && grp.groupName != prev->groupName) {
            (void) EmitNtEvent<CloverNT::Event::Events::GroupNameChange>(CloverNT::Event::GroupNameChangeEvent{
                    .groupId     = grp.groupId,
                    .operatorUin = 0,
                    .newName     = grp.groupName,
                    .timestamp   = now,
            });
        }
        if (grp.wholeMuted != prev->wholeMuted) {
            (void) EmitNtEvent<CloverNT::Event::Events::GroupWholeMute>(CloverNT::Event::GroupWholeMuteEvent{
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
        const auto now = NowUnixSeconds();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                continue;
            const auto io       = item.As<v8::Object>();
            const auto chatType = ToInt32(ctx, GetProperty(ctx, io, "chatType"));
            const auto peerUid  = ToUtf8(isolate, GetProperty(ctx, io, "peerUid"));
            if (peerUid.empty())
                continue;
            const bool pinned = ToInt32(ctx, GetProperty(ctx, io, "topFlag")) != 0;
            const auto prev   = NtStore::instance().getRecentPinnedState(chatType, peerUid);
            NtStore::instance().setRecentPinnedState(chatType, peerUid, pinned);
            if (prev && *prev != pinned) {
                auto peerUin = ToInt64(ctx, GetProperty(ctx, io, "peerUin"));
                if (peerUin == 0) {
                    if (chatType == 2) {
                        try {
                            peerUin = std::stoll(peerUid);
                        } catch (...) {}
                    } else {
                        peerUin = ResolveUinFromKernelSync(isolate, ctx, peerUid);
                    }
                }
                (void) EmitNtEvent<Event::Events::ContactPinChange>(Event::ContactPinChangeEvent{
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

void OnGroupNotifiesUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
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

    struct PendingGroupRequestEmit {
        CloverNT::Nt::GroupRequestInfo req;
        std::string                    actorUid;
    };
    struct PendingGroupAdminEmit {
        Event::GroupAdminChangeEvent ev;
    };
    struct PendingGroupDecreaseEmit {
        Event::GroupMemberDecreaseEvent ev;
    };
    struct PendingGroupDisbandEmit {
        Event::GroupDisbandEvent ev;
        std::string              operatorUid;
    };

    std::vector<std::string>              batchMissingUids;
    std::unordered_set<std::string>       batchMissingSet;
    std::vector<PendingGroupRequestEmit>  pendingReqs;
    std::vector<PendingGroupAdminEmit>    pendingAdmins;
    std::vector<PendingGroupDecreaseEmit> pendingDecreases;
    std::vector<PendingGroupDisbandEmit>  pendingDisbands;
    auto                                  addMissingUid = [&](const std::string& uid) {
        if (!uid.empty() && batchMissingSet.insert(uid).second) {
            batchMissingUids.push_back(uid);
        }
    };

    for (std::uint32_t i = 0; i < notifies->Length(); ++i) {
        v8::Local<v8::Value> v;
        if (!notifies->Get(ctx, i).ToLocal(&v) || !v->IsObject())
            continue;
        const auto n      = v.As<v8::Object>();
        const auto seq    = ToUtf8(isolate, GetProperty(ctx, n, "seq"));
        const int  type   = ToInt32(ctx, GetProperty(ctx, n, "type"));
        const int  status = ToInt32(ctx, GetProperty(ctx, n, "status"));

        std::int64_t groupId = 0;
        std::string  groupName;
        if (const auto grpVal = GetProperty(ctx, n, "group"); grpVal->IsObject()) {
            const auto grpObj  = grpVal.As<v8::Object>();
            const auto grpCode = ToUtf8(isolate, GetProperty(ctx, grpObj, "groupCode"));
            groupName          = ToUtf8(isolate, GetProperty(ctx, grpObj, "groupName"));
            (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), groupId);
        }
        if (!MarkGroupNotifySeen(groupId, seq, type, status)) {
            continue;
        }
        std::string  u1Uid, u1Nick, u2Uid, u2Nick, actUid;
        std::int64_t u1Uin = 0, u2Uin = 0, actUin = 0;
        auto readNotifyUser = [&](const std::string_view prop, std::string& uid, std::string* nick, std::int64_t& uin) {
            if (const auto userVal = GetProperty(ctx, n, prop); userVal->IsObject()) {
                const auto uObj = userVal.As<v8::Object>();
                uid             = ToUtf8(isolate, GetProperty(ctx, uObj, "uid"));
                if (nick != nullptr) {
                    *nick = ToUtf8(isolate, GetProperty(ctx, uObj, "nickName"));
                }
                uin = ToInt64(ctx, GetProperty(ctx, uObj, "uin"), 0);
                if (uin > 0 && !uid.empty()) {
                    NtStore::instance().recordUidUin(uid, uin);
                } else if (uin <= 0 && !uid.empty()) {
                    uin = ResolveUinFromKernelSync(isolate, ctx, uid);
                }
            }
        };
        readNotifyUser("user1", u1Uid, &u1Nick, u1Uin);
        readNotifyUser("user2", u2Uid, &u2Nick, u2Uin);
        readNotifyUser("actionUser", actUid, nullptr, actUin);
        auto ts = ToInt64(ctx, GetProperty(ctx, n, "actionTime"), 0);
        if (ts <= 0 && !seq.empty()) {
            if (std::int64_t seqVal = 0;
                std::from_chars(seq.data(), seq.data() + seq.size(), seqVal).ec == std::errc{} && seqVal > 0) {
                ts = seqVal > 10'000'000'000'000LL ? seqVal / 1'000'000LL
                     : seqVal > 10'000'000'000LL   ? seqVal / 1'000LL
                                                   : seqVal;
            }
        }

        if (type == 1 || type == 5 || type == 7 || type == 17) {
            CloverNT::Nt::GroupRequestInfo req{
                    .flag          = std::format("group:{}:{}:{}:{}", groupId, seq, type, doubt ? 1 : 0),
                    .seq           = seq,
                    .groupId       = groupId,
                    .groupName     = groupName,
                    .subType       = type == 7 || type == 17 ? "add" : "invite",
                    .initiatorUid  = u1Uid,
                    .initiatorUin  = u1Uin,
                    .initiatorName = u1Nick,
                    .invitorUid    = u2Uid,
                    .invitorUin    = u2Uin,
                    .invitorName   = u2Nick,
                    .actorUin      = actUin,
                    .comment       = ToUtf8(isolate, GetProperty(ctx, n, "postscript")),
                    .timestamp     = ts,
                    .state         = status,
            };
            NtStore::instance().upsertGroupRequest(req);
            if (status == 1) {
                const bool missingInit  = !req.initiatorUid.empty() && req.initiatorUin <= 0;
                const bool missingInv   = !req.invitorUid.empty() && req.invitorUin <= 0;
                const bool missingActor = !actUid.empty() && req.actorUin <= 0;
                if (missingInit || missingInv || missingActor) {
                    if (missingInit) {
                        addMissingUid(req.initiatorUid);
                    }
                    if (missingInv) {
                        addMissingUid(req.invitorUid);
                    }
                    if (missingActor) {
                        addMissingUid(actUid);
                    }
                    pendingReqs.push_back(PendingGroupRequestEmit{
                            .req      = std::move(req),
                            .actorUid = actUid,
                    });
                } else {
                    (void) EmitNtEvent<Event::Events::GroupRequest>(req);
                }
            }
        } else if (type == 8 || type == 12 || type == 13) { // SetAdmin / CancelAdminNotify*
            const auto self   = NtStore::instance().getSelfAccount();
            const auto tgtUid = type == 12 && u1Uid.empty() ? self.uid : u1Uid;
            const auto tgtUin = tgtUid == self.uid && self.uin > 0
                                        ? self.uin
                                        : (tgtUid == u1Uid ? u1Uin : ResolveUinFromKernelSync(isolate, ctx, tgtUid));
            if (groupId > 0 && !tgtUid.empty()) {
                NtStore::instance().updateGroupMemberRole(groupId, tgtUid, type == 8 ? "admin" : "member");
            }
            Event::GroupAdminChangeEvent ev{
                    .groupId   = groupId,
                    .userUin   = tgtUin,
                    .userUid   = tgtUid,
                    .enabled   = type == 8,
                    .timestamp = ts > 0 ? ts : NowUnixSeconds(),
            };
            if (ev.userUin <= 0 && !ev.userUid.empty()) {
                addMissingUid(ev.userUid);
                pendingAdmins.push_back(PendingGroupAdminEmit{.ev = std::move(ev)});
            } else {
                (void) EmitNtEvent<Event::Events::GroupAdminChange>(ev);
            }
        } else if (type == 9 || type == 10 ||
                   type == 11) { // kickMemberNotifyAdmin / KickMemberNotifyKicked / MemberLeaveNotifyAdmin
            const auto self   = NtStore::instance().getSelfAccount();
            const auto tgtUid = type == 10 && u1Uid.empty() ? self.uid : u1Uid;
            const auto tgtUin = tgtUid == self.uid && self.uin > 0
                                        ? self.uin
                                        : (tgtUid == u1Uid ? u1Uin : ResolveUinFromKernelSync(isolate, ctx, tgtUid));
            const bool hasAct = !actUid.empty();
            const auto opUid  = hasAct ? actUid : u2Uid;
            const std::int64_t              opUin = type == 11 ? 0 : (hasAct ? actUin : u2Uin);
            Event::GroupMemberDecreaseEvent ev{
                    .groupId     = groupId,
                    .userUin     = tgtUin,
                    .userUid     = tgtUid,
                    .operatorUin = opUin,
                    .operatorUid = type == 11 ? std::string{} : opUid,
                    .subType     = type == 10  ? "kick_me"
                                   : type == 9 ? "kick"
                                               : "leave",
                    .timestamp   = ts > 0 ? ts : NowUnixSeconds(),
            };
            const bool missingUser = ev.userUin <= 0 && !ev.userUid.empty();
            const bool missingOp   = ev.operatorUin <= 0 && !ev.operatorUid.empty();
            if (missingUser || missingOp) {
                if (missingUser) {
                    addMissingUid(ev.userUid);
                }
                if (missingOp) {
                    addMissingUid(ev.operatorUid);
                }
                pendingDecreases.push_back(PendingGroupDecreaseEmit{.ev = std::move(ev)});
            } else {
                (void) EmitNtEvent<Event::Events::GroupMemberDecrease>(ev);
            }
        } else if (type == 16) { // DestroyGroupNotifyAll
            const bool               hasAct = !actUid.empty();
            const auto               opUid  = hasAct ? actUid : u1Uid;
            const std::int64_t       opUin  = hasAct ? actUin : u1Uin;
            Event::GroupDisbandEvent ev{
                    .groupId     = groupId,
                    .operatorUin = opUin,
                    .timestamp   = ts > 0 ? ts : NowUnixSeconds(),
            };
            if (ev.operatorUin <= 0 && !opUid.empty()) {
                addMissingUid(opUid);
                pendingDisbands.push_back(PendingGroupDisbandEmit{.ev = ev, .operatorUid = opUid});
            } else {
                (void) EmitNtEvent<Event::Events::GroupDisband>(ev);
            }
        }
    }

    if (!batchMissingUids.empty()) {
        CloverNT::Nt::Client()
                .user()
                .resolveUins(std::move(batchMissingUids))
                .then([pendingReqs      = std::move(pendingReqs),
                       pendingAdmins    = std::move(pendingAdmins),
                       pendingDecreases = std::move(pendingDecreases),
                       pendingDisbands  = std::move(pendingDisbands)](
                              Expected<std::map<std::string, std::int64_t>> uinRes) mutable {
                    if (!NtSessionBridge::instance().isSessionReady()) {
                        return;
                    }
                    auto lookupUin = [&](const std::string& uid) -> std::int64_t {
                        if (uid.empty()) {
                            return 0;
                        }
                        if (uinRes) {
                            if (const auto it = uinRes->find(uid); it != uinRes->end() && it->second > 0) {
                                return it->second;
                            }
                        }
                        return NtStore::instance().getUin(uid);
                    };
                    for (auto& item: pendingReqs) {
                        if (item.req.initiatorUin <= 0) {
                            item.req.initiatorUin = lookupUin(item.req.initiatorUid);
                        }
                        if (item.req.invitorUin <= 0) {
                            item.req.invitorUin = lookupUin(item.req.invitorUid);
                        }
                        if (item.req.actorUin <= 0) {
                            item.req.actorUin = lookupUin(item.actorUid);
                        }
                        (void) NtStore::instance().patchGroupRequestUins(
                                item.req.flag, item.req.initiatorUin, item.req.invitorUin, item.req.actorUin);
                        (void) EmitNtEvent<Event::Events::GroupRequest>(item.req);
                    }
                    for (auto& item: pendingAdmins) {
                        if (item.ev.userUin <= 0) {
                            item.ev.userUin = lookupUin(item.ev.userUid);
                        }
                        (void) EmitNtEvent<Event::Events::GroupAdminChange>(item.ev);
                    }
                    for (auto& item: pendingDecreases) {
                        if (item.ev.userUin <= 0) {
                            item.ev.userUin = lookupUin(item.ev.userUid);
                        }
                        if (item.ev.operatorUin <= 0) {
                            item.ev.operatorUin = lookupUin(item.ev.operatorUid);
                        }
                        (void) EmitNtEvent<Event::Events::GroupMemberDecrease>(item.ev);
                    }
                    for (auto& item: pendingDisbands) {
                        if (item.ev.operatorUin <= 0) {
                            item.ev.operatorUin = lookupUin(item.operatorUid);
                        }
                        (void) EmitNtEvent<Event::Events::GroupDisband>(item.ev);
                    }
                });
    }
}

[[nodiscard]] static auto parseMemberInfoObj(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const std::int64_t           groupId,
                                             std::string                  fallbackUid,
                                             const v8::Local<v8::Object>  o)
        -> std::optional<CloverNT::Nt::GroupMemberInfo> {
    if (ToBool(isolate, GetProperty(ctx, o, "isDelete"), false)) {
        return std::nullopt;
    }
    CloverNT::Nt::GroupMemberInfo cur{};
    cur.groupId = groupId;
    cur.uid     = ToUtf8(isolate, GetProperty(ctx, o, "uid"));
    if (cur.uid.empty()) {
        cur.uid = std::move(fallbackUid);
    }
    if (cur.uid.empty()) {
        return std::nullopt;
    }
    cur.uin = ToInt64(ctx, GetProperty(ctx, o, "uin"));
    if (cur.uin == 0) {
        cur.uin = ResolveUinFromKernelSync(isolate, ctx, cur.uid);
    } else {
        NtStore::instance().recordUidUin(cur.uid, cur.uin);
    }
    cur.nickname               = ToUtf8(isolate, GetProperty(ctx, o, "nick"));
    cur.card                   = ToUtf8(isolate, GetProperty(ctx, o, "cardName"));
    const int roleNum          = ToInt32(ctx, GetProperty(ctx, o, "role"));
    cur.role                   = roleNum == 4 ? "owner" : roleNum == 3 ? "admin" : "member";
    cur.specialTitle           = ToUtf8(isolate, GetProperty(ctx, o, "memberSpecialTitle"));
    cur.specialTitleExpireTime = ToInt64(ctx, GetProperty(ctx, o, "specialTitleExpireTime"));
    cur.joinTime               = ToInt64(ctx, GetProperty(ctx, o, "joinTime"));
    cur.lastSpeakTime          = ToInt64(ctx, GetProperty(ctx, o, "lastSpeakTime"));
    cur.shutUpTimestamp        = ToInt64(ctx, GetProperty(ctx, o, "shutUpTime"));
    cur.level = ToInt32(ctx, GetProperty(ctx, o, "memberRealLevel"), ToInt32(ctx, GetProperty(ctx, o, "memberLevel")));
    cur.unfriendly     = ToInt32(ctx, GetProperty(ctx, o, "creditLevel"), 0) == 1;
    cur.cardChangeable = ToBool(isolate, GetProperty(ctx, o, "userShowFlag"), true);
    if (cur.uin > 0) {
        cur.avatarUrl = FormatUserAvatarUrl(cur.uin);
    }
    return cur;
}

void OnMemberInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 3) {
        return;
    }
    const auto   grpStr  = ToUtf8(isolate, info[0]);
    std::int64_t groupId = 0;
    (void) std::from_chars(grpStr.data(), grpStr.data() + grpStr.size(), groupId);
    if (groupId <= 0) {
        return;
    }
    const auto now = NowUnixSeconds();
    ForEachV8MapOrObject(isolate, ctx, info[2], [&](std::string mapUid, const v8::Local<v8::Value> val) {
        if (!val->IsObject())
            return;
        const auto obj = val.As<v8::Object>();
        if (ToBool(isolate, GetProperty(ctx, obj, "isDelete"), false)) {
            auto delUid = ToUtf8(isolate, GetProperty(ctx, obj, "uid"));
            if (delUid.empty()) {
                delUid = std::move(mapUid);
            }
            if (!delUid.empty()) {
                NtStore::instance().removeGroupMemberSnapshot(groupId, delUid);
            }
            return;
        }
        const auto curOpt = parseMemberInfoObj(isolate, ctx, groupId, std::move(mapUid), obj);
        if (!curOpt) {
            return;
        }
        const auto& cur  = *curOpt;
        const auto  prev = NtStore::instance().upsertGroupMemberSnapshot(groupId, cur);
        if (!prev) {
            return;
        }
        if (prev->card != cur.card) {
            (void) EmitNtEvent<Event::Events::GroupCardChange>(Event::GroupCardChangeEvent{
                    .groupId   = groupId,
                    .userUin   = cur.uin,
                    .oldCard   = prev->card,
                    .newCard   = cur.card,
                    .timestamp = now,
            });
        }
        if (prev->specialTitle != cur.specialTitle) {
            (void) EmitNtEvent<Event::Events::GroupTitleChange>(Event::GroupTitleChangeEvent{
                    .groupId   = groupId,
                    .userUin   = cur.uin,
                    .title     = cur.specialTitle,
                    .timestamp = now,
            });
        }
        if (prev->role != cur.role && (prev->role == "admin" || cur.role == "admin")) {
            (void) EmitNtEvent<Event::Events::GroupAdminChange>(Event::GroupAdminChangeEvent{
                    .groupId   = groupId,
                    .userUin   = cur.uin,
                    .userUid   = cur.uid,
                    .enabled   = cur.role == "admin",
                    .timestamp = now,
            });
        }
        if (prev->shutUpTimestamp != cur.shutUpTimestamp) {
            if (const auto dur = cur.shutUpTimestamp > now ? cur.shutUpTimestamp - now : 0;
                MarkGroupMuteSeen(groupId, cur.uid, dur > 0)) {
                (void) EmitNtEvent<Event::Events::GroupMute>(Event::GroupMuteEvent{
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

void OnShutUpMemberListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 2 || !info[1]->IsArray()) {
        return;
    }
    const auto   grpStr  = ToUtf8(isolate, info[0]);
    std::int64_t groupId = 0;
    (void) std::from_chars(grpStr.data(), grpStr.data() + grpStr.size(), groupId);
    if (groupId <= 0)
        return;
    const auto                                 now = NowUnixSeconds();
    const auto                                 arr = info[1].As<v8::Array>();
    std::vector<CloverNT::Nt::GroupMemberInfo> activeMuted;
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
            if (MarkGroupMuteSeen(groupId, mem.uid, true)) {
                (void) EmitNtEvent<Event::Events::GroupMute>(Event::GroupMuteEvent{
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
        const auto uin = um.uin > 0 ? um.uin : ResolveUinFromKernelSync(isolate, ctx, um.uid);
        if (MarkGroupMuteSeen(groupId, um.uid, false)) {
            (void) EmitNtEvent<Event::Events::GroupMute>(Event::GroupMuteEvent{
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

void OnSearchMemberChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::string           sceneId;
    v8::Local<v8::Value>  infosVal;
    if (info.Length() >= 1 && info[0]->IsString()) {
        sceneId = ToUtf8(isolate, info[0]);
        if (info.Length() >= 3) {
            infosVal = info[2];
        }
    } else if (info.Length() >= 1 && info[0]->IsObject()) {
        const auto o = info[0].As<v8::Object>();
        sceneId      = ToUtf8(isolate, GetProperty(ctx, o, "sceneId"));
        infosVal     = GetProperty(ctx, o, "infos");
    }
    if (sceneId.empty()) {
        return;
    }
    std::vector<CloverNT::Nt::GroupMemberInfo> out;
    if (!infosVal.IsEmpty()) {
        ForEachV8MapOrObject(isolate, ctx, infosVal, [&](std::string mapUid, const v8::Local<v8::Value> val) {
            if (!val->IsObject())
                return;
            const auto o = val.As<v8::Object>();
            if (auto memOpt = parseMemberInfoObj(isolate, ctx, 0, std::move(mapUid), o)) {
                if (const auto base = QueryCachedBaseProfileSync(isolate, ctx, memOpt->uid)) {
                    memOpt->sex = base->sex;
                    memOpt->age = base->age;
                }
                out.push_back(std::move(*memOpt));
            }
        });
    }
    NtEventRouter::instance().fulfillGroupMemberSearch(sceneId, out);
}

void OnGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto updObj = info[0].As<v8::Object>();
    const auto reqId  = ToInt32(ctx, GetProperty(ctx, updObj, "reqId"), -1);
    if (reqId < 0) {
        return;
    }
    if (const auto retCode = ToInt32(ctx, GetProperty(ctx, updObj, "retCode"), 0); retCode != 0) {
        auto msg = ToUtf8(isolate, GetProperty(ctx, updObj, "clientWording"));
        if (msg.empty()) {
            msg = ToUtf8(isolate, GetProperty(ctx, updObj, "retMsg"));
        }
        NtEventRouter::instance().settleGroupFileUpdate(
                reqId,
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     std::format("getGroupFileList failed (retCode={}): {}", retCode, msg),
                                     retCode)));
        return;
    }
    GroupFileBatchResult batch;
    batch.isEnd     = ToBool(isolate, GetProperty(ctx, updObj, "isEnd"), true);
    batch.nextIndex = ToInt32(ctx, GetProperty(ctx, updObj, "nextIndex"), 0);
    if (const auto items = GetProperty(ctx, updObj, "item"); items->IsArray()) {
        const auto arr = items.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            const auto o = elem.As<v8::Object>();
            if (const int type = ToInt32(ctx, GetProperty(ctx, o, "type"), 1); type == 1) {
                if (const auto fiVal = GetProperty(ctx, o, "fileInfo"); fiVal->IsObject()) {
                    const auto fi     = fiVal.As<v8::Object>();
                    const auto sha    = GetProperty(ctx, fi, "sha");
                    const auto md5    = GetProperty(ctx, fi, "md5");
                    auto       fileId = ToUtf8(isolate, GetProperty(ctx, fi, "fileId"));
                    if (auto modelId = ToUtf8(isolate, GetProperty(ctx, fi, "fileModelId"));
                        !fileId.empty() && !modelId.empty() && modelId != "0") {
                        batch.fileModelIds[fileId] = modelId;
                    }
                    batch.items.files.push_back(CloverNT::Nt::GroupFileInfo{
                            .fileId         = std::move(fileId),
                            .fileName       = ToUtf8(isolate, GetProperty(ctx, fi, "fileName")),
                            .fileSize       = ToInt64(ctx, GetProperty(ctx, fi, "fileSize")),
                            .busId          = ToInt32(ctx, GetProperty(ctx, fi, "busId"), 102),
                            .parentFolderId = ToUtf8(isolate, GetProperty(ctx, fi, "parentFolderId")),
                            .uploadTime     = ToInt64(ctx, GetProperty(ctx, fi, "uploadTime")),
                            .deadTime       = ToInt64(ctx, GetProperty(ctx, fi, "deadTime")),
                            .modifyTime     = ToInt64(ctx, GetProperty(ctx, fi, "modifyTime")),
                            .downloadTimes  = ToInt32(ctx, GetProperty(ctx, fi, "downloadTimes")),
                            .uploaderUin    = ToInt64(ctx, GetProperty(ctx, fi, "uploaderUin")),
                            .uploaderName   = ToUtf8(isolate, GetProperty(ctx, fi, "uploaderName")),
                            .sha1 = sha->IsArrayBufferView() ? BytesToHex(ExtractV8Bytes(sha)) : ToUtf8(isolate, sha),
                            .md5  = md5->IsArrayBufferView() ? BytesToHex(ExtractV8Bytes(md5)) : ToUtf8(isolate, md5),
                            .localPath = ToUtf8(isolate, GetProperty(ctx, fi, "localPath")),
                    });
                }
            } else if (type == 2) {
                if (const auto foVal = GetProperty(ctx, o, "folderInfo"); foVal->IsObject()) {
                    const auto fo = foVal.As<v8::Object>();
                    batch.items.folders.push_back(CloverNT::Nt::GroupFolderInfo{
                            .folderId       = ToUtf8(isolate, GetProperty(ctx, fo, "folderId")),
                            .parentFolderId = ToUtf8(isolate, GetProperty(ctx, fo, "parentFolderId")),
                            .folderName     = ToUtf8(isolate, GetProperty(ctx, fo, "folderName")),
                            .createTime     = ToInt64(ctx, GetProperty(ctx, fo, "createTime")),
                            .modifyTime     = ToInt64(ctx, GetProperty(ctx, fo, "modifyTime")),
                            .creatorUin     = ToInt64(ctx, GetProperty(ctx, fo, "createUin")),
                            .creatorName    = ToUtf8(isolate, GetProperty(ctx, fo, "creatorName")),
                            .totalFileCount = ToInt32(ctx, GetProperty(ctx, fo, "totalFileCount")),
                    });
                }
            }
        }
    }
    NtEventRouter::instance().settleGroupFileUpdate(reqId, std::move(batch));
}

void OnSearchGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto resObj   = info[0].As<v8::Object>();
    const auto searchId = ToInt32(ctx, GetProperty(ctx, resObj, "reqId"), -1);
    if (const auto resVal = GetProperty(ctx, resObj, "result"); !resVal.IsEmpty() && resVal->IsObject()) {
        const auto rObj = resVal.As<v8::Object>();
        if (const auto rc = ToInt32(ctx, GetProperty(ctx, rObj, "retCode"), 0); rc != 0) {
            auto msg = ToUtf8(isolate, GetProperty(ctx, rObj, "clientWording"));
            if (msg.empty()) {
                msg = ToUtf8(isolate, GetProperty(ctx, rObj, "retMsg"));
            }
            NtEventRouter::instance().settleGroupFileSearch(
                    searchId,
                    Unexpected(MakeError(ErrorCategory::General,
                                         CommonErrorCode::OperationFailed,
                                         std::format("searchGroupFile failed (retCode={}): {}", rc, msg),
                                         rc)));
            return;
        }
    }
    std::vector<CloverNT::Nt::GroupFileInfo> files;
    if (const auto items = GetProperty(ctx, resObj, "item"); items->IsArray()) {
        const auto arr = items.As<v8::Array>();
        files.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            const auto   fi      = elem.As<v8::Object>();
            const auto   grpCode = ToUtf8(isolate, GetProperty(ctx, fi, "groupCode"));
            auto         fileId  = ToUtf8(isolate, GetProperty(ctx, fi, "fileId"));
            auto         modelId = ToUtf8(isolate, GetProperty(ctx, fi, "fileModelId"));
            std::int64_t gid     = 0;
            (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid);
            if (gid > 0 && !fileId.empty() && !modelId.empty() && modelId != "0") {
                NtStore::instance().recordGroupFileModelId(gid, fileId, modelId);
            }
            files.push_back(CloverNT::Nt::GroupFileInfo{
                    .fileId         = std::move(fileId),
                    .fileName       = ToUtf8(isolate, GetProperty(ctx, fi, "fileName")),
                    .fileSize       = ToInt64(ctx, GetProperty(ctx, fi, "fileSize")),
                    .busId          = ToInt32(ctx, GetProperty(ctx, fi, "busId"), 102),
                    .parentFolderId = "/",
                    .uploadTime     = ToInt64(ctx, GetProperty(ctx, fi, "uploadTime")),
                    .deadTime       = ToInt64(ctx, GetProperty(ctx, fi, "deadTime")),
                    .modifyTime     = ToInt64(ctx, GetProperty(ctx, fi, "modifyTime")),
                    .downloadTimes  = ToInt32(ctx, GetProperty(ctx, fi, "downloadTimes")),
                    .uploaderUin    = ToInt64(ctx, GetProperty(ctx, fi, "uploaderUin")),
                    .uploaderName   = ToUtf8(isolate, GetProperty(ctx, fi, "uploaderName")),
                    .localPath      = ToUtf8(isolate, GetProperty(ctx, fi, "localPath")),
            });
        }
    }
    NtEventRouter::instance().settleGroupFileSearch(searchId, std::move(files));
}

void OnGroupListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx        = isolate->GetCurrentContext();
    const int             updateType = info.Length() >= 1 && info[0]->IsNumber() ? ToInt32(ctx, info[0], -1) : -1;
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
                    const auto grpCode = ToUtf8(isolate, GetProperty(ctx, gObj, "groupCode"));
                    if (std::int64_t gid = 0;
                        std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid).ec == std::errc{} &&
                        gid > 0) {
                        NtStore::instance().removeGroup(gid);
                    }
                } else {
                    UpsertAndDiffGroupObject(isolate, ctx, gObj, true, true);
                }
            }
        }
    }
    NtEventRouter::instance().fulfillGroupListUpdate(NtStore::instance().listGroups());
}

void OnGroupDetailInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    if (info[0]->IsObject() && !info[0]->IsArray()) {
        UpsertAndDiffGroupObject(isolate, ctx, info[0].As<v8::Object>(), false, true);
    } else if (info[0]->IsArray()) {
        const auto arr = info[0].As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                UpsertAndDiffGroupObject(isolate, ctx, elem.As<v8::Object>(), false, true);
            }
        }
    }
}

void OnGroupAllInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    if (info[0]->IsArray()) {
        const auto arr = info[0].As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                UpsertAndDiffGroupObject(isolate, ctx, elem.As<v8::Object>(), false, false);
            }
        }
    } else if (info[0]->IsObject()) {
        UpsertAndDiffGroupObject(isolate, ctx, info[0].As<v8::Object>(), false, false);
    }
}

void OnGetGroupBulletinListResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx     = isolate->GetCurrentContext();
    std::int64_t          groupId = 0;
    if (info.Length() >= 1) {
        groupId = ToInt64(ctx, info[0]);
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
        groupId = ToInt64(ctx, GetProperty(ctx, resObj, "groupCode"));
    }
    std::vector<CloverNT::Nt::GroupAnnouncementInfo> out;
    std::unordered_set<std::string>                  seenIds;
    for (const std::string_view key: {"inst", "feeds"}) {
        const auto feedsVal = GetProperty(ctx, resObj, key);
        if (!feedsVal->IsArray())
            continue;
        const auto arr = feedsVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                if (auto parsed = ParseGroupBulletinFeed(isolate, ctx, elem.As<v8::Object>());
                    parsed.noticeId.empty() || seenIds.insert(parsed.noticeId).second) {
                    out.push_back(std::move(parsed));
                }
            }
        }
    }
    if (groupId > 0) {
        NtStore::instance().setGroupAnnouncements(groupId, out);
        NtEventRouter::instance().fulfillGroupAnnouncements(groupId, out);
    }
}

void OnRecentContactListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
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
                    if (const auto cl = GetProperty(ctx, fo, "changedList"); cl->IsArray()) {
                        for (std::uint32_t j = 0; j < outer->Length(); ++j) {
                            v8::Local<v8::Value> sub;
                            if (outer->Get(ctx, j).ToLocal(&sub) && sub->IsObject()) {
                                if (const auto subArr = GetProperty(ctx, sub.As<v8::Object>(), "changedList");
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
            if (const auto cl = GetProperty(ctx, info[a].As<v8::Object>(), "changedList"); cl->IsArray()) {
                inspectRecentContactArray(isolate, ctx, cl.As<v8::Array>());
            }
        }
    }
}

void OnGuildSelfTinyIdCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    if (info.Length() >= 1) {
        if (const auto tinyId = ToUtf8(isolate, info[0]); !tinyId.empty() && tinyId != "0") {
            NtStore::instance().setGuildSelfTinyId(tinyId);
        }
    }
}

void OnSelfStatusChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    auto       st   = ParseUserStatusV8(isolate, ctx, info[0].As<v8::Object>());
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

void OnStatusUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    ForEachV8MapOrObject(isolate, ctx, info[0], [&](std::string mapUid, const v8::Local<v8::Value> val) {
        if (!val->IsObject())
            return;
        auto st = ParseUserStatusV8(isolate, ctx, val.As<v8::Object>());
        if (st.uid.empty()) {
            st.uid = std::move(mapUid);
        }
        if (st.uin <= 0 && !st.uid.empty()) {
            st.uin = ResolveUinFromKernelSync(isolate, ctx, st.uid);
        }
        if (!st.uid.empty()) {
            NtEventRouter::instance().fulfillUserStatus(st.uid, st);
        }
    });
}

void OnSearchResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto                                  sr      = info[0].As<v8::Object>();
    const auto                                  context = ToUtf8(isolate, GetProperty(ctx, sr, "context"));
    std::vector<CloverNT::Nt::SearchUserResult> out;
    if (const auto rgVal = GetProperty(ctx, sr, "resultGroup"); rgVal->IsArray()) {
        const auto rgArr = rgVal.As<v8::Array>();
        for (std::uint32_t g = 0; g < rgArr->Length(); ++g) {
            v8::Local<v8::Value> gv;
            if (!rgArr->Get(ctx, g).ToLocal(&gv) || !gv->IsObject())
                continue;
            const auto itemsVal = GetProperty(ctx, gv.As<v8::Object>(), "resultItem");
            if (!itemsVal->IsArray())
                continue;
            const auto itemsArr = itemsVal.As<v8::Array>();
            for (std::uint32_t i = 0; i < itemsArr->Length(); ++i) {
                v8::Local<v8::Value> iv;
                if (!itemsArr->Get(ctx, i).ToLocal(&iv) || !iv->IsObject())
                    continue;
                const auto                     io = iv.As<v8::Object>();
                CloverNT::Nt::SearchUserResult item{};
                const auto                     resId = ToUtf8(isolate, GetProperty(ctx, io, "resultId"));
                (void) std::from_chars(resId.data(), resId.data() + resId.size(), item.uin);
                item.nickname  = ToUtf8(isolate, GetProperty(ctx, io, "name"));
                item.avatarUrl = ToUtf8(isolate, GetProperty(ctx, io, "picUrl"));
                if (const auto extStr = ToUtf8(isolate, GetProperty(ctx, io, "extension")); !extStr.empty()) {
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
                    item.avatarUrl = FormatUserAvatarUrl(item.uin);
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
    NtEventRouter::instance().fulfillStrangerSearch(context, out);
}

void OnSearchGroupResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto sr = info[0].As<v8::Object>();
    const auto kw = ToUtf8(isolate, GetProperty(ctx, sr, "keyWord"));
    const auto ec = static_cast<std::uint32_t>(ToInt64(ctx, GetProperty(ctx, sr, "errorode"), 0));
    static constexpr std::array<std::uint32_t, 13> kGroupSearchFatalErrors = {
            1, 2, 3, 257, 258, 260, 513, 514, 769, 1281, 1282, 1297, 1298};
    if (std::ranges::find(kGroupSearchFatalErrors, ec) != kGroupSearchFatalErrors.end()) {
        NtEventRouter::instance().settleGroupSearch(
                kw,
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     std::format("searchGroup failed (errorode={})", ec),
                                     ec)));
        return;
    }
    std::vector<CloverNT::Nt::SearchGroupResult> out;
    if (const auto arrVal = GetProperty(ctx, sr, "groupInfos"); arrVal->IsArray()) {
        const auto arr = arrVal.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            const auto   item    = elem.As<v8::Object>();
            const auto   grpCode = ToUtf8(isolate, GetProperty(ctx, item, "groupCode"));
            std::int64_t gid     = 0;
            (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid);
            if (gid <= 0)
                continue;
            CloverNT::Nt::SearchGroupResult res{.groupId = gid, .avatarUrl = FormatGroupAvatarUrl(gid)};
            if (const auto sgiVal = GetProperty(ctx, item, "searchGroupInfo"); sgiVal->IsObject()) {
                const auto sgi     = sgiVal.As<v8::Object>();
                res.groupName      = ToUtf8(isolate, GetProperty(ctx, sgi, "groupName"));
                res.memberCount    = ToInt32(ctx, GetProperty(ctx, sgi, "memberNum"));
                res.maxMemberCount = ToInt32(ctx, GetProperty(ctx, sgi, "maxMemberNum"));
                res.intro          = ToUtf8(isolate, GetProperty(ctx, sgi, "richFingerMemo"));
                if (res.intro.empty()) {
                    res.intro = ToUtf8(isolate, GetProperty(ctx, sgi, "fingerMemo"));
                }
            }
            out.push_back(std::move(res));
        }
    }
    NtEventRouter::instance().settleGroupSearch(kw, std::move(out));
}

void OnSearchLocalInfoResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto& router = NtEventRouter::instance();
    if (!router.hasLocalInfoSearchWaiters()) {
        return;
    }
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1 || !info[0]->IsObject()) {
        return;
    }
    const auto r  = info[0].As<v8::Object>();
    const auto id = static_cast<std::uint32_t>(ToInt64(ctx, GetProperty(ctx, r, "id"), 0));
    if (!router.hasLocalInfoSearchWaiter(id)) {
        return;
    }
    const auto type = ToInt32(ctx, GetProperty(ctx, r, "type"), 0);
    router.appendLocalInfoSearch(id, type, V8ToJson(isolate, ctx, r));
}

void OnCreateNewCollectionItemSuccessCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::string           cid;
    for (int a = info.Length() - 1; a >= 0; --a) {
        if (!info[a]->IsObject())
            continue;
        const auto o = info[a].As<v8::Object>();
        if (const auto cidInfo = GetProperty(ctx, o, "cidInfo"); cidInfo->IsObject()) {
            cid = ToUtf8(isolate, GetProperty(ctx, cidInfo.As<v8::Object>(), "cid"));
            if (!cid.empty())
                break;
        }
        cid = ToUtf8(isolate, GetProperty(ctx, o, "cid"));
        if (!cid.empty())
            break;
    }
    if (cid.empty()) {
        NtEventRouter::instance().settleCollectionCreated(
                Unexpected(MakeError(ErrorCategory::General,
                                     CommonErrorCode::OperationFailed,
                                     "onCreateNewCollectionItemSuccess returned empty cid")));
        return;
    }
    NtEventRouter::instance().settleCollectionCreated(std::move(cid));
}

void OnNumSettingChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    auto src = info[0];
    if (src->IsObject() && !src->IsMap()) {
        if (const auto inner = GetProperty(ctx, src.As<v8::Object>(), "setting");
            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
            src = inner;
        }
    }
    std::unordered_map<std::int32_t, std::int32_t> patch;
    ForEachV8MapOrObject(isolate, ctx, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
        if (std::int32_t keyNum = 0; std::from_chars(k.data(), k.data() + k.size(), keyNum).ec == std::errc{}) {
            patch[keyNum] = ToInt32(ctx, v, 0);
        }
    });
    NtEventRouter::instance().fulfillNumSettings(patch);
}

void OnProfileSimpleChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    auto profilesVal = info[0];
    if (profilesVal->IsObject() && !profilesVal->IsMap()) {
        if (const auto inner = GetProperty(ctx, profilesVal.As<v8::Object>(), "profiles");
            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
            profilesVal = inner;
        }
    }
    const auto ts = NowUnixSeconds();
    ForEachV8MapOrObject(isolate, ctx, profilesVal, [&](const std::string& uidKey, const v8::Local<v8::Value> v) {
        if (!v->IsObject()) {
            return;
        }
        const auto userObj = v.As<v8::Object>();
        const auto vasVal  = GetProperty(ctx, userObj, "vasInfo");
        if (vasVal.IsEmpty() || !vasVal->IsObject()) {
            return;
        }
        auto parsed = ParseUserVasInfoV8(isolate, ctx, vasVal.As<v8::Object>());
        if (parsed.uid.empty()) {
            parsed.uid = ToUtf8(isolate, GetProperty(ctx, userObj, "uid"));
            if (parsed.uid.empty()) {
                parsed.uid = uidKey;
            }
        }
        if (parsed.uin <= 0) {
            parsed.uin = ToInt64(ctx, GetProperty(ctx, userObj, "uin"), 0);
            if (parsed.uin <= 0 && !parsed.uid.empty()) {
                parsed.uin = NtStore::instance().getUin(parsed.uid);
            }
        } else if (!parsed.uid.empty()) {
            NtStore::instance().recordUidUin(parsed.uid, parsed.uin);
        }
        (void) NtEventRouterAccess::publish<Event::Events::VasProfileChange>(Event::VasProfileChangedEvent{
                .vasInfo   = std::move(parsed),
                .timestamp = ts,
        });
    });
}

void OnVipDataFlagChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::int64_t          uin = 0;
    if (info.Length() >= 1) {
        if (info[0]->IsObject()) {
            uin = ToInt64(ctx, GetProperty(ctx, info[0].As<v8::Object>(), "uin"), 0);
        } else {
            uin = ToInt64(ctx, info[0], 0);
        }
    }
    (void) NtEventRouterAccess::publish<Event::Events::VasVipDataChange>(Event::VasVipDataChangedEvent{
            .uin       = uin,
            .timestamp = NowUnixSeconds(),
    });
}

void OnVasMaterialChangedByPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    std::int64_t          bid = 0;
    std::string           scid;
    if (info.Length() >= 2 && (info[0]->IsNumber() || info[0]->IsBigInt()) && info[1]->IsString()) {
        bid  = ToInt64(ctx, info[0], 0);
        scid = ToUtf8(isolate, info[1]);
    } else if (info.Length() >= 1 && info[0]->IsObject()) {
        const auto o = info[0].As<v8::Object>();
        bid          = ToInt64(ctx, GetProperty(ctx, o, "bid"), 0);
        scid         = ToUtf8(isolate, GetProperty(ctx, o, "scid"));
    }
    if (scid.empty() && bid == 0) {
        return;
    }
    (void) NtEventRouterAccess::publish<Event::Events::VasMaterialPush>(Event::VasMaterialChangedEvent{
            .bid       = bid,
            .scid      = std::move(scid),
            .timestamp = NowUnixSeconds(),
    });
}

void OnSkinThemeInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const                 isolate = info.GetIsolate();
    const v8::HandleScope       hs(isolate);
    const auto                  ctx = isolate->GetCurrentContext();
    CloverNT::Nt::SkinThemeInfo theme{};
    if (info.Length() >= 1 && info[0]->IsObject()) {
        theme = ParseSkinThemeInfoV8(isolate, ctx, info[0].As<v8::Object>());
    }
    (void) NtEventRouterAccess::publish<Event::Events::VasThemeChange>(Event::VasThemeChangedEvent{
            .theme     = std::move(theme),
            .timestamp = NowUnixSeconds(),
    });
}

void OnVasGroupUserQuotasChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const                         isolate = info.GetIsolate();
    const v8::HandleScope               hs(isolate);
    const auto                          ctx = isolate->GetCurrentContext();
    CloverNT::Nt::GroupUpgradeQuotaInfo quotas{};
    if (info.Length() >= 1 && info[0]->IsObject()) {
        quotas = ParseGroupUpgradeQuotasV8(isolate, ctx, info[0].As<v8::Object>());
    }
    (void) NtEventRouterAccess::publish<Event::Events::VasGroupQuotaChange>(Event::VasGroupQuotaChangedEvent{
            .quotas    = std::move(quotas),
            .timestamp = NowUnixSeconds(),
    });
}

void OnGuildUserAvatarPendantsUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
    auto* const           isolate = info.GetIsolate();
    const v8::HandleScope hs(isolate);
    const auto            ctx = isolate->GetCurrentContext();
    if (info.Length() < 1) {
        return;
    }
    auto src = info[0];
    if (src->IsObject() && !src->IsMap()) {
        if (const auto inner = GetProperty(ctx, src.As<v8::Object>(), "avatarPendants");
            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
            src = inner;
        }
    }
    std::map<std::string, std::string> urls;
    ForEachV8MapOrObject(isolate, ctx, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
        if (!k.empty() && v->IsString()) {
            urls[k] = Protocol::BuildGuildFullAvatarPendantUrl(ToUtf8(isolate, v));
        }
    });
    if (!urls.empty()) {
        (void) NtEventRouterAccess::publish<Event::Events::GuildPendantUpdate>(Event::GuildAvatarPendantsUpdatedEvent{
                .pendantUrls = std::move(urls),
                .timestamp   = NowUnixSeconds(),
        });
    }
}

} // namespace CloverNT::Core::Nt::RouterDetail
