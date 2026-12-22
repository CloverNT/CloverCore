#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::FileMediaDetail;

namespace {

    [[nodiscard]] auto ParseRecentContactObj(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  io) -> RecentContactItem {
        auto contactId = ToIdString(isolate, ctx, GetProperty(ctx, io, "contactId"));
        if (contactId.empty()) {
            contactId = ToIdString(isolate, ctx, GetProperty(ctx, io, "id"));
        }
        auto peerName = ToUtf8(isolate, GetProperty(ctx, io, "peerName"));
        if (peerName.empty()) {
            peerName = ToUtf8(isolate, GetProperty(ctx, io, "sendNickName"));
        }
        const auto chatType = ToInt32(ctx, GetProperty(ctx, io, "chatType"));
        auto       peerUid  = ToUtf8(isolate, GetProperty(ctx, io, "peerUid"));
        auto       peerUin  = ToInt64(ctx, GetProperty(ctx, io, "peerUin"));
        if (peerUin == 0 && !peerUid.empty()) {
            if (chatType == 2) {
                (void) std::from_chars(peerUid.data(), peerUid.data() + peerUid.size(), peerUin);
            } else {
                peerUin = ResolveUinFromKernelSync(isolate, ctx, peerUid);
            }
        }
        std::string summary;
        if (const auto absArr = GetProperty(ctx, io, "abstractContent"); absArr->IsArray()) {
            const auto arr = absArr.As<v8::Array>();
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> av;
                if (arr->Get(ctx, i).ToLocal(&av) && av->IsObject()) {
                    summary += ToUtf8(isolate, GetProperty(ctx, av.As<v8::Object>(), "content"));
                }
            }
        }
        const bool pinned = ToInt32(ctx, GetProperty(ctx, io, "topFlag")) != 0;
        if (!peerUid.empty()) {
            NtStore::instance().setRecentPinnedState(chatType, peerUid, pinned);
        }
        return RecentContactItem{
                .contactId   = std::move(contactId),
                .chatType    = chatType,
                .peerUid     = std::move(peerUid),
                .peerUin     = peerUin,
                .peerName    = std::move(peerName),
                .remark      = ToUtf8(isolate, GetProperty(ctx, io, "remark")),
                .msgId       = ToIdString(isolate, ctx, GetProperty(ctx, io, "msgId")),
                .msgTime     = ToInt64(ctx, GetProperty(ctx, io, "msgTime")),
                .unreadCount = ToInt64(ctx, GetProperty(ctx, io, "unreadCnt")),
                .pinned      = pinned,
                .summary     = std::move(summary),
        };
    }

    [[nodiscard]] auto ExtractRecentContacts(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Value>   val,
                                             const std::int32_t           count) -> std::vector<RecentContactItem> {
        if (val.IsEmpty() || (!val->IsObject() && !val->IsArray())) {
            return {};
        }

        v8::Local<v8::Array>                         itemsArr;
        std::unordered_map<std::string, std::size_t> rankById;

        if (val->IsArray()) {
            itemsArr = val.As<v8::Array>();
        } else {
            const auto root = val.As<v8::Object>();
            if (const auto resVal = GetProperty(ctx, root, "result");
                !resVal.IsEmpty() && (resVal->IsNumber() || resVal->IsBigInt()) && ToInt32(ctx, resVal) != 0) {
                return {};
            }

            const auto                  infoVal = GetProperty(ctx, root, "info");
            const v8::Local<v8::Object> infoObj =
                    !infoVal.IsEmpty() && infoVal->IsObject() ? infoVal.As<v8::Object>() : v8::Local<v8::Object>{};

            const std::array candidates = {
                    infoObj.IsEmpty() ? v8::Local<v8::Value>{} : GetProperty(ctx, infoObj, "changedList"),
                    GetProperty(ctx, root, "changedList"),
                    GetProperty(ctx, root, "details"),
            };
            for (const auto& cand: candidates) {
                if (!cand.IsEmpty() && cand->IsArray() && cand.As<v8::Array>()->Length() > 0) {
                    itemsArr = cand.As<v8::Array>();
                    break;
                }
            }

            auto sortedVal =
                    infoObj.IsEmpty() ? v8::Local<v8::Value>{} : GetProperty(ctx, infoObj, "sortedContactList");
            if (sortedVal.IsEmpty() || !sortedVal->IsArray()) {
                sortedVal = GetProperty(ctx, root, "sortedContactList");
            }
            if (!sortedVal.IsEmpty() && sortedVal->IsArray()) {
                const auto sortedArr = sortedVal.As<v8::Array>();
                rankById.reserve(sortedArr->Length());
                for (std::uint32_t i = 0; i < sortedArr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (sortedArr->Get(ctx, i).ToLocal(&elem) && !elem.IsEmpty()) {
                        if (auto key = ToIdString(isolate, ctx, elem); !key.empty()) {
                            rankById.try_emplace(std::move(key), static_cast<std::size_t>(i));
                        }
                    }
                }
            }
        }

        if (itemsArr.IsEmpty() || itemsArr->Length() == 0) {
            return {};
        }

        std::vector<RecentContactItem> out;
        out.reserve(itemsArr->Length());
        for (std::uint32_t i = 0; i < itemsArr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (itemsArr->Get(ctx, i).ToLocal(&item) && !item.IsEmpty() && item->IsObject()) {
                out.push_back(ParseRecentContactObj(isolate, ctx, item.As<v8::Object>()));
            }
        }

        auto rankOf = [&](const RecentContactItem& item) -> std::size_t {
            if (!rankById.empty()) {
                if (!item.contactId.empty()) {
                    if (const auto it = rankById.find(item.contactId); it != rankById.end()) {
                        return it->second;
                    }
                }
                if (!item.peerUid.empty()) {
                    if (const auto it = rankById.find(item.peerUid); it != rankById.end()) {
                        return it->second;
                    }
                }
            }
            return static_cast<std::size_t>(-1);
        };

        std::ranges::stable_sort(out, [&](const RecentContactItem& a, const RecentContactItem& b) {
            const auto ra = rankOf(a);
            const auto rb = rankOf(b);
            if (ra != rb) {
                return ra < rb;
            }
            if (a.pinned != b.pinned) {
                return a.pinned > b.pinned;
            }
            return a.msgTime > b.msgTime;
        });

        if (count > 0 && out.size() > static_cast<std::size_t>(count)) {
            out.resize(static_cast<std::size_t>(count));
        }
        return out;
    }

    [[nodiscard]] auto TrySyncRecentContacts(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  rcSvc,
                                             const std::int32_t           count) -> std::vector<RecentContactItem> {
        if (rcSvc.IsEmpty()) {
            return {};
        }
        if (count > 0) {
            v8::Local<v8::Value> limitArgs[1] = {v8::Integer::New(isolate, count)};
            if (const auto syncLim = CallMethod(ctx, rcSvc, "getRecentContactListSyncLimit", limitArgs); syncLim) {
                if (auto out = ExtractRecentContacts(isolate, ctx, *syncLim, count); !out.empty()) {
                    return out;
                }
            }
        }
        if (const auto syncAll = CallMethod(ctx, rcSvc, "getRecentContactListSync"); syncAll) {
            if (auto out = ExtractRecentContacts(isolate, ctx, *syncAll, count); !out.empty()) {
                return out;
            }
        }
        return {};
    }

    void FallbackRecentContacts(v8::Isolate*                                          isolate,
                                const v8::Local<v8::Context>                          ctx,
                                const std::int32_t                                    count,
                                const Async::Promise<std::vector<RecentContactItem>>& p) {
        const auto rcSvc = NtSessionBridge::instance().getService(isolate, ctx, "getRecentContactService");
        if (rcSvc.IsEmpty()) {
            p.reject(MakeError(
                    ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RecentContactService unavailable"));
            return;
        }
        const auto infosRes = CallMethod(ctx, rcSvc, "getRecentContactInfos");
        if (!infosRes) {
            p.resolve(TrySyncRecentContacts(isolate, ctx, rcSvc, count));
            return;
        }
        AttachV8PromiseContinuation(
                isolate,
                ctx,
                *infosRes,
                [isolate, count, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    auto out = ExtractRecentContacts(isolate, c, v, count);
                    if (out.empty()) {
                        const auto svc = NtSessionBridge::instance().getService(isolate, c, "getRecentContactService");
                        out            = TrySyncRecentContacts(isolate, c, svc, count);
                    }
                    p.resolve(std::move(out));
                },
                [count, p](const std::string&) mutable {
                    const bool posted = NtSessionBridge::instance().executeOnJsThread(
                            [count, p](v8::Isolate* iso, const v8::Local<v8::Context> c) mutable {
                                const auto svc =
                                        NtSessionBridge::instance().getService(iso, c, "getRecentContactService");
                                p.resolve(TrySyncRecentContacts(iso, c, svc, count));
                            });
                    if (!posted) {
                        p.resolve({});
                    }
                });
    }
} // namespace

auto RecentService::getList(const std::int32_t count) const -> Async::Future<std::vector<RecentContactItem>> {
    return NtSessionBridge::instance().runAsync<std::vector<RecentContactItem>>(
            [count](v8::Isolate*                                          iso,
                    const v8::Local<v8::Context>                          ctx,
                    const Async::Promise<std::vector<RecentContactItem>>& p) {
                const auto rcSvc = NtSessionBridge::instance().getService(iso, ctx, "getRecentContactService");
                if (rcSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RecentContactService unavailable"));
                    return;
                }
                const std::int32_t   snapCount   = count > 0 ? count : 1000;
                v8::Local<v8::Value> snapArgs[1] = {v8::Integer::New(iso, snapCount)};
                const auto           res         = CallMethod(ctx, rcSvc, "getRecentContactListSnapShot", snapArgs);
                if (!res) {
                    FallbackRecentContacts(iso, ctx, count, p);
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, count, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto out = ExtractRecentContacts(iso, c, v, count); !out.empty()) {
                                p.resolve(std::move(out));
                                return;
                            }
                            FallbackRecentContacts(iso, c, count, p);
                        },
                        [count, p](const std::string&) mutable {
                            const bool posted = NtSessionBridge::instance().executeOnJsThread(
                                    [count, p](v8::Isolate* iso2, const v8::Local<v8::Context> c2) mutable {
                                        FallbackRecentContacts(iso2, c2, count, p);
                                    });
                            if (!posted) {
                                p.resolve({});
                            }
                        });
            });
}

auto RecentService::setPinned(Peer peer, const bool pinned) const -> Async::Future<> {
    return NtSessionBridge::instance().runAsync<void>([peer = std::move(peer), pinned](v8::Isolate*                 iso,
                                                                                       const v8::Local<v8::Context> ctx,
                                                                                       const Async::Promise<>&      p) {
        if (peer.peerUid.empty()) {
            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty peerUid"));
            return;
        }

        Expected<v8::Local<v8::Value>> callRes =
                Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "pin service unavailable"));
        std::string opName = "setTop";

        if (peer.chatType == static_cast<std::int32_t>(ChatType::Group)) {
            const auto grpSvc = ResolveKernelService(iso, ctx, "GroupService");
            if (grpSvc.IsEmpty()) {
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                return;
            }
            v8::Local<v8::Value> args[2] = {V8Str(iso, peer.peerUid), v8::Boolean::New(iso, pinned)};
            callRes                      = CallMethod(ctx, grpSvc, "setTop", args);
        } else if (peer.chatType == static_cast<std::int32_t>(ChatType::Private)) {
            const auto buddySvc = ResolveKernelService(iso, ctx, "BuddyService");
            bool       isFriend = false;
            if (!buddySvc.IsEmpty()) {
                v8::Local<v8::Value> chkArgs[1] = {V8Str(iso, peer.peerUid)};
                if (const auto chk = CallMethod(ctx, buddySvc, "isBuddy", chkArgs); chk && !chk->IsEmpty()) {
                    isFriend = ToBool(iso, *chk, false);
                }
            }
            if (isFriend) {
                v8::Local<v8::Value> args[2] = {V8Str(iso, peer.peerUid), v8::Boolean::New(iso, pinned)};
                callRes                      = CallMethod(ctx, buddySvc, "setTop", args);
            } else if (const auto msgSvc = ResolveKernelService(iso, ctx, "MsgService"); !msgSvc.IsEmpty()) {
                opName                       = "setContactLocalTop";
                v8::Local<v8::Value> args[2] = {MakeV8Peer(iso, ctx, peer), v8::Boolean::New(iso, pinned)};
                callRes                      = CallMethod(ctx, msgSvc, "setContactLocalTop", args);
            }
        } else if (peer.chatType >= 99 && peer.chatType <= 117) {
            const auto rcSvc = ResolveKernelService(iso, ctx, "RecentContactService");
            if (rcSvc.IsEmpty()) {
                p.reject(MakeError(
                        ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RecentContactService unavailable"));
                return;
            }
            opName            = "setContactListTop";
            const auto uinVal = ResolveUinFromKernelSync(iso, ctx, peer.peerUid);
            const auto item   = v8::Object::New(iso);
            SetPropertyInt(ctx, item, "chatType", peer.chatType);
            SetPropertyStr(ctx, item, "uin", std::to_string(uinVal));
            SetPropertyStr(ctx, item, "uid", peer.peerUid);
            SetPropertyStr(ctx, item, "groupCode", "");
            const auto arr = v8::Array::New(iso, 1);
            (void) arr->Set(ctx, 0, item);
            v8::Local<v8::Value> args[2] = {v8::Boolean::New(iso, pinned), arr};
            callRes                      = CallMethod(ctx, rcSvc, "setContactListTop", args);
        } else {
            const auto msgSvc = ResolveKernelService(iso, ctx, "MsgService");
            if (msgSvc.IsEmpty()) {
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                return;
            }
            opName                       = "setContactLocalTop";
            v8::Local<v8::Value> args[2] = {MakeV8Peer(iso, ctx, peer), v8::Boolean::New(iso, pinned)};
            callRes                      = CallMethod(ctx, msgSvc, "setContactLocalTop", args);
        }

        if (!callRes) {
            p.reject(callRes.error());
            return;
        }
        AttachV8PromiseContinuation(
                iso,
                ctx,
                *callRes,
                [iso, opName, peer, pinned, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = CheckNtCallResult(iso, c, v, opName); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    NtStore::instance().setRecentPinnedState(peer.chatType, peer.peerUid, pinned);
                    p.resolve();
                },
                [p](const std::string& err) mutable {
                    p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto RecentService::deleteRecentContact(Peer peer) const -> Async::Future<> {
    return CallKernelVoid("RecentContactService",
                          "deleteRecentContactsVer2",
                          [peer = std::move(peer)](v8::Isolate*                       iso,
                                                   const v8::Local<v8::Context>       ctx,
                                                   std::vector<v8::Local<v8::Value>>& args) {
                              const auto arr = v8::Array::New(iso, 1);
                              (void) arr->Set(ctx, 0, MakeV8Peer(iso, ctx, peer));
                              args.emplace_back(arr);
                          });
}

auto RecentService::clearRecentContacts() const -> Async::Future<> {
    return CallKernelVoid("RecentContactService",
                          "clearRecentContacts",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto RecentService::markRead(Peer peer) const -> Async::Future<> {
    return Client().message().markPeerRead(std::move(peer));
}

auto RecentService::getUnreadCount() const -> Async::Future<std::int64_t> {
    auto direct = co_await NtSessionBridge::instance().runAsync<std::int64_t>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::int64_t>& p) {
                if (const auto rcSvc = NtSessionBridge::instance().getService(iso, ctx, "getRecentContactService");
                    !rcSvc.IsEmpty()) {
                    if (const auto mapRes = CallMethod(ctx, rcSvc, "getMsgUnreadCount");
                        mapRes && !mapRes->IsEmpty() && !(*mapRes)->IsUndefined() && !(*mapRes)->IsNull() &&
                        ((*mapRes)->IsMap() || (*mapRes)->IsObject())) {
                        std::int64_t total = 0;
                        ForEachV8MapOrObject(
                                iso, ctx, *mapRes, [&](const std::string&, const v8::Local<v8::Value> cntVal) {
                                    total += ToInt64(ctx, cntVal);
                                });
                        p.resolve(total);
                        return;
                    }
                }
                p.resolve(-1);
            });
    if (direct && *direct >= 0) {
        co_return *direct;
    }
    auto list = co_await getList(0);
    if (!list) {
        co_return Unexpected(list.error());
    }
    std::int64_t total = 0;
    for (const auto& c: *list) {
        total += c.unreadCount;
    }
    co_return total;
}

} // namespace CloverNT::Nt
