#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Runtime/Host.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <Windows.h>
#else
    #include <unistd.h>
#endif

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto nextUploadTransferId() noexcept -> std::uint32_t {
        static std::atomic sSeq{700000u};
        return sSeq.fetch_add(1u, std::memory_order_relaxed);
    }

    [[nodiscard]] auto sanitizeFileName(std::string name, const std::string_view fallback) -> std::string {
        for (char& ch: name) {
            if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
                ch == '|') {
                ch = '_';
            }
        }
        return name.empty() ? std::string{fallback} : name;
    }

    [[nodiscard]] auto parseGroupFileObj(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         v8::Local<v8::Object>        fo) -> Nt::GroupFileInfo {
        const auto uploaderUin = toInt64(ctx, getProp(ctx, fo, "uploaderUin"));
        const auto shaVal      = getProp(ctx, fo, "sha");
        const auto md5Val      = getProp(ctx, fo, "md5");
        return Nt::GroupFileInfo{
                .fileId         = toUtf8(isolate, getProp(ctx, fo, "fileId")),
                .fileName       = toUtf8(isolate, getProp(ctx, fo, "fileName")),
                .fileSize       = toInt64(ctx, getProp(ctx, fo, "fileSize")),
                .busId          = toInt32(ctx, getProp(ctx, fo, "busId"), 102),
                .parentFolderId = toUtf8(isolate, getProp(ctx, fo, "parentFolderId")),
                .uploadTime     = toInt64(ctx, getProp(ctx, fo, "uploadTime")),
                .deadTime       = toInt64(ctx, getProp(ctx, fo, "deadTime")),
                .modifyTime     = toInt64(ctx, getProp(ctx, fo, "modifyTime")),
                .downloadTimes  = toInt32(ctx, getProp(ctx, fo, "downloadTimes")),
                .uploaderUin    = uploaderUin,
                .uploaderName   = toUtf8(isolate, getProp(ctx, fo, "uploaderName")),
                .sha1      = shaVal->IsArrayBufferView() ? bytesToHex(extractV8Bytes(shaVal)) : toUtf8(isolate, shaVal),
                .md5       = md5Val->IsArrayBufferView() ? bytesToHex(extractV8Bytes(md5Val)) : toUtf8(isolate, md5Val),
                .localPath = toUtf8(isolate, getProp(ctx, fo, "localPath")),
        };
    }

    [[nodiscard]] auto parseRecentContactObj(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  io) -> Nt::RecentContactItem {
        auto peerName = toUtf8(isolate, getProp(ctx, io, "peerName"));
        if (peerName.empty()) {
            peerName = toUtf8(isolate, getProp(ctx, io, "sendNickName"));
        }
        const auto chatType = toInt32(ctx, getProp(ctx, io, "chatType"));
        auto       peerUid  = toUtf8(isolate, getProp(ctx, io, "peerUid"));
        auto       peerUin  = toInt64(ctx, getProp(ctx, io, "peerUin"));
        if (peerUin == 0 && !peerUid.empty()) {
            if (chatType == 2) {
                try {
                    peerUin = std::stoll(peerUid);
                } catch (...) {}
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
                .contactId   = toUtf8(isolate, getProp(ctx, io, "id")),
                .chatType    = chatType,
                .peerUid     = std::move(peerUid),
                .peerUin     = peerUin,
                .peerName    = std::move(peerName),
                .remark      = toUtf8(isolate, getProp(ctx, io, "remark")),
                .msgId       = toUtf8(isolate, getProp(ctx, io, "msgId")),
                .msgTime     = toInt64(ctx, getProp(ctx, io, "msgTime")),
                .unreadCount = toInt64(ctx, getProp(ctx, io, "unreadCnt")),
                .pinned      = pinned,
                .summary     = std::move(summary),
        };
    }

    void populateLocalMediaSummary(Nt::MediaResourceInfo& info) {
        if (info.path.empty()) {
            return;
        }
        const std::filesystem::path p{info.path};
        if (std::error_code ec; std::filesystem::exists(p, ec)) {
            if (info.fileName.empty()) {
                info.fileName = p.filename().string();
            }
            if (info.url.empty()) {
                info.url = makeFileUri(p);
            }
            if (info.size <= 0 || info.md5.empty()) {
                if (const auto summary = hashFileStream(p)) {
                    if (info.size <= 0)
                        info.size = summary->fileSize;
                    if (info.md5.empty())
                        info.md5 = summary->md5Hex;
                }
            }
        }
    }

} // namespace

auto NtEngineServiceBackend::downloadMessageMedia(Nt::Peer           peer,
                                                  std::string        msgId,
                                                  std::string        elementId,
                                                  const std::int32_t downloadType,
                                                  const std::int32_t thumbSize,
                                                  std::string        savePath) -> Async::Future<std::string> {
    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [peer      = std::move(peer),
             msgId     = std::move(msgId),
             elementId = std::move(elementId),
             downloadType,
             thumbSize,
             savePath = std::move(savePath)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto msgSvc = resolveKernelService(iso, ctx, "MsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitRichMediaDownload(iso, ctx, msgId, elementId, 30000);

                const auto getReq = v8::Object::New(iso);
                setPropStr(ctx, getReq, "msgId", msgId);
                setPropInt(ctx, getReq, "chatType", peer.chatType);
                setPropStr(ctx, getReq, "peerUid", peer.peerUid);
                setPropStr(ctx, getReq, "elementId", elementId);
                setPropInt(ctx, getReq, "downloadType", downloadType > 0 ? downloadType : 1);
                setPropInt(ctx, getReq, "thumbSize", thumbSize >= 0 ? thumbSize : 0);
                setPropStr(ctx, getReq, "filePath", savePath);
                setPropStr(ctx, getReq, "fileModelId", "0");
                setPropInt(ctx, getReq, "downSourceType", 1);
                setPropInt(ctx, getReq, "triggerType", 0);

                v8::Local<v8::Value> args[1] = {getReq};
                if (auto res = callMethod(ctx, msgSvc, "downloadRichMedia", args); !res) {
                    p.reject(res.error());
                    return;
                }
                std::move(waitFut).then([msgId, elementId, savePath, p](Expected<std::string> done) mutable {
                    if (!done) {
                        p.reject(done.error());
                        return;
                    }
                    std::string finalPath = *done;
                    if (!savePath.empty() && finalPath != savePath) {
                        if (std::error_code ec; std::filesystem::exists(finalPath, ec)) {
                            std::filesystem::create_directories(std::filesystem::path{savePath}.parent_path(), ec);
                            std::filesystem::copy_file(
                                    finalPath, savePath, std::filesystem::copy_options::overwrite_existing, ec);
                            if (!ec) {
                                finalPath = savePath;
                            }
                        }
                    }
                    if (!finalPath.empty()) {
                        NtStore::instance().updateMediaElementPath(msgId, elementId, finalPath);
                    }
                    p.resolve(std::move(finalPath));
                });
            });
    co_return dlPath;
}

auto NtEngineServiceBackend::downloadMediaByToken(std::string token, std::string savePath)
        -> Async::Future<Nt::MediaResourceInfo> {
    Nt::MediaResourceInfo info{};
    info.fileId = token;

    if (token.empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty media token"));
    }

    if (token.starts_with("file://")) {
        if (auto resolved = resolveMediaResource(token, "bin")) {
            info.path     = resolved->localPath.string();
            info.fileName = resolved->fileName;
            info.md5      = resolved->md5Hex;
            info.size     = resolved->fileSize;
            info.url      = makeFileUri(resolved->localPath);
            co_return info;
        }
    }
    {
        const std::filesystem::path directPath{token};
        if (std::error_code ec;
            std::filesystem::exists(directPath, ec) && std::filesystem::is_regular_file(directPath, ec)) {
            info.path = directPath.string();
            populateLocalMediaSummary(info);
            co_return info;
        }
    }

    auto indexed = NtStore::instance().lookupMediaElement(token);
    if (!indexed) {
        std::optional<StoredMessageRef> msgRef = NtStore::instance().lookupMessageByRawMsgId(token);
        if (!msgRef) {
            try {
                if (const auto parsed = std::stoll(token); parsed > 0 && parsed <= INT32_MAX) {
                    msgRef = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(parsed));
                }
            } catch (...) {}
        }
        if (msgRef) {
            (void) co_await getMessage(Nt::Peer{.chatType = msgRef->chatType, .peerUid = msgRef->peerUid},
                                       msgRef->msgId);
            if (auto elems = NtStore::instance().lookupMediaElementsByMsgId(msgRef->msgId); !elems.empty()) {
                indexed = std::move(elems.front());
            }
        }
    }

    if (indexed) {
        info.fileId   = !indexed->fileUuid.empty() ? indexed->fileUuid : token;
        info.fileName = indexed->fileName;
        info.md5      = indexed->md5;
        info.size     = indexed->fileSize;
        info.width    = indexed->width;
        info.height   = indexed->height;
        info.duration = indexed->duration;
        if (!indexed->originUrl.empty()) {
            info.url = indexed->originUrl;
        }

        std::error_code ec;
        if (!indexed->sourcePath.empty() && std::filesystem::exists(indexed->sourcePath, ec)) {
            info.path = indexed->sourcePath;
            if (!savePath.empty() && info.path != savePath) {
                std::filesystem::create_directories(std::filesystem::path{savePath}.parent_path(), ec);
                std::filesystem::copy_file(info.path, savePath, std::filesystem::copy_options::overwrite_existing, ec);
                if (!ec) {
                    info.path = savePath;
                }
            }
            populateLocalMediaSummary(info);
            co_return info;
        }

        if (indexed->elementType == 11 && !indexed->fileUuid.empty()) {
            if (auto mf = co_await fetchMarketFaceInfo(indexed->fileUuid, indexed->extraKey, indexed->subElementType)) {
                info.path = mf->path;
                info.url  = mf->url;
                populateLocalMediaSummary(info);
                co_return info;
            }
        }

        if (!indexed->msgId.empty() && !indexed->elementId.empty()) {
            auto dl =
                    co_await downloadMessageMedia(Nt::Peer{.chatType = indexed->chatType, .peerUid = indexed->peerUid},
                                                  indexed->msgId,
                                                  indexed->elementId,
                                                  1,
                                                  0,
                                                  savePath);
            if (dl && !dl->empty()) {
                info.path = *dl;
                populateLocalMediaSummary(info);
                co_return info;
            }
        }
    }

    // 3. HTTP(S) or Base64 resource
    if (token.starts_with("http://") || token.starts_with("https://") || token.starts_with("base64://") ||
        token.starts_with("data:")) {
        if (token.starts_with("http://") || token.starts_with("https://")) {
            const auto target = savePath.empty() ? (Host::dataDirectory() / "downloads" / md5StringHex(token))
                                                 : std::filesystem::path{savePath};
            if (auto dl = downloadHttpToFile(token, target)) {
                info.path = dl->string();
                info.url  = token;
                populateLocalMediaSummary(info);
                co_return info;
            }
        } else if (auto resolved = resolveMediaResource(token, "bin")) {
            std::filesystem::path outPath = savePath.empty()
                                                    ? (Host::dataDirectory() / "downloads" / resolved->fileName)
                                                    : std::filesystem::path{savePath};
            std::error_code       ec;
            std::filesystem::create_directories(outPath.parent_path(), ec);
            std::filesystem::copy_file(
                    resolved->localPath, outPath, std::filesystem::copy_options::overwrite_existing, ec);
            info.path     = ec ? resolved->localPath.string() : outPath.string();
            info.fileName = resolved->fileName;
            info.md5      = resolved->md5Hex;
            info.size     = resolved->fileSize;
            info.url      = makeFileUri(info.path);
            co_return info;
        }
    }

    co_return info;
}

auto NtEngineServiceBackend::uploadFileWithoutMsg(Nt::Peer peer, std::string filePath, const std::int32_t bizType)
        -> Async::Future<Nt::MediaResourceInfo> {
    auto resolved = resolveMediaResource(filePath, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const auto         transferId = nextUploadTransferId();
    const bool         isGroup    = (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group));
    const std::int32_t actualBiz  = bizType > 0 ? bizType : (isGroup ? 4 : 1);
    const std::string  localPath  = resolved->localPath.string();
    const std::string  peerUid    = peer.peerUid;

    Nt::MediaResourceInfo out{};
    out.path     = localPath;
    out.url      = makeFileUri(resolved->localPath);
    out.fileName = resolved->fileName;
    out.md5      = resolved->md5Hex;
    out.size     = resolved->fileSize;

    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<UploadedRichMediaResult>>(
            [transferId, actualBiz, localPath, peerUid](
                    v8::Isolate*                                                  iso,
                    const v8::Local<v8::Context>                                  ctx,
                    const Async::Promise<Async::Future<UploadedRichMediaResult>>& p) {
                const auto rmSvc = resolveKernelService(iso, ctx, "RichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                    return;
                }
                auto doneFut =
                        NtEventRouter::instance().awaitRichMediaUpload(iso, ctx, std::to_string(transferId), 30000);
                const auto params = v8::Object::New(iso);
                setProp(ctx, params, "transferId", v8::Integer::NewFromUnsigned(iso, transferId));
                setPropInt(ctx, params, "bizType", actualBiz);
                setPropStr(ctx, params, "filePath", localPath);
                setPropStr(ctx, params, "peerUid", peerUid);
                setPropBool(ctx, params, "useNTV2", true);
                v8::Local<v8::Value> args[1] = {params};
                auto                 res     = callMethod(ctx, rmSvc, "uploadRMFileWithoutMsg", args);
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p, doneFut = std::move(doneFut)](v8::Local<v8::Context> c,
                                                               v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "uploadRMFileWithoutMsg"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(doneFut));
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!waitFut) {
        co_return unexpected(waitFut.error());
    }
    auto uploaded = co_await std::move(*waitFut);
    if (!uploaded) {
        co_return unexpected(uploaded.error());
    }
    out.fileId = uploaded->fileId;
    co_return out;
}

auto NtEngineServiceBackend::getVideoPlayUrl(Nt::Peer peer, std::string msgId, std::string elementId)
        -> Async::Future<std::string> {
    if (elementId.empty()) {
        co_return co_await getVideoUrl(std::move(peer), std::move(msgId));
    }
    auto res = co_await callKernel<std::string>(
            "RichMediaService",
            "getVideoPlayUrlV2",
            [peer = std::move(peer), msgId = std::move(msgId), elementId = std::move(elementId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto exParams = v8::Object::New(iso);
                setPropInt(ctx, exParams, "downSourceType", 1);
                setPropInt(ctx, exParams, "triggerType", 1);
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, msgId));
                args.emplace_back(v8Str(iso, elementId));
                args.emplace_back(v8::Integer::New(iso, 0));
                args.emplace_back(exParams);
            },
            [](v8::Isolate* iso, v8::Local<v8::Context> c2, v8::Local<v8::Value> uv) {
                if (uv->IsObject()) {
                    if (const auto ur = getProp(c2, uv.As<v8::Object>(), "urlResult"); ur->IsObject()) {
                        const auto urObj = ur.As<v8::Object>();
                        for (const std::string_view key: {"domainUrl", "v4IpUrl", "v6IpUrl"}) {
                            const auto arrVal = getProp(c2, urObj, key);
                            if (!arrVal->IsArray() || arrVal.As<v8::Array>()->Length() == 0)
                                continue;
                            v8::Local<v8::Value> u0;
                            if (arrVal.As<v8::Array>()->Get(c2, 0).ToLocal(&u0) && u0->IsObject()) {
                                if (auto url = toUtf8(iso, getProp(c2, u0.As<v8::Object>(), "url")); !url.empty()) {
                                    return url;
                                }
                            }
                        }
                    }
                }
                return std::string{};
            },
            false);
    co_return res.value_or(std::string{});
}

auto NtEngineServiceBackend::downloadGroupFile(const std::int64_t groupId,
                                               std::string        fileId,
                                               const std::int32_t busId,
                                               std::string        savePath) -> Async::Future<Nt::MediaResourceInfo> {
    if (fileId.empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty group fileId"));
    }

    if (const auto indexed = NtStore::instance().lookupMediaElement(fileId);
        indexed && !indexed->msgId.empty() && !indexed->elementId.empty()) {
        if (auto byMsg = co_await downloadMediaByToken(fileId, savePath); byMsg && !byMsg->path.empty()) {
            co_return std::move(*byMsg);
        }
    }

    std::string  fileName;
    std::int64_t fileSize = 0;
    std::string  md5;
    std::string  sha;
    std::int32_t actualBus = busId > 0 ? busId : 102;

    if (auto metaRes = co_await getGroupFileInfo(groupId, fileId); metaRes && *metaRes) {
        const auto& meta = **metaRes;
        fileName         = meta.fileName;
        fileSize         = meta.fileSize;
        md5              = meta.md5;
        sha              = meta.sha1;
        if (meta.busId > 0)
            actualBus = meta.busId;
        if (std::error_code ec; !meta.localPath.empty() && std::filesystem::exists(meta.localPath, ec)) {
            Nt::MediaResourceInfo existing{};
            existing.fileId   = fileId;
            existing.path     = meta.localPath;
            existing.fileName = fileName;
            existing.size     = fileSize;
            existing.md5      = md5;
            if (!savePath.empty() && existing.path != savePath) {
                std::filesystem::create_directories(std::filesystem::path{savePath}.parent_path(), ec);
                std::filesystem::copy_file(
                        existing.path, savePath, std::filesystem::copy_options::overwrite_existing, ec);
                if (!ec)
                    existing.path = savePath;
            }
            populateLocalMediaSummary(existing);
            co_return existing;
        }
    }

    const auto            safeName = sanitizeFileName(fileName, md5StringHex(fileId) + ".bin");
    std::filesystem::path targetPath =
            savePath.empty()
                    ? (Host::dataDirectory() / "downloads" / "group_files" / std::to_string(groupId) / safeName)
                    : std::filesystem::path{savePath};
    std::error_code ec;
    std::filesystem::create_directories(targetPath.parent_path(), ec);
    const std::string targetPathStr = targetPath.string();

    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [groupId, fileId, actualBus, fileName = safeName, fileSize, md5, sha, targetPathStr](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto rmSvc = resolveKernelService(iso, ctx, "RichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitRichMediaDownload(iso, ctx, "file", fileId, 60000);

                const auto fileInfo = v8::Object::New(iso);
                setPropStr(ctx, fileInfo, "fileModelId", "0");
                setPropStr(ctx, fileInfo, "msgId", "0");
                setPropStr(ctx, fileInfo, "elemId", "0");
                setPropStr(ctx, fileInfo, "uuid", fileId);
                setPropStr(ctx, fileInfo, "subId", std::to_string(actualBus));
                setPropStr(ctx, fileInfo, "fileName", fileName);
                setPropStr(ctx, fileInfo, "fileSize", std::to_string(fileSize));
                setPropStr(ctx, fileInfo, "msgTime", "0");
                setPropStr(ctx, fileInfo, "peerUid", std::to_string(groupId));
                setPropInt(ctx, fileInfo, "chatType", static_cast<std::int32_t>(Nt::ChatType::Group));
                setPropStr(ctx, fileInfo, "md5", md5);
                setPropStr(ctx, fileInfo, "md510m", "");
                setPropStr(ctx, fileInfo, "sha", sha);
                setPropStr(ctx, fileInfo, "sha3", "");

                v8::Local<v8::Value> args[4] = {
                        fileInfo,
                        v8::Integer::New(iso, 1),
                        v8::Integer::New(iso, 0),
                        v8Str(iso, targetPathStr),
                };
                if (auto res = callMethod(ctx, rmSvc, "downloadFile", args); !res) {
                    p.reject(res.error());
                    return;
                }
                std::move(waitFut).then([targetPathStr, p](Expected<std::string> done) mutable {
                    if (!done) {
                        if (std::error_code fsEc; std::filesystem::exists(targetPathStr, fsEc)) {
                            p.resolve(targetPathStr);
                            return;
                        }
                        p.reject(done.error());
                        return;
                    }
                    p.resolve(!done->empty() ? *done : targetPathStr);
                });
            });
    if (!dlPath) {
        co_return unexpected(dlPath.error());
    }

    Nt::MediaResourceInfo info{};
    info.fileId   = std::move(fileId);
    info.path     = std::move(*dlPath);
    info.fileName = fileName;
    info.size     = fileSize;
    info.md5      = std::move(md5);
    populateLocalMediaSummary(info);
    co_return info;
}

auto NtEngineServiceBackend::downloadPrivateFile(const std::int64_t userUin,
                                                 std::string        fileUuid,
                                                 std::string        fileName,
                                                 const std::int64_t fileSize,
                                                 std::string        savePath) -> Async::Future<Nt::MediaResourceInfo> {
    if (fileUuid.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty private fileUuid"));
    }

    if (const auto indexed = NtStore::instance().lookupMediaElement(fileUuid)) {
        if (auto byMsg = co_await downloadMediaByToken(fileUuid, savePath); byMsg && !byMsg->path.empty()) {
            co_return std::move(*byMsg);
        }
        if (fileName.empty())
            fileName = indexed->fileName;
    }

    auto       uidRes    = co_await resolveUid(userUin);
    const auto self      = NtStore::instance().getSelfAccount();
    const auto targetUid = (uidRes && !uidRes->empty()) ? *uidRes : self.uid;
    const auto safeName  = sanitizeFileName(fileName, md5StringHex(fileUuid) + ".bin");

    std::filesystem::path targetPath = savePath.empty() ? (Host::dataDirectory() / "downloads" / "c2c_files" / safeName)
                                                        : std::filesystem::path{savePath};
    std::error_code       ec;
    std::filesystem::create_directories(targetPath.parent_path(), ec);
    const std::string targetPathStr = targetPath.string();

    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [targetUid, fileUuid, safeName, fileSize, targetPathStr](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto rmSvc = resolveKernelService(iso, ctx, "RichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitRichMediaDownload(iso, ctx, "file", fileUuid, 60000);

                const auto param = v8::Object::New(iso);
                setPropStr(ctx, param, "fileId", fileUuid);
                setPropStr(ctx, param, "fileName", safeName);
                setPropStr(ctx, param, "fileSize", std::to_string(fileSize));
                setPropStr(ctx, param, "fileSubId", "");
                const auto paramArr = v8::Array::New(iso, 1);
                (void) paramArr->Set(ctx, 0, param);

                v8::Local<v8::Value> args[3] = {
                        makeV8Peer(iso, ctx, Nt::Peer::privatePeer(targetUid)),
                        v8Str(iso, targetPathStr),
                        paramArr,
                };
                if (auto res = callMethod(ctx, rmSvc, "downloadFileForFileUuid", args); !res) {
                    p.reject(res.error());
                    return;
                }
                std::move(waitFut).then([targetPathStr, p](Expected<std::string> done) mutable {
                    if (!done) {
                        if (std::error_code fsEc; std::filesystem::exists(targetPathStr, fsEc)) {
                            p.resolve(targetPathStr);
                            return;
                        }
                        p.reject(done.error());
                        return;
                    }
                    p.resolve(!done->empty() ? *done : targetPathStr);
                });
            });
    if (!dlPath) {
        co_return unexpected(dlPath.error());
    }

    Nt::MediaResourceInfo info{};
    info.fileId   = std::move(fileUuid);
    info.path     = std::move(*dlPath);
    info.fileName = safeName;
    info.size     = fileSize;
    populateLocalMediaSummary(info);
    co_return info;
}

auto NtEngineServiceBackend::uploadGroupFile(const std::int64_t groupId,
                                             std::string        file,
                                             std::string        name,
                                             std::string        parentFolderId) -> Async::Future<Nt::FileUploadResult> {
    auto resolved = resolveMediaResource(file, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const std::string  finalName    = name.empty() ? resolved->fileName : std::move(name);
    const std::string  md5          = resolved->md5Hex;
    const auto         size         = resolved->fileSize;
    Nt::MessageSegment fileSeg      = Nt::toSegment(Nt::FileSeg{
            .file = resolved->localPath.string(),
            .name = finalName,
            .md5  = md5,
            .size = size,
    });
    const std::string  targetFolder = (parentFolderId.empty() || parentFolderId == "/") ? "/" : parentFolderId;
    if (targetFolder != "/") {
        if (!fileSeg.extra) {
            fileSeg.extra = std::map<std::string, std::string>{};
        }
        (*fileSeg.extra)["folderId"] = targetFolder;
    }
    const auto peer = Nt::Peer::groupPeer(std::to_string(groupId));
    auto       sent = co_await sendMessage(peer, {std::move(fileSeg)});
    if (!sent) {
        co_return unexpected(sent.error());
    }
    std::string fileId;
    if (auto msgRec = co_await getMessage(peer, sent->msgId); msgRec && *msgRec) {
        for (const auto& s: (*msgRec)->segments) {
            if (s.type == "file" && s.id && !s.id->empty()) {
                fileId = *s.id;
                break;
            }
        }
    }
    if (fileId.empty()) {
        if (auto listing = co_await getGroupFiles(groupId, targetFolder); listing) {
            auto eqIgnoreCase = [](const std::string_view a, const std::string_view b) noexcept {
                if (a.size() != b.size())
                    return false;
                for (std::size_t i = 0; i < a.size(); ++i) {
                    const char ca = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
                    const char cb = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
                    if (ca != cb)
                        return false;
                }
                return true;
            };
            for (const auto& gf: listing->files) {
                if ((!md5.empty() && !gf.md5.empty() && eqIgnoreCase(gf.md5, md5)) ||
                    (gf.fileName == finalName && gf.fileSize == size)) {
                    fileId = gf.fileId;
                    break;
                }
            }
        }
    }
    co_return Nt::FileUploadResult{
            .fileId   = std::move(fileId),
            .fileName = finalName,
            .fileSize = size,
            .md5      = md5,
    };
}

auto NtEngineServiceBackend::uploadPrivateFile(const std::int64_t userUin, std::string file, std::string name)
        -> Async::Future<Nt::FileUploadResult> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::NotFound, "target user uid not found"));
    }
    auto resolved = resolveMediaResource(file, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const std::string  finalName = name.empty() ? resolved->fileName : std::move(name);
    const std::string  md5       = resolved->md5Hex;
    const auto         size      = resolved->fileSize;
    Nt::MessageSegment fileSeg   = Nt::toSegment(Nt::FileSeg{
            .file = resolved->localPath.string(),
            .name = finalName,
            .md5  = md5,
            .size = size,
    });
    const auto         peer      = Nt::Peer::privatePeer(*uid);
    auto               sent      = co_await sendMessage(peer, {std::move(fileSeg)});
    if (!sent) {
        co_return unexpected(sent.error());
    }
    std::string fileId;
    if (auto msgRec = co_await getMessage(peer, sent->msgId); msgRec && *msgRec) {
        for (const auto& s: (*msgRec)->segments) {
            if (s.type == "file" && s.id && !s.id->empty()) {
                fileId = *s.id;
                break;
            }
        }
    }
    co_return Nt::FileUploadResult{
            .fileId   = std::move(fileId),
            .fileName = finalName,
            .fileSize = size,
            .md5      = md5,
    };
}

auto NtEngineServiceBackend::getGroupFiles(const std::int64_t groupId, std::string folderId)
        -> Async::Future<Nt::GroupFileListResult> {
    return NtSessionBridge::instance().runAsync<Nt::GroupFileListResult>(
            [groupId, folderId = std::move(folderId)](v8::Isolate*                                   iso,
                                                      const v8::Local<v8::Context>                   ctx,
                                                      const Async::Promise<Nt::GroupFileListResult>& p) {
                const auto rmSvc = NtSessionBridge::instance().getService(iso, ctx, "getRichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.resolve({});
                    return;
                }
                const auto form = v8::Object::New(iso);
                setPropInt(ctx, form, "sortType", 1);
                setPropInt(ctx, form, "fileCount", 200);
                setPropInt(ctx, form, "startIndex", 0);
                setPropInt(ctx, form, "sortOrder", 2);
                setPropInt(ctx, form, "showOnlinedocFolder", 0);
                setPropStr(ctx, form, "folderId", folderId.empty() ? "/" : folderId);
                v8::Local<v8::Value> args[2] = {v8Str(iso, std::to_string(groupId)), form};
                const auto           res     = callMethod(ctx, rmSvc, "getGroupFileList", args);
                if (!res) {
                    p.resolve({});
                    return;
                }
                const auto reqId = toInt32(ctx, *res, -1);
                if (reqId < 0) {
                    p.resolve({});
                    return;
                }
                NtEventRouter::instance()
                        .awaitGroupFileList(iso, ctx, reqId)
                        .then([p](const Expected<Nt::GroupFileListResult>& out) mutable {
                            p.resolve(out.value_or(Nt::GroupFileListResult{}));
                        });
            });
}

auto NtEngineServiceBackend::getGroupFileSpace(const std::int64_t groupId) -> Async::Future<Nt::GroupFileSpaceInfo> {
    return callKernel<Nt::GroupFileSpaceInfo>(
            "RichMediaService",
            "getGroupSpace",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                Nt::GroupFileSpaceInfo info{};
                if (v->IsObject()) {
                    const auto o      = v.As<v8::Object>();
                    const auto subVal = getProp(c, o, "groupSpaceResult");
                    const auto target = subVal->IsObject() ? subVal.As<v8::Object>() : o;
                    info.totalSpace   = toInt64(c, getProp(c, target, "totalSpace"));
                    info.usedSpace    = toInt64(c, getProp(c, target, "usedSpace"));
                }
                return info;
            });
}

auto NtEngineServiceBackend::createGroupFolder(const std::int64_t groupId,
                                               std::string        folderName,
                                               std::string        parentFolderId) -> Async::Future<std::string> {
    (void) parentFolderId;
    return callKernel<std::string>(
            "RichMediaService",
            "createGroupFolder",
            [groupId, folderName = std::move(folderName)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8Str(iso, folderName));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (!v->IsObject()) {
                    return std::string{};
                }
                auto outer = v.As<v8::Object>();
                if (const auto rw = getProp(c, outer, "resultWithGroupItem"); rw->IsObject()) {
                    outer = rw.As<v8::Object>();
                }
                if (const auto item = getProp(c, outer, "groupItem"); item->IsObject()) {
                    if (const auto fi = getProp(c, item.As<v8::Object>(), "folderInfo"); fi->IsObject()) {
                        const auto fObj = fi.As<v8::Object>();
                        auto       id   = toUtf8(iso, getProp(c, fObj, "strFolderId"));
                        if (id.empty()) {
                            id = toUtf8(iso, getProp(c, fObj, "folderId"));
                        }
                        return id;
                    }
                }
                return std::string{};
            });
}

auto NtEngineServiceBackend::deleteGroupFolder(const std::int64_t groupId, std::string folderId)
        -> Async::Future<void> {
    return callKernelVoid("RichMediaService",
                          "deleteGroupFolder",
                          [groupId, folderId = std::move(folderId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8Str(iso, folderId));
                          });
}

auto NtEngineServiceBackend::renameGroupFolder(const std::int64_t groupId, std::string folderId, std::string newName)
        -> Async::Future<void> {
    return callKernelVoid("RichMediaService",
                          "renameGroupFolder",
                          [groupId, folderId = std::move(folderId), newName = std::move(newName)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8Str(iso, folderId));
                              args.emplace_back(v8Str(iso, newName));
                          });
}

auto NtEngineServiceBackend::deleteGroupFile(const std::int64_t groupId, std::string fileId, const std::int32_t busId)
        -> Async::Future<void> {
    return callKernelVoid("RichMediaService",
                          "deleteGroupFile",
                          [groupId, fileId = std::move(fileId), busId](v8::Isolate*                       iso,
                                                                       const v8::Local<v8::Context>       ctx,
                                                                       std::vector<v8::Local<v8::Value>>& args) {
                              const auto busArr = v8::Array::New(iso, 1);
                              (void) busArr->Set(ctx, 0, v8::Integer::New(iso, busId > 0 ? busId : 102));
                              const std::array files = {fileId};
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(busArr);
                              args.emplace_back(makeV8StringArray(iso, ctx, files));
                          });
}

auto NtEngineServiceBackend::renameGroupFile(const std::int64_t groupId,
                                             std::string        fileId,
                                             std::string        parentFolderId,
                                             std::string        newFileName,
                                             const std::int32_t busId) -> Async::Future<void> {
    return callKernelVoid("RichMediaService",
                          "renameGroupFile",
                          [groupId,
                           fileId         = std::move(fileId),
                           parentFolderId = std::move(parentFolderId),
                           newFileName    = std::move(newFileName),
                           busId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8::Integer::New(iso, busId > 0 ? busId : 102));
                              args.emplace_back(v8Str(iso, fileId));
                              args.emplace_back(v8Str(iso, parentFolderId.empty() ? "/" : parentFolderId));
                              args.emplace_back(v8Str(iso, newFileName));
                          });
}

auto NtEngineServiceBackend::transGroupFile(const std::int64_t groupId, std::string fileId) -> Async::Future<void> {
    return callKernelVoid("RichMediaService",
                          "transGroupFile",
                          [groupId, fileId = std::move(fileId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8Str(iso, fileId));
                          });
}

auto NtEngineServiceBackend::getGroupFileInfo(const std::int64_t groupId, std::string fileId)
        -> Async::Future<std::optional<Nt::GroupFileInfo>> {
    auto res = co_await callKernel<std::optional<Nt::GroupFileInfo>>(
            "RichMediaService",
            "getGroupFileInfo",
            [groupId, fileId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8Str(iso, fileId));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c,
               const v8::Local<v8::Value>   v) -> std::optional<Nt::GroupFileInfo> {
                if (!v->IsObject()) {
                    return std::nullopt;
                }
                auto root = v.As<v8::Object>();
                if (const auto r = getProp(c, root, "groupFileInfoResult"); r->IsObject()) {
                    root = r.As<v8::Object>();
                }
                if (const auto fi = getProp(c, root, "fileInfo"); fi->IsObject()) {
                    return parseGroupFileObj(iso, c, fi.As<v8::Object>());
                }
                if (const auto gi = getProp(c, root, "groupItem"); gi->IsObject()) {
                    if (const auto fi = getProp(c, gi.As<v8::Object>(), "fileInfo"); fi->IsObject()) {
                        return parseGroupFileObj(iso, c, fi.As<v8::Object>());
                    }
                }
                return std::nullopt;
            },
            false);
    co_return res ? std::move(*res) : std::optional<Nt::GroupFileInfo>{};
}

auto NtEngineServiceBackend::searchGroupFiles(std::vector<std::int64_t> groupIds,
                                              std::string               keyword,
                                              const std::int32_t        count)
        -> Async::Future<std::vector<Nt::GroupFileInfo>> {
    if (keyword.empty()) {
        co_return std::vector<Nt::GroupFileInfo>{};
    }
    std::vector<std::string> groupStrs;
    groupStrs.reserve(groupIds.size());
    for (const auto gid: groupIds) {
        if (gid > 0) {
            groupStrs.push_back(std::to_string(gid));
        }
    }
    (void) co_await callKernel<int>(
            "RichMediaService",
            "searchGroupFileByWord",
            [groupStrs, keyword, count](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8StringArray(iso, ctx, groupStrs));
                args.emplace_back(v8::Array::New(iso, 0));
                args.emplace_back(v8Str(iso, keyword));
                args.emplace_back(v8Str(iso, ""));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 20));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) { return toInt32(c, v, 0); },
            false);

    std::vector<Nt::GroupFileInfo> matches;
    for (const auto gid: groupIds) {
        if (auto listing = co_await getGroupFiles(gid, "/"); listing) {
            for (auto& f: listing->files) {
                if (f.fileName.find(keyword) != std::string::npos) {
                    matches.push_back(std::move(f));
                    if (count > 0 && static_cast<std::int32_t>(matches.size()) >= count) {
                        co_return matches;
                    }
                }
            }
        }
    }
    co_return matches;
}

auto NtEngineServiceBackend::moveGroupFile(const std::int64_t groupId,
                                           std::string        fileId,
                                           std::string        srcFolderId,
                                           std::string        dstFolderId,
                                           const std::int32_t busId) -> Async::Future<void> {
    return callKernelVoid(
            "RichMediaService",
            "moveGroupFile",
            [groupId, fileId = std::move(fileId), src = std::move(srcFolderId), dst = std::move(dstFolderId), busId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto busArr = v8::Array::New(iso, 1);
                (void) busArr->Set(ctx, 0, v8::Integer::New(iso, busId > 0 ? busId : 102));
                const std::array files = {fileId};
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(busArr);
                args.emplace_back(makeV8StringArray(iso, ctx, files));
                args.emplace_back(v8Str(iso, src.empty() ? "/" : src));
                args.emplace_back(v8Str(iso, dst.empty() ? "/" : dst));
            });
}

auto NtEngineServiceBackend::cancelTransferTask(Nt::Peer peer, std::vector<std::string> fileModelIds)
        -> Async::Future<void> {
    return callKernelVoid(
            "RichMediaService",
            "cancelTransferTask",
            [peer = std::move(peer), fileModelIds = std::move(fileModelIds)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(makeV8StringArray(iso, ctx, fileModelIds));
                args.emplace_back(v8::Integer::New(iso, 0));
            });
}

auto NtEngineServiceBackend::translateImage(std::string imageFile, std::string targetLang)
        -> Async::Future<std::string> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const std::string localPath = resolved->localPath.string();
    co_return co_await callKernel<std::string>(
            "RichMediaService",
            "imageTranslate",
            [localPath, targetLang = std::move(targetLang)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, localPath));
                args.emplace_back(v8Str(iso, targetLang.empty() ? "zh" : targetLang));
                args.emplace_back(v8::Integer::New(iso, 0));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v8ToJson(iso, c, v).dump();
            },
            false);
}

auto NtEngineServiceBackend::getRichMediaTempDir(std::string kind) -> Async::Future<std::string> {
    std::string method = "getRichMeidaTmpPath";
    if (kind == "pic" || kind == "image") {
        method = "getPicTmpPath";
    } else if (kind == "video") {
        method = "getVideoTmpPath";
    } else if (kind == "ptt" || kind == "record" || kind == "audio") {
        method = "getPttTmpPath";
    } else if (kind == "file") {
        method = "getFileTmpPath";
    }
    auto res = co_await callKernel<std::string>(
            "RichMediaService",
            method,
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (v->IsString()) {
                    return toUtf8(iso, v);
                }
                if (v->IsObject()) {
                    return toUtf8(iso, getProp(c, v.As<v8::Object>(), "path"));
                }
                return std::string{};
            },
            false);
    co_return res.value_or(std::string{});
}

auto NtEngineServiceBackend::getGroupFileUrl(const std::int64_t groupId, std::string fileId, const std::int32_t busId)
        -> Async::Future<std::string> {
    auto dl = co_await downloadGroupFile(groupId, std::move(fileId), busId, "");
    if (!dl) {
        co_return unexpected(dl.error());
    }
    co_return !dl->url.empty() ? std::move(dl->url) : makeFileUri(dl->path);
}

auto NtEngineServiceBackend::getPrivateFileUrl(const std::int64_t userUin, std::string fileUuid, std::string fileHash)
        -> Async::Future<std::string> {
    (void) fileHash;
    auto dl = co_await downloadPrivateFile(userUin, std::move(fileUuid), "", 0, "");
    if (!dl) {
        co_return unexpected(dl.error());
    }
    co_return !dl->url.empty() ? std::move(dl->url) : makeFileUri(dl->path);
}

auto NtEngineServiceBackend::getImageInfo(std::string fileIdOrMd5) -> Async::Future<Nt::MediaResourceInfo> {
    return downloadMediaByToken(std::move(fileIdOrMd5), "");
}

auto NtEngineServiceBackend::getImageUrl(std::string fileIdOrMd5, const bool isGroup) -> Async::Future<std::string> {
    (void) isGroup;
    if (fileIdOrMd5.starts_with("http://") || fileIdOrMd5.starts_with("https://") ||
        fileIdOrMd5.starts_with("file://")) {
        co_return fileIdOrMd5;
    }
    auto info = co_await downloadMediaByToken(std::move(fileIdOrMd5), "");
    if (!info) {
        co_return unexpected(info.error());
    }
    co_return !info->url.empty() ? std::move(info->url) : makeFileUri(info->path);
}

auto NtEngineServiceBackend::getRecordInfo(std::string fileId, std::string outFormat)
        -> Async::Future<Nt::MediaResourceInfo> {
    (void) outFormat;
    auto byToken = co_await downloadMediaByToken(fileId, "");
    if (byToken && !byToken->path.empty()) {
        co_return std::move(*byToken);
    }

    Nt::MediaResourceInfo info{};
    info.fileId = fileId;

    std::optional<StoredMessageRef> stored = NtStore::instance().lookupMessageByRawMsgId(fileId);
    if (!stored) {
        try {
            const auto parsedId = std::stoll(fileId);
            if (parsedId > 0 && parsedId <= INT32_MAX) {
                stored = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(parsedId));
            }
        } catch (...) {}
    }

    if (stored) {
        const Nt::Peer peer{.chatType = stored->chatType, .peerUid = stored->peerUid};
        if (auto msgRec = co_await getMessage(peer, stored->msgId); msgRec && *msgRec) {
            for (auto elems = NtStore::instance().lookupMediaElementsByMsgId(stored->msgId); const auto& el: elems) {
                if (el.elementType == 4) {
                    if (!el.sourcePath.empty()) {
                        std::error_code ec;
                        if (std::filesystem::exists(el.sourcePath, ec)) {
                            info.path = el.sourcePath;
                            populateLocalMediaSummary(info);
                            co_return info;
                        }
                    }
                    if (auto dl = co_await downloadMessageMedia(peer, stored->msgId, el.elementId, 1, 0, "");
                        dl && !dl->empty()) {
                        info.path = *dl;
                        populateLocalMediaSummary(info);
                        co_return info;
                    }
                }
            }
        }
    }
    co_return info;
}

auto NtEngineServiceBackend::getVideoUrl(Nt::Peer peer, std::string msgId) -> Async::Future<std::string> {
    return NtSessionBridge::instance().runAsync<std::string>([peer = std::move(peer), msgId = std::move(msgId)](
                                                                     v8::Isolate*                       iso,
                                                                     const v8::Local<v8::Context>       ctx,
                                                                     const Async::Promise<std::string>& p) {
        const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
        if (msgSvc.IsEmpty()) {
            p.resolve(std::string{});
            return;
        }
        const std::array     ids      = {msgId};
        v8::Local<v8::Value> gArgs[2] = {makeV8Peer(iso, ctx, peer), makeV8StringArray(iso, ctx, ids)};
        const auto           rawRes   = callMethod(ctx, msgSvc, "getMsgsByMsgId", gArgs);
        if (!rawRes) {
            p.resolve(std::string{});
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *rawRes,
                [iso, peer, msgId, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    const auto rmSvc = NtSessionBridge::instance().getService(iso, c, "getRichMediaService");
                    if (!v->IsObject() || rmSvc.IsEmpty()) {
                        p.resolve(std::string{});
                        return;
                    }
                    const auto listVal = getProp(c, v.As<v8::Object>(), "msgList");
                    if (!listVal->IsArray() || listVal.As<v8::Array>()->Length() == 0) {
                        p.resolve(std::string{});
                        return;
                    }
                    v8::Local<v8::Value> msgVal;
                    if (!listVal.As<v8::Array>()->Get(c, 0).ToLocal(&msgVal) || !msgVal->IsObject()) {
                        p.resolve(std::string{});
                        return;
                    }
                    const auto elems = getProp(c, msgVal.As<v8::Object>(), "elements");
                    if (!elems->IsArray()) {
                        p.resolve(std::string{});
                        return;
                    }
                    const auto  elArr = elems.As<v8::Array>();
                    std::string elemId;
                    for (std::uint32_t i = 0; i < elArr->Length(); ++i) {
                        v8::Local<v8::Value> elVal;
                        if (!elArr->Get(c, i).ToLocal(&elVal) || !elVal->IsObject())
                            continue;
                        const auto elObj = elVal.As<v8::Object>();
                        if (toInt32(c, getProp(c, elObj, "elementType")) == 5) {
                            elemId = toUtf8(iso, getProp(c, elObj, "elementId"));
                            break;
                        }
                    }
                    if (elemId.empty()) {
                        p.resolve(std::string{});
                        return;
                    }
                    const auto exParams = v8::Object::New(iso);
                    setPropInt(c, exParams, "downSourceType", 1);
                    setPropInt(c, exParams, "triggerType", 1);
                    v8::Local<v8::Value> vArgs[5] = {
                            makeV8Peer(iso, c, peer),
                            v8Str(iso, msgId),
                            v8Str(iso, elemId),
                            v8::Integer::New(iso, 0),
                            exParams,
                    };
                    auto urlRes = callMethod(c, rmSvc, "getVideoPlayUrlV2", vArgs);
                    if (!urlRes) {
                        p.resolve(std::string{});
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            c,
                            *urlRes,
                            [iso, p](v8::Local<v8::Context> c2, v8::Local<v8::Value> uv) mutable {
                                if (uv->IsObject()) {
                                    if (const auto ur = getProp(c2, uv.As<v8::Object>(), "urlResult"); ur->IsObject()) {
                                        const auto urObj = ur.As<v8::Object>();
                                        for (const std::string_view key: {"domainUrl", "v4IpUrl", "v6IpUrl"}) {
                                            const auto arrVal = getProp(c2, urObj, key);
                                            if (!arrVal->IsArray() || arrVal.As<v8::Array>()->Length() == 0) {
                                                continue;
                                            }
                                            v8::Local<v8::Value> u0;
                                            if (arrVal.As<v8::Array>()->Get(c2, 0).ToLocal(&u0) && u0->IsObject()) {
                                                auto url = toUtf8(iso, getProp(c2, u0.As<v8::Object>(), "url"));
                                                if (!url.empty()) {
                                                    p.resolve(std::move(url));
                                                    return;
                                                }
                                            }
                                        }
                                    }
                                }
                                p.resolve(std::string{});
                            },
                            [p](const std::string&) mutable { p.resolve(std::string{}); });
                },
                [p](const std::string&) mutable { p.resolve(std::string{}); });
    });
}

auto NtEngineServiceBackend::downloadUrl(std::string url, std::string destPath) -> Async::Future<std::string> {
    Async::Promise<std::string> promise;
    auto                        future = promise.future();
    std::thread([promise = std::move(promise), url = std::move(url), destPath = std::move(destPath)]() mutable {
        const std::filesystem::path target = destPath.empty()
                                                     ? (Host::dataDirectory() / "downloads" / md5StringHex(url))
                                                     : std::filesystem::path{destPath};
        if (auto res = downloadHttpToFile(url, target); !res) {
            promise.reject(res.error());
        } else {
            promise.resolve(res->string());
        }
    }).detach();
    return future;
}

auto NtEngineServiceBackend::cleanCache() -> Async::Future<void> {
    std::error_code ec;
    std::filesystem::remove_all(Host::dataDirectory() / "temp_media", ec);
    if (NtSessionBridge::instance().isSessionReady()) {
        (void) co_await callKernelVoid(
                "StorageCleanService",
                "clearAllChatCacheInfo",
                [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
                false);
    }
    co_return;
}

auto NtEngineServiceBackend::getRecentList(const std::int32_t count)
        -> Async::Future<std::vector<Nt::RecentContactItem>> {
    return NtSessionBridge::instance().runAsync<std::vector<Nt::RecentContactItem>>(
            [count](v8::Isolate*                                              iso,
                    const v8::Local<v8::Context>                              ctx,
                    const Async::Promise<std::vector<Nt::RecentContactItem>>& p) {
                const auto rcSvc = NtSessionBridge::instance().getService(iso, ctx, "getRecentContactService");
                if (rcSvc.IsEmpty()) {
                    p.resolve({});
                    return;
                }
                v8::Local<v8::Value> snapArgs[1] = {v8::Integer::New(iso, 0)};
                auto                 res         = callMethod(ctx, rcSvc, "getRecentContactListSnapShot", snapArgs);
                if (!res) {
                    res = callMethod(ctx, rcSvc, "getRecentContactInfos");
                }
                if (!res) {
                    p.resolve({});
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, count, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            std::vector<Nt::RecentContactItem> out;
                            if (v->IsObject()) {
                                const auto root   = v.As<v8::Object>();
                                auto       arrVal = getProp(c, root, "relation");
                                if (!arrVal->IsArray()) {
                                    if (const auto infoVal = getProp(c, root, "info"); infoVal->IsObject()) {
                                        arrVal = getProp(c, infoVal.As<v8::Object>(), "changedList");
                                    }
                                }
                                if (!arrVal->IsArray()) {
                                    arrVal = getProp(c, root, "changedList");
                                }
                                if (arrVal->IsArray()) {
                                    const auto arr = arrVal.As<v8::Array>();
                                    const auto lim = (std::min) (arr->Length(),
                                                                 static_cast<std::uint32_t>(count > 0 ? count : 100));
                                    out.reserve(lim);
                                    for (std::uint32_t i = 0; i < lim; ++i) {
                                        v8::Local<v8::Value> item;
                                        if (arr->Get(c, i).ToLocal(&item) && item->IsObject()) {
                                            out.push_back(parseRecentContactObj(iso, c, item.As<v8::Object>()));
                                        }
                                    }
                                }
                            }
                            p.resolve(std::move(out));
                        },
                        [p](const std::string&) mutable { p.resolve({}); });
            });
}

auto NtEngineServiceBackend::setRecentPinned(Nt::Peer peer, const bool pinned) -> Async::Future<void> {
    return callKernelVoid("RecentContactService",
                          "setContactListTop",
                          [peer = std::move(peer), pinned](v8::Isolate*                       iso,
                                                           const v8::Local<v8::Context>       ctx,
                                                           std::vector<v8::Local<v8::Value>>& args) {
                              const auto item   = v8::Object::New(iso);
                              const bool isGrp  = (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group));
                              const auto uinVal = isGrp ? std::int64_t{0} : NtStore::instance().getUin(peer.peerUid);
                              setPropInt(ctx, item, "chatType", peer.chatType);
                              setPropStr(ctx, item, "uin", std::to_string(uinVal));
                              setPropStr(ctx, item, "uid", isGrp ? "" : peer.peerUid);
                              setPropStr(ctx, item, "groupCode", isGrp ? peer.peerUid : "0");
                              const auto arr = v8::Array::New(iso, 1);
                              (void) arr->Set(ctx, 0, item);
                              args.emplace_back(v8::Boolean::New(iso, pinned));
                              args.emplace_back(arr);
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
                    if (const auto mapRes = callMethod(ctx, rcSvc, "getMsgUnreadCount"); mapRes && !mapRes->IsEmpty()) {
                        std::int64_t total = 0;
                        bool         any   = false;
                        forEachV8MapOrObject(
                                iso, ctx, *mapRes, [&](const std::string&, const v8::Local<v8::Value> cntVal) {
                                    total += toInt64(ctx, cntVal);
                                    any = true;
                                });
                        if (any) {
                            p.resolve(total);
                            return;
                        }
                    }
                }
                p.resolve(-1);
            });
    if (direct && *direct >= 0) {
        co_return *direct;
    }
    auto list = co_await getRecentList(200);
    if (!list)
        co_return 0;
    std::int64_t total = 0;
    for (const auto& c: *list) {
        total += c.unreadCount;
    }
    co_return total;
}

auto NtEngineServiceBackend::getFavEmojis(const std::int32_t count) -> Async::Future<std::vector<Nt::CustomFaceInfo>> {
    return callKernel<std::vector<Nt::CustomFaceInfo>>(
            "MsgService",
            "fetchFavEmojiList",
            [count](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, ""));
                args.emplace_back(v8::Integer::New(iso, count > 0 ? count : 100));
                args.emplace_back(v8::Boolean::New(iso, true));
                args.emplace_back(v8::Boolean::New(iso, true));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::CustomFaceInfo> out;
                if (v->IsObject()) {
                    if (const auto list = getProp(c, v.As<v8::Object>(), "emojiInfoList"); list->IsArray()) {
                        const auto arr = list.As<v8::Array>();
                        out.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject())
                                continue;
                            const auto eo   = elem.As<v8::Object>();
                            auto       path = toUtf8(iso, getProp(c, eo, "emoOriginalPath"));
                            auto       url  = toUtf8(iso, getProp(c, eo, "url"));
                            if (url.empty() && !path.empty()) {
                                url = makeFileUri(path);
                            }
                            out.push_back(Nt::CustomFaceInfo{
                                    .emojiId    = toInt32(c, getProp(c, eo, "emoId")),
                                    .filePath   = std::move(path),
                                    .url        = std::move(url),
                                    .md5        = toUtf8(iso, getProp(c, eo, "md5")),
                                    .isAnimated = toBool(iso, getProp(c, eo, "isExist")),
                                    .packageId  = toInt32(c, getProp(c, eo, "epId")),
                            });
                        }
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::addFavEmoji(std::string imageFile) -> Async::Future<void> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        return Async::Future<void>::rejected(resolved.error());
    }
    const std::string localPath = resolved->localPath.string();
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
    const auto res = co_await callKernel<std::vector<Nt::BaseEmojiInfo>>(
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
                std::vector<Nt::BaseEmojiInfo> out;
                if (!v->IsObject()) {
                    return out;
                }
                const auto sysList = getProp(c, v.As<v8::Object>(), "sysEmojiGroupList");
                if (sysList->IsArray()) {
                    const auto groups = sysList.As<v8::Array>();
                    for (std::uint32_t gi = 0; gi < groups->Length(); ++gi) {
                        v8::Local<v8::Value> gv;
                        if (!groups->Get(c, gi).ToLocal(&gv) || !gv->IsObject())
                            continue;
                        const auto go       = gv.As<v8::Object>();
                        const auto listVal  = getProp(c, go, "sysEmojiList");
                        const auto groupCat = toInt32(c, getProp(c, go, "groupType"), 0);
                        if (!listVal->IsArray())
                            continue;
                        const auto arr = listVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> ev;
                            if (!arr->Get(c, i).ToLocal(&ev) || !ev->IsObject())
                                continue;
                            const auto eo = ev.As<v8::Object>();
                            out.push_back(Nt::BaseEmojiInfo{
                                    .emojiId    = toUtf8(iso, getProp(c, eo, "emojiId")),
                                    .emojiName  = toUtf8(iso, getProp(c, eo, "describe")),
                                    .qzoneCode  = toUtf8(iso, getProp(c, eo, "qzoneCode")),
                                    .pngPath    = toUtf8(iso, getProp(c, eo, "pngPath")),
                                    .apngPath   = toUtf8(iso, getProp(c, eo, "apngPath")),
                                    .lottiePath = toUtf8(iso, getProp(c, eo, "lottiePath")),
                            });
                        }
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::BaseEmojiInfo>{});
}

auto NtEngineServiceBackend::downloadBaseEmoji(std::string emojiId) -> Async::Future<std::string> {
    auto res = co_await callKernel<std::string>(
            "BaseEmojiService",
            "downloadBaseEmojiById",
            [emojiId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "emojiId", emojiId);
                setPropInt(ctx, req, "groupType", 1);
                setPropInt(ctx, req, "downloadType", 0);
                args.emplace_back(req);
            },
            [emojiId](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (v->IsObject()) {
                    auto p = toUtf8(iso, getProp(c, v.As<v8::Object>(), "path"));
                    if (!p.empty())
                        return p;
                    if (const auto paths = getProp(c, v.As<v8::Object>(), "paths"); !paths.IsEmpty()) {
                        if (const auto pv = lookupV8MapOrObject(iso, c, paths, emojiId);
                            !pv.IsEmpty() && pv->IsString()) {
                            return toUtf8(iso, pv);
                        }
                    }
                }
                return std::string{};
            },
            false);
    co_return res.value_or(std::string{});
}

auto NtEngineServiceBackend::fetchMarketFaceInfo(std::string        emojiId,
                                                 std::string        key,
                                                 const std::int32_t emojiPackageId)
        -> Async::Future<Nt::MarketFaceDetail> {
    Nt::MarketFaceDetail detail{};
    detail.emojiId        = emojiId;
    detail.key            = key;
    detail.emojiPackageId = emojiPackageId;

    if (emojiId.empty()) {
        co_return detail;
    }

    if (const auto indexed = NtStore::instance().lookupMediaElement(emojiId)) {
        if (detail.key.empty())
            detail.key = indexed->extraKey;
        if (detail.emojiPackageId == 0)
            detail.emojiPackageId = indexed->subElementType;
        if (indexed->width > 0)
            detail.width = indexed->width;
        if (indexed->height > 0)
            detail.height = indexed->height;
        detail.faceName = indexed->fileName;
        std::error_code ec;
        if (!indexed->sourcePath.empty() && std::filesystem::exists(indexed->sourcePath, ec)) {
            detail.path = indexed->sourcePath;
            detail.url  = makeFileUri(indexed->sourcePath);
            co_return detail;
        }
    }

    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [emojiId = detail.emojiId, epId = detail.emojiPackageId, encKey = detail.key](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto msgSvc = resolveKernelService(iso, ctx, "MsgService");
                if (msgSvc.IsEmpty()) {
                    p.resolve(std::string{});
                    return;
                }
                const std::array     eIds     = {emojiId};
                v8::Local<v8::Value> sArgs[3] = {
                        v8::Integer::New(iso, epId),
                        makeV8StringArray(iso, ctx, eIds),
                        v8::Integer::New(iso, 0),
                };
                if (const auto syncRes = callMethod(ctx, msgSvc, "getMarketEmoticonPathBySync", sArgs);
                    syncRes && !syncRes->IsEmpty()) {
                    std::string foundPath;
                    forEachV8MapOrObject(iso, ctx, *syncRes, [&](const std::string&, v8::Local<v8::Value> v) {
                        if (!foundPath.empty())
                            return;
                        if (v->IsString()) {
                            const auto      s = toUtf8(iso, v);
                            std::error_code ec;
                            if (!s.empty() && std::filesystem::exists(s, ec))
                                foundPath = s;
                        } else if (v->IsObject()) {
                            for (const char* k: {"path", "aioPreviewPath", "dynamicFacePath", "staticFacePath"}) {
                                const auto      s = toUtf8(iso, getProp(ctx, v.As<v8::Object>(), k));
                                std::error_code ec;
                                if (!s.empty() && std::filesystem::exists(s, ec)) {
                                    foundPath = s;
                                    break;
                                }
                            }
                        }
                    });
                    if (!foundPath.empty()) {
                        p.resolve(std::move(foundPath));
                        return;
                    }
                }

                auto       waitFut = NtEventRouter::instance().awaitEmojiDownload(iso, ctx, emojiId, 15000);
                const auto req     = v8::Object::New(iso);
                setPropStr(ctx, req, "eId", emojiId);
                setPropInt(ctx, req, "epId", epId);
                setPropStr(ctx, req, "name", "");
                setPropInt(ctx, req, "width", 300);
                setPropInt(ctx, req, "height", 300);
                setPropInt(ctx, req, "jobType", 0);
                setPropStr(ctx, req, "encryptKey", encKey);
                setPropStr(ctx, req, "filePath", "");
                v8::Local<v8::Value> fArgs[1] = {req};
                if (const auto fRes = callMethod(ctx, msgSvc, "fetchMarketEmoticonAioImage", fArgs); !fRes) {
                    p.resolve(std::string{});
                    return;
                }
                std::move(waitFut).then(
                        [p](const Expected<std::string>& done) mutable { p.resolve(done.value_or(std::string{})); });
            });

    if (dlPath && !dlPath->empty()) {
        detail.path = std::move(*dlPath);
        detail.url  = makeFileUri(detail.path);
    }
    co_return detail;
}

auto NtEngineServiceBackend::ocrImage(std::string imageFile) -> Async::Future<Nt::OcrResult> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        return Async::Future<Nt::OcrResult>::rejected(resolved.error());
    }
    const std::string localPath = resolved->localPath.string();
    return callKernel<Nt::OcrResult>(
            "RichMediaService",
            "getScreenOCR",
            [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, localPath));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                Nt::OcrResult out{};
                if (!v->IsObject()) {
                    return out;
                }
                if (const auto items = getProp(c, v.As<v8::Object>(), "result"); items->IsArray()) {
                    const auto arr = items.As<v8::Array>();
                    out.detections.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> tv;
                        if (!arr->Get(c, i).ToLocal(&tv) || !tv->IsObject())
                            continue;
                        const auto to   = tv.As<v8::Object>();
                        const auto line = toUtf8(iso, getProp(c, to, "text"));
                        if (!out.fullText.empty())
                            out.fullText += '\n';
                        out.fullText += line;
                        std::int32_t conf = 100;
                        if (const auto sc = toUtf8(iso, getProp(c, to, "score")); !sc.empty()) {
                            try {
                                const double d = std::stod(sc);
                                conf = d <= 1.0 ? static_cast<std::int32_t>(d * 100.0) : static_cast<std::int32_t>(d);
                            } catch (...) {}
                        }
                        out.detections.push_back(Nt::OcrTextDetection{
                                .text       = line,
                                .confidence = conf,
                        });
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::joinDragonEmoji(Nt::Peer peer, std::string msgId, const std::int32_t emojiId)
        -> Async::Future<void> {
    std::int64_t msgSeq = 0;
    if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
        msgSeq = stored->msgSeq;
    } else if (auto fetched = co_await getMessage(peer, msgId); fetched && *fetched) {
        msgSeq = (*fetched)->msgSeq;
    }
    if (auto r = co_await callKernelVoid(
                "MsgService",
                "JoinDragonGroupEmoji",
                [peer = std::move(peer), msgSeq, emojiId](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto req    = v8::Object::New(iso);
                    const auto seqStr = std::to_string(msgSeq);
                    setPropInt(ctx, req, "manageEmojiId", emojiId);
                    setPropStr(ctx, req, "manageMsgSeq", seqStr);
                    setPropStr(ctx, req, "latestMsgSeq", seqStr);
                    setProp(ctx, req, "peerContact", makeV8Peer(iso, ctx, peer));
                    args.emplace_back(req);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::getVersionInfo() const -> Nt::VersionInfo {
    const auto env = Host::environment();
    return Nt::VersionInfo{
            .appName         = "CloverNT",
            .appVersion      = CLOVERNT_VERSION_FULL,
            .protocolVersion = CloverQQVersion(),
            .runtimeMode     = env.mode,
            .qqVersion       = env.qqVersion,
            .buildId         = env.buildId,
    };
}

auto NtEngineServiceBackend::getStatus() const -> Nt::RuntimeStatusInfo {
    const auto self = NtStore::instance().getSelfAccount();
    const auto env  = Host::environment();
    return Nt::RuntimeStatusInfo{
            .online           = isOnline(),
            .good             = isReady(),
            .mode             = env.mode,
            .phase            = Host::phase(),
            .selfUin          = self.uin,
            .selfUid          = self.uid,
            .messagesReceived = NtStore::instance().messagesReceived(),
            .messagesSent     = NtStore::instance().messagesSent(),
            .lastMessageTime  = NtStore::instance().lastMessageTime(),
            .uptimeMs         = NtStore::instance().uptimeMs(),
    };
}

auto NtEngineServiceBackend::getDeviceInfo() const -> Nt::DeviceInfo {
    const auto  env     = Host::environment();
    std::string devName = "CloverNT";
    std::string osVer   = "Windows 10.0.22631";
    using GetCfgFn      = CloverBool(CloverNT_KERNEL_CALL*)(CloverHeadlessConfigSnapshot*);
    if (const auto fn = reinterpret_cast<GetCfgFn>(Host::resolveHostSymbol("CloverHostGetHeadlessConfig"))) {
        CloverHeadlessConfigSnapshot snap{};
        if (fn(&snap) != 0) {
            if (snap.hostName != nullptr && snap.hostName[0] != '\0')
                devName = snap.hostName;
            if (snap.osVersion != nullptr && snap.osVersion[0] != '\0')
                osVer = snap.osVersion;
        }
    }
    return Nt::DeviceInfo{
            .platform      = env.platform,
            .arch          = env.arch,
            .deviceName    = std::move(devName),
            .osVersion     = std::move(osVer),
            .kernelVersion = env.qqVersion,
    };
}

auto NtEngineServiceBackend::getServerTimeMs() -> Async::Future<std::int64_t> {
    auto res = co_await callKernel<std::int64_t>(
            "MSFService",
            "getServerTime",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                auto t = toInt64(ctx, val, 0);
                if (t > 0 && t < 10'000'000'000LL) {
                    t *= 1000LL;
                }
                return t;
            },
            false);
    if (res && *res > 0) {
        co_return *res;
    }
    co_return nowEpochMillis();
}

auto NtEngineServiceBackend::getMsfStatus() -> Async::Future<std::int32_t> {
    const auto res = co_await callKernel<std::int32_t>(
            "MSFService",
            "getMsfStatus",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return toInt32(ctx, val, 0);
            },
            false);
    co_return res.value_or(isOnline() ? 1 : 0);
}

auto NtEngineServiceBackend::computeFileMd5(std::string filePath) -> Async::Future<std::string> {
    auto resolved = resolveMediaResource(filePath, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    co_return std::move(resolved->md5Hex);
}

auto NtEngineServiceBackend::computeFileSha1(std::string filePath) -> Async::Future<std::string> {
    auto resolved = resolveMediaResource(filePath, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    co_return std::move(resolved->sha1Hex);
}

auto NtEngineServiceBackend::trimWorkingSet() -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                if (const auto util = NtSessionBridge::instance().wrapperUtil(iso, ctx); !util.IsEmpty()) {
#if defined(CloverNT_SYSTEM_WINDOWS)
                    const auto pid = static_cast<std::uint32_t>(GetCurrentProcessId());
#else
                    const auto pid = static_cast<std::uint32_t>(getpid());
#endif
                    v8::Local<v8::Value> args[1] = {v8::Integer::NewFromUnsigned(iso, pid)};
                    (void) callMethod(ctx, util, "emptyWorkingSet", args);
                }
                p.resolve();
            });
}

auto NtEngineServiceBackend::callOidb(const std::uint32_t       cmd,
                                      const std::uint32_t       serviceType,
                                      std::vector<std::uint8_t> body,
                                      const std::uint32_t       timeoutMs) -> Async::Future<std::vector<std::uint8_t>> {
    return PacketFallback::callOidb(cmd, serviceType, std::move(body), timeoutMs);
}

auto NtEngineServiceBackend::sendMsfRequest(std::string               command,
                                            std::vector<std::uint8_t> body,
                                            const std::uint32_t timeoutMs) -> Async::Future<std::vector<std::uint8_t>> {
    return PacketFallback::sendRawSso(std::move(command), std::move(body), timeoutMs);
}

auto NtEngineServiceBackend::instance() noexcept -> NtEngineServiceBackend& {
    static auto* const sInstance = new NtEngineServiceBackend{};
    return *sInstance;
}

} // namespace CloverNT::Core::NtEngine
