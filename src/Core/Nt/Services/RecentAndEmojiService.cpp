#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace FileMediaDetail;

namespace {

    [[nodiscard]] auto parseRecentContactObj(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  io) -> Nt::RecentContactItem {
        auto contactId = toIdString(isolate, ctx, getProp(ctx, io, "contactId"));
        if (contactId.empty()) {
            contactId = toIdString(isolate, ctx, getProp(ctx, io, "id"));
        }
        auto peerName = toUtf8(isolate, getProp(ctx, io, "peerName"));
        if (peerName.empty()) {
            peerName = toUtf8(isolate, getProp(ctx, io, "sendNickName"));
        }
        const auto chatType = toInt32(ctx, getProp(ctx, io, "chatType"));
        auto       peerUid  = toUtf8(isolate, getProp(ctx, io, "peerUid"));
        auto       peerUin  = toInt64(ctx, getProp(ctx, io, "peerUin"));
        if (peerUin == 0 && !peerUid.empty()) {
            if (chatType == 2) {
                (void) std::from_chars(peerUid.data(), peerUid.data() + peerUid.size(), peerUin);
            } else {
                peerUin = resolveUinFromKernelSync(isolate, ctx, peerUid);
            }
        }
        std::string summary;
        if (const auto absArr = getProp(ctx, io, "abstractContent"); absArr->IsArray()) {
            const auto arr = absArr.As<v8::Array>();
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> av;
                if (arr->Get(ctx, i).ToLocal(&av) && av->IsObject()) {
                    summary += toUtf8(isolate, getProp(ctx, av.As<v8::Object>(), "content"));
                }
            }
        }
        const bool pinned = toInt32(ctx, getProp(ctx, io, "topFlag")) != 0;
        if (!peerUid.empty()) {
            NtStore::instance().setRecentPinnedState(chatType, peerUid, pinned);
        }
        return Nt::RecentContactItem{
                .contactId   = std::move(contactId),
                .chatType    = chatType,
                .peerUid     = std::move(peerUid),
                .peerUin     = peerUin,
                .peerName    = std::move(peerName),
                .remark      = toUtf8(isolate, getProp(ctx, io, "remark")),
                .msgId       = toIdString(isolate, ctx, getProp(ctx, io, "msgId")),
                .msgTime     = toInt64(ctx, getProp(ctx, io, "msgTime")),
                .unreadCount = toInt64(ctx, getProp(ctx, io, "unreadCnt")),
                .pinned      = pinned,
                .summary     = std::move(summary),
        };
    }

    [[nodiscard]] auto extractRecentContacts(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Value>   val,
                                             const std::int32_t           count) -> std::vector<Nt::RecentContactItem> {
        if (val.IsEmpty() || (!val->IsObject() && !val->IsArray())) {
            return {};
        }

        v8::Local<v8::Array>                         itemsArr;
        std::unordered_map<std::string, std::size_t> rankById;

        if (val->IsArray()) {
            itemsArr = val.As<v8::Array>();
        } else {
            const auto root = val.As<v8::Object>();
            if (const auto resVal = getProp(ctx, root, "result");
                !resVal.IsEmpty() && (resVal->IsNumber() || resVal->IsBigInt()) && toInt32(ctx, resVal) != 0) {
                return {};
            }

            const auto                  infoVal = getProp(ctx, root, "info");
            const v8::Local<v8::Object> infoObj =
                    !infoVal.IsEmpty() && infoVal->IsObject() ? infoVal.As<v8::Object>() : v8::Local<v8::Object>{};

            const std::array candidates = {
                    infoObj.IsEmpty() ? v8::Local<v8::Value>{} : getProp(ctx, infoObj, "changedList"),
                    getProp(ctx, root, "changedList"),
                    getProp(ctx, root, "details"),
            };
            for (const auto& cand: candidates) {
                if (!cand.IsEmpty() && cand->IsArray() && cand.As<v8::Array>()->Length() > 0) {
                    itemsArr = cand.As<v8::Array>();
                    break;
                }
            }

            auto sortedVal = infoObj.IsEmpty() ? v8::Local<v8::Value>{} : getProp(ctx, infoObj, "sortedContactList");
            if (sortedVal.IsEmpty() || !sortedVal->IsArray()) {
                sortedVal = getProp(ctx, root, "sortedContactList");
            }
            if (!sortedVal.IsEmpty() && sortedVal->IsArray()) {
                const auto sortedArr = sortedVal.As<v8::Array>();
                rankById.reserve(sortedArr->Length());
                for (std::uint32_t i = 0; i < sortedArr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (sortedArr->Get(ctx, i).ToLocal(&elem) && !elem.IsEmpty()) {
                        if (auto key = toIdString(isolate, ctx, elem); !key.empty()) {
                            rankById.try_emplace(std::move(key), static_cast<std::size_t>(i));
                        }
                    }
                }
            }
        }

        if (itemsArr.IsEmpty() || itemsArr->Length() == 0) {
            return {};
        }

        std::vector<Nt::RecentContactItem> out;
        out.reserve(itemsArr->Length());
        for (std::uint32_t i = 0; i < itemsArr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (itemsArr->Get(ctx, i).ToLocal(&item) && !item.IsEmpty() && item->IsObject()) {
                out.push_back(parseRecentContactObj(isolate, ctx, item.As<v8::Object>()));
            }
        }

        auto rankOf = [&](const Nt::RecentContactItem& item) -> std::size_t {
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

        std::ranges::stable_sort(out, [&](const Nt::RecentContactItem& a, const Nt::RecentContactItem& b) {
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

    [[nodiscard]] auto trySyncRecentContacts(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  rcSvc,
                                             const std::int32_t           count) -> std::vector<Nt::RecentContactItem> {
        if (rcSvc.IsEmpty()) {
            return {};
        }
        if (count > 0) {
            v8::Local<v8::Value> limitArgs[1] = {v8::Integer::New(isolate, count)};
            if (const auto syncLim = callMethod(ctx, rcSvc, "getRecentContactListSyncLimit", limitArgs); syncLim) {
                if (auto out = extractRecentContacts(isolate, ctx, *syncLim, count); !out.empty()) {
                    return out;
                }
            }
        }
        if (const auto syncAll = callMethod(ctx, rcSvc, "getRecentContactListSync"); syncAll) {
            if (auto out = extractRecentContacts(isolate, ctx, *syncAll, count); !out.empty()) {
                return out;
            }
        }
        return {};
    }

    void fallbackRecentContacts(v8::Isolate*                                              isolate,
                                const v8::Local<v8::Context>                              ctx,
                                const std::int32_t                                        count,
                                const Async::Promise<std::vector<Nt::RecentContactItem>>& p) {
        const auto rcSvc = NtSessionBridge::instance().getService(isolate, ctx, "getRecentContactService");
        if (rcSvc.IsEmpty()) {
            p.reject(makeError(
                    ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RecentContactService unavailable"));
            return;
        }
        const auto infosRes = callMethod(ctx, rcSvc, "getRecentContactInfos");
        if (!infosRes) {
            p.resolve(trySyncRecentContacts(isolate, ctx, rcSvc, count));
            return;
        }
        attachV8PromiseContinuation(
                isolate,
                ctx,
                *infosRes,
                [isolate, count, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    auto out = extractRecentContacts(isolate, c, v, count);
                    if (out.empty()) {
                        const auto svc = NtSessionBridge::instance().getService(isolate, c, "getRecentContactService");
                        out            = trySyncRecentContacts(isolate, c, svc, count);
                    }
                    p.resolve(std::move(out));
                },
                [count, p](const std::string&) mutable {
                    const bool posted = NtSessionBridge::instance().executeOnJsThread(
                            [count, p](v8::Isolate* iso, const v8::Local<v8::Context> c) mutable {
                                const auto svc =
                                        NtSessionBridge::instance().getService(iso, c, "getRecentContactService");
                                p.resolve(trySyncRecentContacts(iso, c, svc, count));
                            });
                    if (!posted) {
                        p.resolve({});
                    }
                });
    }

    [[nodiscard]] auto decryptMarketFaceIfNeeded(const std::filesystem::path& rawPath, const std::string_view emojiId)
            -> std::filesystem::path {
        if (inspectImageFile(rawPath).valid) {
            return rawPath;
        }
        std::ifstream ifs(rawPath, std::ios::binary | std::ios::ate);
        if (!ifs) {
            return rawPath;
        }
        const auto size = ifs.tellg();
        if (size < 8 || size > 32 * 1024 * 1024) {
            return rawPath;
        }
        std::vector<std::uint8_t> buf(size);
        ifs.seekg(0, std::ios::beg);
        if (!ifs.read(reinterpret_cast<char*>(buf.data()), size)) {
            return rawPath;
        }
        for (std::size_t base = 0; base < buf.size(); base += 50u) {
            const std::size_t limit = std::min<std::size_t>(20u, buf.size() - base);
            for (std::size_t j = 0; j < limit; ++j) {
                buf[base + j] = static_cast<std::uint8_t>(~buf[base + j]);
            }
        }
        const auto img = inspectImage(buf);
        if (!img.valid) {
            return rawPath;
        }
        const auto      outDir  = Host::dataDirectory() / "temp_media" / "market_face";
        const auto      outName = std::format("{}.{}", sanitizeFileName(std::string{emojiId}, "face"), img.extension);
        const auto      outPath = outDir / utf8ToPath(outName);
        std::error_code ec;
        std::filesystem::create_directories(outDir, ec);
        std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            return rawPath;
        }
        ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        ofs.flush();
        if (!ofs) {
            return rawPath;
        }
        return outPath;
    }

    [[nodiscard]] auto parseOcrDetections(v8::Isolate*                 iso,
                                          const v8::Local<v8::Context> c,
                                          const v8::Local<v8::Object>  root) -> Nt::OcrResult {
        Nt::OcrResult out{};
        if (const auto items = getProp(c, root, "result"); items->IsArray()) {
            const auto arr = items.As<v8::Array>();
            out.detections.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> tv;
                if (!arr->Get(c, i).ToLocal(&tv) || !tv->IsObject()) {
                    continue;
                }
                const auto to   = tv.As<v8::Object>();
                const auto line = toUtf8(iso, getProp(c, to, "text"));
                if (!out.fullText.empty()) {
                    out.fullText += '\n';
                }
                out.fullText += line;
                std::int32_t conf = 0;
                if (const auto scVal = getProp(c, to, "score"); !scVal.IsEmpty() && scVal->IsNumber()) {
                    const double d = scVal->NumberValue(c).FromMaybe(0.0);
                    conf           = d <= 1.0 ? static_cast<std::int32_t>(std::lround(d * 100.0))
                                              : static_cast<std::int32_t>(std::lround(d));
                } else if (const auto sc = toUtf8(iso, scVal); !sc.empty()) {
                    try {
                        const double d = std::stod(sc);
                        conf           = d <= 1.0 ? static_cast<std::int32_t>(std::lround(d * 100.0))
                                                  : static_cast<std::int32_t>(std::lround(d));
                    } catch (...) {}
                }
                out.detections.push_back(Nt::OcrTextDetection{
                        .text       = line,
                        .confidence = conf,
                });
            }
        }
        return out;
    }

} // namespace

auto NtEngineServiceBackend::getRecentList(const std::int32_t count)
        -> Async::Future<std::vector<Nt::RecentContactItem>> {
    return NtSessionBridge::instance().runAsync<std::vector<Nt::RecentContactItem>>(
            [count](v8::Isolate*                                              iso,
                    const v8::Local<v8::Context>                              ctx,
                    const Async::Promise<std::vector<Nt::RecentContactItem>>& p) {
                const auto rcSvc = NtSessionBridge::instance().getService(iso, ctx, "getRecentContactService");
                if (rcSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RecentContactService unavailable"));
                    return;
                }
                const std::int32_t   snapCount   = count > 0 ? count : 1000;
                v8::Local<v8::Value> snapArgs[1] = {v8::Integer::New(iso, snapCount)};
                const auto           res         = callMethod(ctx, rcSvc, "getRecentContactListSnapShot", snapArgs);
                if (!res) {
                    fallbackRecentContacts(iso, ctx, count, p);
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, count, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto out = extractRecentContacts(iso, c, v, count); !out.empty()) {
                                p.resolve(std::move(out));
                                return;
                            }
                            fallbackRecentContacts(iso, c, count, p);
                        },
                        [count, p](const std::string&) mutable {
                            const bool posted = NtSessionBridge::instance().executeOnJsThread(
                                    [count, p](v8::Isolate* iso2, const v8::Local<v8::Context> c2) mutable {
                                        fallbackRecentContacts(iso2, c2, count, p);
                                    });
                            if (!posted) {
                                p.resolve({});
                            }
                        });
            });
}

auto NtEngineServiceBackend::setRecentPinned(Nt::Peer peer, const bool pinned) -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>([peer = std::move(peer), pinned](v8::Isolate*                 iso,
                                                                                       const v8::Local<v8::Context> ctx,
                                                                                       const Async::Promise<>&      p) {
        if (peer.peerUid.empty()) {
            p.reject(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty peerUid"));
            return;
        }

        Expected<v8::Local<v8::Value>> callRes =
                unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "pin service unavailable"));
        std::string opName = "setTop";

        if (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group)) {
            const auto grpSvc = resolveKernelService(iso, ctx, "GroupService");
            if (grpSvc.IsEmpty()) {
                p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                return;
            }
            v8::Local<v8::Value> args[2] = {v8Str(iso, peer.peerUid), v8::Boolean::New(iso, pinned)};
            callRes                      = callMethod(ctx, grpSvc, "setTop", args);
        } else if (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Private)) {
            const auto buddySvc = resolveKernelService(iso, ctx, "BuddyService");
            bool       isFriend = false;
            if (!buddySvc.IsEmpty()) {
                v8::Local<v8::Value> chkArgs[1] = {v8Str(iso, peer.peerUid)};
                if (const auto chk = callMethod(ctx, buddySvc, "isBuddy", chkArgs); chk && !chk->IsEmpty()) {
                    isFriend = toBool(iso, *chk, false);
                }
            }
            if (isFriend) {
                v8::Local<v8::Value> args[2] = {v8Str(iso, peer.peerUid), v8::Boolean::New(iso, pinned)};
                callRes                      = callMethod(ctx, buddySvc, "setTop", args);
            } else if (const auto msgSvc = resolveKernelService(iso, ctx, "MsgService"); !msgSvc.IsEmpty()) {
                opName                       = "setContactLocalTop";
                v8::Local<v8::Value> args[2] = {makeV8Peer(iso, ctx, peer), v8::Boolean::New(iso, pinned)};
                callRes                      = callMethod(ctx, msgSvc, "setContactLocalTop", args);
            }
        } else if (peer.chatType >= 99 && peer.chatType <= 117) {
            const auto rcSvc = resolveKernelService(iso, ctx, "RecentContactService");
            if (rcSvc.IsEmpty()) {
                p.reject(makeError(
                        ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RecentContactService unavailable"));
                return;
            }
            opName            = "setContactListTop";
            const auto uinVal = resolveUinFromKernelSync(iso, ctx, peer.peerUid);
            const auto item   = v8::Object::New(iso);
            setPropInt(ctx, item, "chatType", peer.chatType);
            setPropStr(ctx, item, "uin", std::to_string(uinVal));
            setPropStr(ctx, item, "uid", peer.peerUid);
            setPropStr(ctx, item, "groupCode", "");
            const auto arr = v8::Array::New(iso, 1);
            (void) arr->Set(ctx, 0, item);
            v8::Local<v8::Value> args[2] = {v8::Boolean::New(iso, pinned), arr};
            callRes                      = callMethod(ctx, rcSvc, "setContactListTop", args);
        } else {
            const auto msgSvc = resolveKernelService(iso, ctx, "MsgService");
            if (msgSvc.IsEmpty()) {
                p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                return;
            }
            opName                       = "setContactLocalTop";
            v8::Local<v8::Value> args[2] = {makeV8Peer(iso, ctx, peer), v8::Boolean::New(iso, pinned)};
            callRes                      = callMethod(ctx, msgSvc, "setContactLocalTop", args);
        }

        if (!callRes) {
            p.reject(callRes.error());
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *callRes,
                [iso, opName, peer, pinned, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = checkNtCallResult(iso, c, v, opName); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    NtStore::instance().setRecentPinnedState(peer.chatType, peer.peerUid, pinned);
                    p.resolve();
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto NtEngineServiceBackend::deleteRecentContact(Nt::Peer peer) -> Async::Future<void> {
    return callKernelVoid("RecentContactService",
                          "deleteRecentContactsVer2",
                          [peer = std::move(peer)](v8::Isolate*                       iso,
                                                   const v8::Local<v8::Context>       ctx,
                                                   std::vector<v8::Local<v8::Value>>& args) {
                              const auto arr = v8::Array::New(iso, 1);
                              (void) arr->Set(ctx, 0, makeV8Peer(iso, ctx, peer));
                              args.emplace_back(arr);
                          });
}

auto NtEngineServiceBackend::clearRecentContacts() -> Async::Future<void> {
    return callKernelVoid("RecentContactService",
                          "clearRecentContacts",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto NtEngineServiceBackend::getUnreadCount() -> Async::Future<std::int64_t> {
    auto direct = co_await NtSessionBridge::instance().runAsync<std::int64_t>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::int64_t>& p) {
                if (const auto rcSvc = NtSessionBridge::instance().getService(iso, ctx, "getRecentContactService");
                    !rcSvc.IsEmpty()) {
                    if (const auto mapRes = callMethod(ctx, rcSvc, "getMsgUnreadCount");
                        mapRes && !mapRes->IsEmpty() && !(*mapRes)->IsUndefined() && !(*mapRes)->IsNull() &&
                        ((*mapRes)->IsMap() || (*mapRes)->IsObject())) {
                        std::int64_t total = 0;
                        forEachV8MapOrObject(
                                iso, ctx, *mapRes, [&](const std::string&, const v8::Local<v8::Value> cntVal) {
                                    total += toInt64(ctx, cntVal);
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
    auto list = co_await getRecentList(0);
    if (!list) {
        co_return unexpected(list.error());
    }
    std::int64_t total = 0;
    for (const auto& c: *list) {
        total += c.unreadCount;
    }
    co_return total;
}

auto NtEngineServiceBackend::getFavEmojis(const std::int32_t count) -> Async::Future<std::vector<Nt::CustomFaceInfo>> {
    std::vector<Nt::CustomFaceInfo> all;
    std::unordered_set<std::string> seenResIds;
    std::string                     cursorResId;
    const std::int32_t              pageSize = count > 0 && count < 48 ? count : 48;

    struct FavPageResult {
        std::vector<Nt::CustomFaceInfo> items;
        std::int32_t                    totalCnt{0};
        std::string                     lastResId;
    };

    for (int page = 0; page < 40; ++page) {
        const bool firstPage = page == 0;
        auto       pageRes   = co_await callKernel<FavPageResult>(
                "MsgService",
                "fetchFavEmojiList",
                [cursorResId, pageSize, firstPage](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, cursorResId));
                    args.emplace_back(v8::Integer::New(iso, pageSize));
                    args.emplace_back(v8::Boolean::New(iso, true));
                    args.emplace_back(v8::Boolean::New(iso, firstPage));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    FavPageResult pageOut{};
                    if (!v->IsObject()) {
                        return pageOut;
                    }
                    const auto root  = v.As<v8::Object>();
                    pageOut.totalCnt = toInt32(c, getProp(c, root, "totalCnt"), 0);
                    if (const auto list = getProp(c, root, "emojiInfoList"); list->IsArray()) {
                        const auto arr = list.As<v8::Array>();
                        pageOut.items.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject()) {
                                continue;
                            }
                            const auto eo    = elem.As<v8::Object>();
                            auto       resId = toUtf8(iso, getProp(c, eo, "resId"));
                            auto       path  = toUtf8(iso, getProp(c, eo, "emoOriginalPath"));
                            if (path.empty()) {
                                path = toUtf8(iso, getProp(c, eo, "emoPath"));
                            }
                            if (path.empty()) {
                                path = toUtf8(iso, getProp(c, eo, "thumbPath"));
                            }
                            auto url = toUtf8(iso, getProp(c, eo, "url"));
                            if (url.empty() && !path.empty()) {
                                url = makeFileUri(utf8ToPath(path));
                            }
                            bool         isAnim = toBool(iso, getProp(c, eo, "isAPNG"), false);
                            std::int32_t width  = 0;
                            std::int32_t height = 0;
                            if (!path.empty()) {
                                if (const auto img = inspectImageFile(utf8ToPath(path)); img.valid) {
                                    width  = img.width;
                                    height = img.height;
                                    if (img.isAnimated) {
                                        isAnim = true;
                                    }
                                }
                            }
                            std::int32_t pkgId = 0;
                            if (const auto epStr = toUtf8(iso, getProp(c, eo, "epId")); !epStr.empty()) {
                                (void) std::from_chars(epStr.data(), epStr.data() + epStr.size(), pkgId);
                            }
                            pageOut.lastResId = resId;
                            pageOut.items.push_back(Nt::CustomFaceInfo{
                                    .emojiId    = toInt32(c, getProp(c, eo, "emoId")),
                                    .resId      = std::move(resId),
                                    .filePath   = std::move(path),
                                    .url        = std::move(url),
                                    .md5        = toUtf8(iso, getProp(c, eo, "md5")),
                                    .width      = width,
                                    .height     = height,
                                    .isAnimated = isAnim,
                                    .packageId  = pkgId,
                            });
                        }
                    }
                    return pageOut;
                });
        if (!pageRes) {
            co_return unexpected(pageRes.error());
        }
        if (pageRes->items.empty()) {
            break;
        }
        std::size_t addedThisPage = 0;
        for (auto& item: pageRes->items) {
            if (item.resId.empty() || seenResIds.insert(item.resId).second) {
                all.push_back(std::move(item));
                ++addedThisPage;
                if (count > 0 && static_cast<std::int32_t>(all.size()) >= count) {
                    co_return all;
                }
            }
        }
        if (addedThisPage == 0 || pageRes->lastResId.empty() || pageRes->lastResId == cursorResId) {
            break;
        }
        if (pageRes->totalCnt > 0 && static_cast<std::int32_t>(all.size()) >= pageRes->totalCnt) {
            break;
        }
        cursorResId = std::move(pageRes->lastResId);
    }

    co_return all;
}

auto NtEngineServiceBackend::addFavEmoji(std::string imageFile) -> Async::Future<void> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        return Async::Future<void>::rejected(resolved.error());
    }
    auto staged = stageTempFileForSend(*resolved);
    if (!staged) {
        return Async::Future<void>::rejected(staged.error());
    }
    const std::string localPath = pathToUtf8(*staged);
    const std::string fileName  = resolved->fileName;
    const std::string md5       = resolved->md5Hex;
    const auto        fileSize  = resolved->fileSize;

    return callKernelVoid("MsgService",
                          "addFavEmoji",
                          [localPath, fileName, md5, fileSize](v8::Isolate*                       iso,
                                                               const v8::Local<v8::Context>       ctx,
                                                               std::vector<v8::Local<v8::Value>>& args) {
                              const auto req = v8::Object::New(iso);
                              setPropBool(ctx, req, "isMarkFace", false);
                              setPropBool(ctx, req, "isOrigin", true);
                              setPropStr(ctx, req, "emojiId", "");
                              setPropInt(ctx, req, "packageId", 0);
                              setPropStr(ctx, req, "emojiPath", localPath);
                              setPropStr(ctx, req, "fileSize", std::to_string(fileSize));
                              setPropStr(ctx, req, "fileName", fileName);
                              setPropStr(ctx, req, "md5", md5);
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::deleteFavEmojis(std::vector<std::string> resIds) -> Async::Future<void> {
    if (resIds.empty()) {
        return Async::Future<void>::resolved();
    }
    return callKernelVoid("MsgService",
                          "deleteFavEmoji",
                          [resIds = std::move(resIds)](v8::Isolate*                       iso,
                                                       const v8::Local<v8::Context>       ctx,
                                                       std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8StringArray(iso, ctx, resIds));
                          });
}

auto NtEngineServiceBackend::fetchSysEmojis() -> Async::Future<std::vector<Nt::BaseEmojiInfo>> {
    co_return co_await callKernel<std::vector<Nt::BaseEmojiInfo>>(
            "BaseEmojiService",
            "fetchFullSysEmojis",
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req     = v8::Object::New(iso);
                const auto expInfo = v8::Object::New(iso);
                setPropStr(ctx, expInfo, "expQqfaceEmojiTabExpKey", "");
                setPropInt(ctx, req, "pullMoment", 1);
                setPropInt(ctx, req, "pullType", 7);
                setPropBool(ctx, req, "refresh", false);
                setPropBool(ctx, req, "fetchAdvaceSource", true);
                setPropBool(ctx, req, "fetchBaseSource", true);
                setPropInt(ctx, req, "thresholdValue", 40);
                setProp(ctx, req, "expInfo", expInfo);
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::BaseEmojiInfo>  out;
                std::unordered_set<std::string> seenIds;
                if (!v->IsObject()) {
                    return out;
                }
                const auto rspVal = getProp(c, v.As<v8::Object>(), "rsp");
                if (!rspVal->IsObject()) {
                    return out;
                }
                const auto    rspObj   = rspVal.As<v8::Object>();
                const auto    pathReqs = v8::Array::New(iso);
                std::uint32_t reqIdx   = 0;

                for (const std::string_view panelKey:
                     {"normalPanelResult", "superPanelResult", "redHeartPanelResult", "otherPanelResult"}) {
                    const auto panelVal = getProp(c, rspObj, panelKey);
                    if (!panelVal->IsObject()) {
                        continue;
                    }
                    const auto sysList = getProp(c, panelVal.As<v8::Object>(), "SysEmojiGroupList");
                    if (!sysList->IsArray()) {
                        continue;
                    }
                    const auto groups = sysList.As<v8::Array>();
                    for (std::uint32_t gi = 0; gi < groups->Length(); ++gi) {
                        v8::Local<v8::Value> gv;
                        if (!groups->Get(c, gi).ToLocal(&gv) || !gv->IsObject()) {
                            continue;
                        }
                        const auto listVal = getProp(c, gv.As<v8::Object>(), "SysEmojiList");
                        if (!listVal->IsArray()) {
                            continue;
                        }
                        const auto arr = listVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> ev;
                            if (!arr->Get(c, i).ToLocal(&ev) || !ev->IsObject()) {
                                continue;
                            }
                            const auto eo      = ev.As<v8::Object>();
                            auto       emojiId = toUtf8(iso, getProp(c, eo, "emojiId"));
                            if (emojiId.empty() || !seenIds.insert(emojiId).second) {
                                continue;
                            }
                            auto       qzoneCode = toUtf8(iso, getProp(c, eo, "qzoneCode"));
                            const auto pathReq   = v8::Object::New(iso);
                            setPropInt(c, pathReq, "type", 0);
                            setPropStr(c, pathReq, "emojiId", emojiId);
                            setPropStr(c, pathReq, "qzoneCode", qzoneCode);
                            (void) pathReqs->Set(c, reqIdx++, pathReq);

                            out.push_back(Nt::BaseEmojiInfo{
                                    .emojiId   = std::move(emojiId),
                                    .emojiName = toUtf8(iso, getProp(c, eo, "describe")),
                                    .qzoneCode = std::move(qzoneCode),
                            });
                        }
                    }
                }

                if (!out.empty()) {
                    if (const auto emojiSvc = resolveKernelService(iso, c, "BaseEmojiService"); !emojiSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[1] = {pathReqs};
                        if (const auto pathMap = callMethod(c, emojiSvc, "getBaseEmojiPathByIds", pArgs);
                            pathMap && !pathMap->IsEmpty()) {
                            auto joinEmojiFile = [](const std::string_view dir,
                                                    const std::string_view id,
                                                    const std::string_view ext) -> std::string {
                                if (dir.empty() || id.empty()) {
                                    return {};
                                }
                                return pathToUtf8(utf8ToPath(dir) / utf8ToPath(std::format("{}.{}", id, ext)));
                            };
                            for (auto& item: out) {
                                if (const auto pv = lookupV8MapOrObject(iso, c, *pathMap, item.emojiId);
                                    !pv.IsEmpty() && pv->IsObject()) {
                                    const auto po = pv.As<v8::Object>();
                                    item.pngPath  = joinEmojiFile(
                                            toUtf8(iso, getProp(c, po, "pngDirPath")), item.emojiId, "png");
                                    item.apngPath = joinEmojiFile(
                                            toUtf8(iso, getProp(c, po, "apngDirPath")), item.emojiId, "png");
                                    item.lottiePath = joinEmojiFile(
                                            toUtf8(iso, getProp(c, po, "lottiDirPath")), item.emojiId, "json");
                                }
                            }
                        }
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::downloadBaseEmoji(std::string emojiId) -> Async::Future<std::string> {
    if (emojiId.empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty emojiId"));
    }
    co_return co_await callKernel<std::string>(
            "BaseEmojiService",
            "downloadBaseEmojiById",
            [emojiId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto emojiInfo = v8::Object::New(iso);
                setPropInt(ctx, emojiInfo, "idType", 0);
                setPropStr(ctx, emojiInfo, "emojiId", emojiId);
                setPropStr(ctx, emojiInfo, "qzoneCode", "");

                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "emojiId", emojiId);
                setPropStr(ctx, req, "qzoneCode", "");
                setPropStr(ctx, req, "groupName", "");
                setPropInt(ctx, req, "panelCategory", 0);
                setProp(ctx, req, "emojiInfo", emojiInfo);
                args.emplace_back(req);
            },
            [emojiId](v8::Isolate*                 iso,
                      const v8::Local<v8::Context> c,
                      const v8::Local<v8::Value>   v) -> Expected<std::string> {
                if (v->IsObject()) {
                    if (const auto infoVal = getProp(c, v.As<v8::Object>(), "info"); infoVal->IsObject()) {
                        const auto infoObj = infoVal.As<v8::Object>();
                        constexpr std::array<std::pair<std::string_view, std::string_view>, 3> dirs = {{
                                {"pngDirPath", "png"},
                                {"apngDirPath", "png"},
                                {"lottiDirPath", "json"},
                        }};
                        std::string                                                            firstCandidate;
                        for (const auto& [dirKey, ext]: dirs) {
                            const auto dirStr = toUtf8(iso, getProp(c, infoObj, dirKey));
                            if (dirStr.empty()) {
                                continue;
                            }
                            const auto candidate = utf8ToPath(dirStr) / utf8ToPath(std::format("{}.{}", emojiId, ext));
                            if (firstCandidate.empty()) {
                                firstCandidate = pathToUtf8(candidate);
                            }
                            if (std::error_code ec; std::filesystem::exists(candidate, ec)) {
                                return pathToUtf8(candidate);
                            }
                        }
                        if (!firstCandidate.empty()) {
                            return firstCandidate;
                        }
                    }
                }
                return unexpected(makeError(
                        ErrorCategory::General, CommonErrorCode::NotFound, "base emoji path not returned by kernel"));
            });
}

auto NtEngineServiceBackend::fetchMarketFaceInfo(std::string        emojiId,
                                                 std::string        key,
                                                 const std::int32_t emojiPackageId)
        -> Async::Future<Nt::MarketFaceDetail> {
    if (emojiId.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty market face emojiId"));
    }

    Nt::MarketFaceDetail detail{};
    detail.emojiId        = std::move(emojiId);
    detail.key            = std::move(key);
    detail.emojiPackageId = emojiPackageId;

    if (const auto indexed = NtStore::instance().lookupMediaElement(detail.emojiId, 11)) {
        if (detail.key.empty()) {
            detail.key = indexed->extraKey;
        }
        if (detail.emojiPackageId == 0) {
            detail.emojiPackageId = indexed->subElementType;
        }
        if (indexed->width > 0) {
            detail.width = indexed->width;
        }
        if (indexed->height > 0) {
            detail.height = indexed->height;
        }
        detail.faceName = indexed->fileName;
        if (std::error_code ec;
            !indexed->sourcePath.empty() && std::filesystem::exists(utf8ToPath(indexed->sourcePath), ec)) {
            const auto decPath = decryptMarketFaceIfNeeded(utf8ToPath(indexed->sourcePath), detail.emojiId);
            detail.path        = pathToUtf8(decPath);
            detail.url         = makeFileUri(decPath);
            co_return detail;
        }
    }

    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [emojiId = detail.emojiId, epId = detail.emojiPackageId, encKey = detail.key](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto msgSvc = resolveKernelService(iso, ctx, "MsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }
                const std::array eIds = {emojiId};

                // MarketEmojiPathServiceType: 4 = kMsgPngEidEmoji, 3 = kEidEmoji, 5 = kMsgEncryptEmoji
                for (const int svcType: {4, 3, 5}) {
                    v8::Local<v8::Value> sArgs[3] = {
                            v8::Integer::New(iso, epId),
                            makeV8StringArray(iso, ctx, eIds),
                            v8::Integer::New(iso, svcType),
                    };
                    if (const auto syncRes = callMethod(ctx, msgSvc, "getMarketEmoticonPathBySync", sArgs);
                        syncRes && !syncRes->IsEmpty()) {
                        std::string foundPath;
                        forEachV8MapOrObject(iso, ctx, *syncRes, [&](const std::string&, const v8::Local<v8::Value> v) {
                            if (!foundPath.empty() || !v->IsObject()) {
                                return;
                            }
                            const auto vo = v.As<v8::Object>();
                            if (!toBool(iso, getProp(ctx, vo, "isExist"), false)) {
                                return;
                            }
                            const auto s = toUtf8(iso, getProp(ctx, vo, "path"));
                            if (std::error_code ec; !s.empty() && std::filesystem::exists(utf8ToPath(s), ec)) {
                                foundPath = s;
                            }
                        });
                        if (!foundPath.empty()) {
                            p.resolve(std::move(foundPath));
                            return;
                        }
                    }
                }

                auto dispatchDownload = [iso, emojiId, epId, p](const v8::Local<v8::Context> c,
                                                                const std::string&           resolvedKey) mutable {
                    const auto mSvc = resolveKernelService(iso, c, "MsgService");
                    if (mSvc.IsEmpty()) {
                        p.reject(makeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                        return;
                    }
                    auto       waitFut = NtEventRouter::instance().awaitEmojiDownload(iso, c, emojiId, 15000);
                    const auto req     = v8::Object::New(iso);
                    setPropStr(c, req, "eId", emojiId);
                    setPropInt(c, req, "epId", epId);
                    setPropStr(c, req, "name", "");
                    setPropInt(c, req, "width", 300);
                    setPropInt(c, req, "height", 300);
                    setPropInt(c, req, "jobType", 0);
                    setPropStr(c, req, "encryptKey", resolvedKey);
                    v8::Local<v8::Value> fArgs[1] = {req};
                    if (const auto fRes = callMethod(c, mSvc, "fetchMarketEmoticonAioImage", fArgs); !fRes) {
                        NtEventRouter::instance().cancelEmojiDownload(emojiId, fRes.error());
                        p.reject(fRes.error());
                        return;
                    }
                    std::move(waitFut).then([p](Expected<std::string> done) mutable {
                        if (!done) {
                            p.reject(done.error());
                        } else {
                            p.resolve(std::move(*done));
                        }
                    });
                };

                if (!encKey.empty() || epId <= 0) {
                    dispatchDownload(ctx, encKey);
                    return;
                }

                v8::Local<v8::Value> kArgs[2] = {
                        v8::Integer::New(iso, epId),
                        makeV8StringArray(iso, ctx, eIds),
                };
                const auto kRes = callMethod(ctx, msgSvc, "getMarketEmoticonEncryptKeys", kArgs);
                if (!kRes) {
                    dispatchDownload(ctx, encKey);
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *kRes,
                        [iso, emojiId, dispatchDownload](const v8::Local<v8::Context> c,
                                                         const v8::Local<v8::Value>   v) mutable {
                            std::string fetchedKey;
                            if (v->IsObject()) {
                                const auto mapVal = getProp(c, v.As<v8::Object>(), "encryptKeyMap");
                                if (const auto kv = lookupV8MapOrObject(iso, c, mapVal, emojiId);
                                    !kv.IsEmpty() && kv->IsString()) {
                                    fetchedKey = toUtf8(iso, kv);
                                }
                            }
                            dispatchDownload(c, fetchedKey);
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!dlPath) {
        co_return unexpected(dlPath.error());
    }
    const auto decPath = decryptMarketFaceIfNeeded(utf8ToPath(*dlPath), detail.emojiId);
    detail.path        = pathToUtf8(decPath);
    detail.url         = makeFileUri(decPath);
    if (const auto img = inspectImageFile(decPath); img.valid && img.width > 0 && img.height > 0) {
        detail.width  = img.width;
        detail.height = img.height;
    }
    co_return detail;
}

auto NtEngineServiceBackend::ocrImage(std::string imageFile) -> Async::Future<Nt::OcrResult> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const std::string localPath = pathToUtf8(resolved->localPath);

    auto primary = co_await callKernel<Nt::OcrResult>(
            "RichMediaService",
            "getScreenOCR",
            [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, localPath));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? parseOcrDetections(iso, c, v.As<v8::Object>()) : Nt::OcrResult{};
            });
    if (primary) {
        co_return std::move(*primary);
    }

    auto fallback = co_await callKernel<Nt::OcrResult>(
            "NodeMiscService",
            "wantWinScreenOCR",
            [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, localPath));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? parseOcrDetections(iso, c, v.As<v8::Object>()) : Nt::OcrResult{};
            });
    if (fallback) {
        co_return std::move(*fallback);
    }
    co_return unexpected(primary.error());
}

auto NtEngineServiceBackend::joinDragonEmoji(Nt::Peer peer, std::string msgId, const std::int32_t emojiId)
        -> Async::Future<void> {
    std::int64_t msgSeq = 0;
    if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
        msgSeq = stored->msgSeq;
    } else if (auto fetched = co_await getMessage(peer, msgId); fetched && *fetched) {
        msgSeq = (*fetched)->msgSeq;
    }
    if (msgSeq <= 0) {
        throw std::runtime_error("Target message sequence not found for joinDragonEmoji");
    }
    auto res = co_await callKernel<std::int32_t>(
            "MsgService",
            "JoinDragonGroupEmoji",
            [peer = std::move(peer), msgSeq, emojiId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "manageEmojiId", emojiId);
                setPropStr(ctx, req, "manageMsgSeq", std::to_string(msgSeq));
                setPropStr(ctx, req, "latestMsgSeq", "");
                setProp(ctx, req, "peerContact", makeV8Peer(iso, ctx, peer));
                args.emplace_back(req);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c,
               const v8::Local<v8::Value>   v) -> Expected<std::int32_t> {
                if (!v->IsObject()) {
                    return 0;
                }
                const auto o    = v.As<v8::Object>();
                const auto code = toInt32(c, getProp(c, o, "result"), -1);
                if (code == 0 || code == 1) {
                    return toInt32(c, getProp(c, o, "emojiId"), 0);
                }
                const auto msg = toUtf8(iso, getProp(c, o, "errMsg"));
                return unexpected(makeError(ErrorCategory::General,
                                            CommonErrorCode::OperationFailed,
                                            std::format("JoinDragonGroupEmoji failed (result={}): {}", code, msg)));
            },
            false);
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
    co_return;
}

} // namespace CloverNT::Core::NtEngine
