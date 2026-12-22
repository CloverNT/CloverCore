#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::FileMediaDetail;

namespace {
    [[nodiscard]] auto DecryptMarketFaceIfNeeded(const std::filesystem::path& rawPath, const std::string_view emojiId)
            -> std::filesystem::path {
        if (InspectImageFile(rawPath).valid) {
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
        const auto img = InspectImage(buf);
        if (!img.valid) {
            return rawPath;
        }
        const auto      outDir  = Host::GetDataDirectory() / "temp_media" / "market_face";
        const auto      outName = std::format("{}.{}", SanitizeFileName(std::string{emojiId}, "face"), img.extension);
        const auto      outPath = outDir / Utf8ToPath(outName);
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

} // namespace

auto EmojiService::getFavEmojis(const std::int32_t count) const -> Async::Future<std::vector<CustomFaceInfo>> {
    std::vector<CustomFaceInfo>     all;
    std::unordered_set<std::string> seenResIds;
    std::string                     cursorResId;
    const std::int32_t              pageSize = count > 0 && count < 48 ? count : 48;

    struct FavPageResult {
        std::vector<CustomFaceInfo> items;
        std::int32_t                totalCnt{0};
        std::string                 lastResId;
    };

    for (int page = 0; page < 40; ++page) {
        const bool firstPage = page == 0;
        auto       pageRes   = co_await CallKernel<FavPageResult>(
                "MsgService",
                "fetchFavEmojiList",
                [cursorResId, pageSize, firstPage](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, cursorResId));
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
                    pageOut.totalCnt = ToInt32(c, GetProperty(c, root, "totalCnt"), 0);
                    if (const auto list = GetProperty(c, root, "emojiInfoList"); list->IsArray()) {
                        const auto arr = list.As<v8::Array>();
                        pageOut.items.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject()) {
                                continue;
                            }
                            const auto eo    = elem.As<v8::Object>();
                            auto       resId = ToUtf8(iso, GetProperty(c, eo, "resId"));
                            auto       path  = ToUtf8(iso, GetProperty(c, eo, "emoOriginalPath"));
                            if (path.empty()) {
                                path = ToUtf8(iso, GetProperty(c, eo, "emoPath"));
                            }
                            if (path.empty()) {
                                path = ToUtf8(iso, GetProperty(c, eo, "thumbPath"));
                            }
                            auto url = ToUtf8(iso, GetProperty(c, eo, "url"));
                            if (url.empty() && !path.empty()) {
                                url = MakeFileUri(Utf8ToPath(path));
                            }
                            bool         isAnim = ToBool(iso, GetProperty(c, eo, "isAPNG"), false);
                            std::int32_t width  = 0;
                            std::int32_t height = 0;
                            if (!path.empty()) {
                                if (const auto img = InspectImageFile(Utf8ToPath(path)); img.valid) {
                                    width  = img.width;
                                    height = img.height;
                                    if (img.isAnimated) {
                                        isAnim = true;
                                    }
                                }
                            }
                            std::int32_t pkgId = 0;
                            if (const auto epStr = ToUtf8(iso, GetProperty(c, eo, "epId")); !epStr.empty()) {
                                (void) std::from_chars(epStr.data(), epStr.data() + epStr.size(), pkgId);
                            }
                            pageOut.lastResId = resId;
                            pageOut.items.push_back(CustomFaceInfo{
                                    .emojiId    = ToInt32(c, GetProperty(c, eo, "emoId")),
                                    .resId      = std::move(resId),
                                    .filePath   = std::move(path),
                                    .url        = std::move(url),
                                    .md5        = ToUtf8(iso, GetProperty(c, eo, "md5")),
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
            co_return Unexpected(pageRes.error());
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

auto EmojiService::addFavEmoji(std::string imageFile) const -> Async::Future<> {
    struct StagedEmoji {
        std::string  localPath;
        std::string  fileName;
        std::string  md5;
        std::int64_t fileSize{};
    };
    auto stagedRes =
            co_await NtSubsystem::IoPool().submit([imageFile = std::move(imageFile)]() -> Expected<StagedEmoji> {
                auto resolved = ResolveMediaResource(imageFile, "jpg");
                if (!resolved) {
                    return Unexpected(std::move(resolved).error());
                }
                auto staged = StageTempFileForSend(*resolved);
                if (!staged) {
                    return Unexpected(std::move(staged).error());
                }
                return StagedEmoji{
                        .localPath = PathToUtf8(*staged),
                        .fileName  = std::move(resolved->fileName),
                        .md5       = std::move(resolved->md5Hex),
                        .fileSize  = resolved->fileSize,
                };
            });
    if (!stagedRes) {
        co_return Unexpected(stagedRes.error());
    }
    const std::string localPath = std::move(stagedRes->localPath);
    const std::string fileName  = std::move(stagedRes->fileName);
    const std::string md5       = std::move(stagedRes->md5);
    const auto        fileSize  = stagedRes->fileSize;

    co_return co_await CallKernelVoid("MsgService",
                                      "addFavEmoji",
                                      [localPath, fileName, md5, fileSize](v8::Isolate*                       iso,
                                                                           const v8::Local<v8::Context>       ctx,
                                                                           std::vector<v8::Local<v8::Value>>& args) {
                                          const auto req = v8::Object::New(iso);
                                          SetPropertyBool(ctx, req, "isMarkFace", false);
                                          SetPropertyBool(ctx, req, "isOrigin", true);
                                          SetPropertyStr(ctx, req, "emojiId", "");
                                          SetPropertyInt(ctx, req, "packageId", 0);
                                          SetPropertyStr(ctx, req, "emojiPath", localPath);
                                          SetPropertyStr(ctx, req, "fileSize", std::to_string(fileSize));
                                          SetPropertyStr(ctx, req, "fileName", fileName);
                                          SetPropertyStr(ctx, req, "md5", md5);
                                          args.emplace_back(req);
                                      });
}

auto EmojiService::deleteFavEmojis(std::vector<std::string> resIds) const -> Async::Future<> {
    if (resIds.empty()) {
        return Async::Future<>::resolved();
    }
    return CallKernelVoid("MsgService",
                          "deleteFavEmoji",
                          [resIds = std::move(resIds)](v8::Isolate*                       iso,
                                                       const v8::Local<v8::Context>       ctx,
                                                       std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(MakeV8StringArray(iso, ctx, resIds));
                          });
}

auto EmojiService::fetchSysEmojis() const -> Async::Future<std::vector<BaseEmojiInfo>> {
    co_return co_await CallKernel<std::vector<BaseEmojiInfo>>(
            "BaseEmojiService",
            "fetchFullSysEmojis",
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req     = v8::Object::New(iso);
                const auto expInfo = v8::Object::New(iso);
                SetPropertyStr(ctx, expInfo, "expQqfaceEmojiTabExpKey", "");
                SetPropertyInt(ctx, req, "pullMoment", 1);
                SetPropertyInt(ctx, req, "pullType", 7);
                SetPropertyBool(ctx, req, "refresh", false);
                SetPropertyBool(ctx, req, "fetchAdvaceSource", true);
                SetPropertyBool(ctx, req, "fetchBaseSource", true);
                SetPropertyInt(ctx, req, "thresholdValue", 40);
                SetProperty(ctx, req, "expInfo", expInfo);
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<BaseEmojiInfo>      out;
                std::unordered_set<std::string> seenIds;
                if (!v->IsObject()) {
                    return out;
                }
                const auto rspVal = GetProperty(c, v.As<v8::Object>(), "rsp");
                if (!rspVal->IsObject()) {
                    return out;
                }
                const auto    rspObj   = rspVal.As<v8::Object>();
                const auto    pathReqs = v8::Array::New(iso);
                std::uint32_t reqIdx   = 0;

                for (const std::string_view panelKey:
                     {"normalPanelResult", "superPanelResult", "redHeartPanelResult", "otherPanelResult"}) {
                    const auto panelVal = GetProperty(c, rspObj, panelKey);
                    if (!panelVal->IsObject()) {
                        continue;
                    }
                    const auto sysList = GetProperty(c, panelVal.As<v8::Object>(), "SysEmojiGroupList");
                    if (!sysList->IsArray()) {
                        continue;
                    }
                    const auto groups = sysList.As<v8::Array>();
                    for (std::uint32_t gi = 0; gi < groups->Length(); ++gi) {
                        v8::Local<v8::Value> gv;
                        if (!groups->Get(c, gi).ToLocal(&gv) || !gv->IsObject()) {
                            continue;
                        }
                        const auto listVal = GetProperty(c, gv.As<v8::Object>(), "SysEmojiList");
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
                            auto       emojiId = ToUtf8(iso, GetProperty(c, eo, "emojiId"));
                            if (emojiId.empty() || !seenIds.insert(emojiId).second) {
                                continue;
                            }
                            auto       qzoneCode = ToUtf8(iso, GetProperty(c, eo, "qzoneCode"));
                            const auto pathReq   = v8::Object::New(iso);
                            SetPropertyInt(c, pathReq, "type", 0);
                            SetPropertyStr(c, pathReq, "emojiId", emojiId);
                            SetPropertyStr(c, pathReq, "qzoneCode", qzoneCode);
                            (void) pathReqs->Set(c, reqIdx++, pathReq);

                            out.push_back(BaseEmojiInfo{
                                    .emojiId   = std::move(emojiId),
                                    .emojiName = ToUtf8(iso, GetProperty(c, eo, "describe")),
                                    .qzoneCode = std::move(qzoneCode),
                            });
                        }
                    }
                }

                if (!out.empty()) {
                    if (const auto emojiSvc = ResolveKernelService(iso, c, "BaseEmojiService"); !emojiSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[1] = {pathReqs};
                        if (const auto pathMap = CallMethod(c, emojiSvc, "getBaseEmojiPathByIds", pArgs);
                            pathMap && !pathMap->IsEmpty()) {
                            auto joinEmojiFile = [](const std::string_view dir,
                                                    const std::string_view id,
                                                    const std::string_view ext) -> std::string {
                                if (dir.empty() || id.empty()) {
                                    return {};
                                }
                                return PathToUtf8(Utf8ToPath(dir) / Utf8ToPath(std::format("{}.{}", id, ext)));
                            };
                            for (auto& item: out) {
                                if (const auto pv = LookupV8MapOrObject(iso, c, *pathMap, item.emojiId);
                                    !pv.IsEmpty() && pv->IsObject()) {
                                    const auto po = pv.As<v8::Object>();
                                    item.pngPath  = joinEmojiFile(
                                            ToUtf8(iso, GetProperty(c, po, "pngDirPath")), item.emojiId, "png");
                                    item.apngPath = joinEmojiFile(
                                            ToUtf8(iso, GetProperty(c, po, "apngDirPath")), item.emojiId, "png");
                                    item.lottiePath = joinEmojiFile(
                                            ToUtf8(iso, GetProperty(c, po, "lottiDirPath")), item.emojiId, "json");
                                }
                            }
                        }
                    }
                }
                return out;
            });
}

auto EmojiService::downloadBaseEmoji(std::string emojiId) const -> Async::Future<std::string> {
    if (emojiId.empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty emojiId"));
    }
    co_return co_await CallKernel<std::string>(
            "BaseEmojiService",
            "downloadBaseEmojiById",
            [emojiId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto emojiInfo = v8::Object::New(iso);
                SetPropertyInt(ctx, emojiInfo, "idType", 0);
                SetPropertyStr(ctx, emojiInfo, "emojiId", emojiId);
                SetPropertyStr(ctx, emojiInfo, "qzoneCode", "");

                const auto req = v8::Object::New(iso);
                SetPropertyStr(ctx, req, "emojiId", emojiId);
                SetPropertyStr(ctx, req, "qzoneCode", "");
                SetPropertyStr(ctx, req, "groupName", "");
                SetPropertyInt(ctx, req, "panelCategory", 0);
                SetProperty(ctx, req, "emojiInfo", emojiInfo);
                args.emplace_back(req);
            },
            [emojiId](v8::Isolate*                 iso,
                      const v8::Local<v8::Context> c,
                      const v8::Local<v8::Value>   v) -> Expected<std::string> {
                if (v->IsObject()) {
                    if (const auto infoVal = GetProperty(c, v.As<v8::Object>(), "info"); infoVal->IsObject()) {
                        const auto infoObj = infoVal.As<v8::Object>();
                        constexpr std::array<std::pair<std::string_view, std::string_view>, 3> dirs = {{
                                {"pngDirPath", "png"},
                                {"apngDirPath", "png"},
                                {"lottiDirPath", "json"},
                        }};
                        std::string                                                            firstCandidate;
                        for (const auto& [dirKey, ext]: dirs) {
                            const auto dirStr = ToUtf8(iso, GetProperty(c, infoObj, dirKey));
                            if (dirStr.empty()) {
                                continue;
                            }
                            const auto candidate = Utf8ToPath(dirStr) / Utf8ToPath(std::format("{}.{}", emojiId, ext));
                            if (firstCandidate.empty()) {
                                firstCandidate = PathToUtf8(candidate);
                            }
                            if (std::error_code ec; std::filesystem::exists(candidate, ec)) {
                                return PathToUtf8(candidate);
                            }
                        }
                        if (!firstCandidate.empty()) {
                            return firstCandidate;
                        }
                    }
                }
                return Unexpected(MakeError(
                        ErrorCategory::General, CommonErrorCode::NotFound, "base emoji path not returned by kernel"));
            });
}

auto EmojiService::fetchMarketFaceInfo(std::string emojiId, std::string key, const std::int32_t emojiPackageId) const
        -> Async::Future<MarketFaceDetail> {
    if (emojiId.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty market face emojiId"));
    }

    MarketFaceDetail detail{};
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
            !indexed->sourcePath.empty() && std::filesystem::exists(Utf8ToPath(indexed->sourcePath), ec)) {
            const auto decPath = DecryptMarketFaceIfNeeded(Utf8ToPath(indexed->sourcePath), detail.emojiId);
            detail.path        = PathToUtf8(decPath);
            detail.url         = MakeFileUri(decPath);
            co_return detail;
        }
    }

    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [emojiId = detail.emojiId, epId = detail.emojiPackageId, encKey = detail.key](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto msgSvc = ResolveKernelService(iso, ctx, "MsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }
                const std::array eIds = {emojiId};

                // MarketEmojiPathServiceType: 4 = kMsgPngEidEmoji, 3 = kEidEmoji, 5 = kMsgEncryptEmoji
                for (const int svcType: {4, 3, 5}) {
                    v8::Local<v8::Value> sArgs[3] = {
                            v8::Integer::New(iso, epId),
                            MakeV8StringArray(iso, ctx, eIds),
                            v8::Integer::New(iso, svcType),
                    };
                    if (const auto syncRes = CallMethod(ctx, msgSvc, "getMarketEmoticonPathBySync", sArgs);
                        syncRes && !syncRes->IsEmpty()) {
                        std::string foundPath;
                        ForEachV8MapOrObject(iso, ctx, *syncRes, [&](const std::string&, const v8::Local<v8::Value> v) {
                            if (!foundPath.empty() || !v->IsObject()) {
                                return;
                            }
                            const auto vo = v.As<v8::Object>();
                            if (!ToBool(iso, GetProperty(ctx, vo, "isExist"), false)) {
                                return;
                            }
                            const auto s = ToUtf8(iso, GetProperty(ctx, vo, "path"));
                            if (std::error_code ec; !s.empty() && std::filesystem::exists(Utf8ToPath(s), ec)) {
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
                    const auto mSvc = ResolveKernelService(iso, c, "MsgService");
                    if (mSvc.IsEmpty()) {
                        p.reject(MakeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                        return;
                    }
                    auto       waitFut = NtEventRouter::instance().awaitEmojiDownload(iso, c, emojiId, 15000);
                    const auto req     = v8::Object::New(iso);
                    SetPropertyStr(c, req, "eId", emojiId);
                    SetPropertyInt(c, req, "epId", epId);
                    SetPropertyStr(c, req, "name", "");
                    SetPropertyInt(c, req, "width", 300);
                    SetPropertyInt(c, req, "height", 300);
                    SetPropertyInt(c, req, "jobType", 0);
                    SetPropertyStr(c, req, "encryptKey", resolvedKey);
                    v8::Local<v8::Value> fArgs[1] = {req};
                    if (const auto fRes = CallMethod(c, mSvc, "fetchMarketEmoticonAioImage", fArgs); !fRes) {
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
                        MakeV8StringArray(iso, ctx, eIds),
                };
                const auto kRes = CallMethod(ctx, msgSvc, "getMarketEmoticonEncryptKeys", kArgs);
                if (!kRes) {
                    dispatchDownload(ctx, encKey);
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *kRes,
                        [iso, emojiId, dispatchDownload](const v8::Local<v8::Context> c,
                                                         const v8::Local<v8::Value>   v) mutable {
                            std::string fetchedKey;
                            if (v->IsObject()) {
                                const auto mapVal = GetProperty(c, v.As<v8::Object>(), "encryptKeyMap");
                                if (const auto kv = LookupV8MapOrObject(iso, c, mapVal, emojiId);
                                    !kv.IsEmpty() && kv->IsString()) {
                                    fetchedKey = ToUtf8(iso, kv);
                                }
                            }
                            dispatchDownload(c, fetchedKey);
                        },
                        [p](const std::string& err) mutable {
                            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!dlPath) {
        co_return Unexpected(dlPath.error());
    }
    const auto decPath = DecryptMarketFaceIfNeeded(Utf8ToPath(*dlPath), detail.emojiId);
    detail.path        = PathToUtf8(decPath);
    detail.url         = MakeFileUri(decPath);
    if (const auto img = InspectImageFile(decPath); img.valid && img.width > 0 && img.height > 0) {
        detail.width  = img.width;
        detail.height = img.height;
    }
    co_return detail;
}

auto EmojiService::joinDragonEmoji(Peer peer, std::string msgId, const std::int32_t emojiId) const -> Async::Future<> {
    std::int64_t msgSeq = 0;
    if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
        msgSeq = stored->msgSeq;
    } else if (auto fetched = co_await Client().message().getMessage(peer, msgId); fetched && *fetched) {
        msgSeq = (*fetched)->msgSeq;
    }
    if (msgSeq <= 0) {
        throw std::runtime_error("Target message sequence not found for joinDragonEmoji");
    }
    auto res = co_await CallKernel<std::int32_t>(
            "MsgService",
            "JoinDragonGroupEmoji",
            [peer = std::move(peer), msgSeq, emojiId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                SetPropertyInt(ctx, req, "manageEmojiId", emojiId);
                SetPropertyStr(ctx, req, "manageMsgSeq", std::to_string(msgSeq));
                SetPropertyStr(ctx, req, "latestMsgSeq", "");
                SetProperty(ctx, req, "peerContact", MakeV8Peer(iso, ctx, peer));
                args.emplace_back(req);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c,
               const v8::Local<v8::Value>   v) -> Expected<std::int32_t> {
                if (!v->IsObject()) {
                    return 0;
                }
                const auto o    = v.As<v8::Object>();
                const auto code = ToInt32(c, GetProperty(c, o, "result"), -1);
                if (code == 0 || code == 1) {
                    return ToInt32(c, GetProperty(c, o, "emojiId"), 0);
                }
                const auto msg = ToUtf8(iso, GetProperty(c, o, "errMsg"));
                return Unexpected(MakeError(ErrorCategory::General,
                                            CommonErrorCode::OperationFailed,
                                            std::format("JoinDragonGroupEmoji failed (result={}): {}", code, msg)));
            },
            false);
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
    co_return {};
}

} // namespace CloverNT::Nt
