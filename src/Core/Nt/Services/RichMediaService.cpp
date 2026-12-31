#include <CloverNT/Core/Nt/Protocol/SsoPacketRpc.hpp>
#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::FileMediaDetail;

namespace {

    auto CancelTimedOutRichMediaElement(const StoredMediaElement& idx) -> Async::Future<> {
        return CallKernelVoid(
                "MsgService",
                "cancelGetRichMediaElement",
                [idx](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto req = v8::Object::New(iso);
                    SetPropertyStr(ctx, req, "msgId", idx.msgId);
                    SetPropertyInt(ctx, req, "chatType", idx.chatType);
                    SetPropertyStr(ctx, req, "peerUid", idx.peerUid);
                    SetPropertyStr(ctx, req, "elementId", idx.elementId);
                    SetPropertyInt(ctx, req, "downloadType", 1);
                    SetPropertyInt(ctx, req, "thumbSize", 0);
                    SetPropertyStr(ctx, req, "filePath", "");
                    SetPropertyStr(ctx, req, "fileModelId", "0");
                    SetPropertyInt(ctx, req, "downSourceType", 1);
                    SetPropertyInt(ctx, req, "triggerType", 0);
                    args.emplace_back(req);
                },
                NtCallOptions{.policy = NtPolicy::ignore, .timeoutMs = 3000});
    }

    auto CancelTimedOutTransferTask(Peer peer, std::string modelId) -> Async::Future<> {
        return CallKernelVoid(
                "RichMediaService",
                "cancelTransferTask",
                [peer = std::move(peer), modelId = std::move(modelId)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array models = {modelId};
                    const auto       tt     = v8::Array::New(iso, 1);
                    (void) tt->Set(ctx, 0, v8::Integer::New(iso, 2));
                    args.emplace_back(MakeV8Peer(iso, ctx, peer));
                    args.emplace_back(MakeV8StringArray(iso, ctx, models));
                    args.emplace_back(tt);
                },
                NtCallOptions{.policy = NtPolicy::ignore, .timeoutMs = 3000});
    }

} // namespace

auto RichMediaService::downloadMessageMedia(Peer               peer,
                                            std::string        msgId,
                                            std::string        elementId,
                                            const std::int32_t downloadType,
                                            const std::int32_t thumbSize,
                                            std::string        savePath) const -> Async::Future<std::string> {
    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [peer      = std::move(peer),
             msgId     = std::move(msgId),
             elementId = std::move(elementId),
             downloadType,
             thumbSize,
             savePath = std::move(savePath)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto msgSvc = ResolveKernelService(iso, ctx, "MsgService");
                if (msgSvc.IsEmpty()) {
                    p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                    return;
                }
                const std::int32_t dlType = downloadType > 0 ? downloadType : 1;
                const std::int32_t tSize  = thumbSize >= 0 ? thumbSize : 0;
                const std::string  waitElem =
                        (dlType == 2 && !elementId.empty()) ? std::format("{}:thumb:{}", elementId, tSize) : elementId;
                auto [waitFut, cancelWait] =
                        NtEventRouter::instance().awaitRichMediaDownload(iso, ctx, msgId, waitElem, 30000);

                const auto getReq = v8::Object::New(iso);
                SetPropertyStr(ctx, getReq, "msgId", msgId);
                SetPropertyInt(ctx, getReq, "chatType", peer.chatType);
                SetPropertyStr(ctx, getReq, "peerUid", peer.peerUid);
                if (peer.chatType == 4 || !peer.guildId.empty()) {
                    SetPropertyStr(ctx, getReq, "guildId", !peer.guildId.empty() ? peer.guildId : peer.peerUid);
                }
                SetPropertyStr(ctx, getReq, "elementId", elementId);
                SetPropertyInt(ctx, getReq, "downloadType", dlType);
                SetPropertyInt(ctx, getReq, "thumbSize", tSize);
                SetPropertyStr(ctx, getReq, "filePath", savePath);
                SetPropertyStr(ctx, getReq, "fileModelId", "0");
                SetPropertyInt(ctx, getReq, "downSourceType", 1);
                SetPropertyInt(ctx, getReq, "triggerType", 0);

                v8::Local<v8::Value> args[1] = {getReq};
                if (auto res = CallMethod(ctx, msgSvc, "downloadRichMedia", args); !res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                std::move(waitFut).then([msgId, elementId, savePath, dlType, p](Expected<std::string> done) mutable {
                    if (!done) {
                        p.reject(done.error());
                        return;
                    }
                    std::string finalPath = *done;
                    if (std::error_code ec; finalPath.empty() || !std::filesystem::exists(Utf8ToPath(finalPath), ec)) {
                        p.reject(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "downloadRichMedia completed without an existing file on disk"));
                        return;
                    }
                    if (!savePath.empty() && finalPath != savePath) {
                        if (!CopyFileUtf8(finalPath, savePath)) {
                            p.reject(MakeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "failed copying downloaded media to savePath"));
                            return;
                        }
                        finalPath = savePath;
                    }
                    if (dlType != 2) {
                        NtStore::instance().updateMediaElementPath(msgId, elementId, finalPath);
                    }
                    p.resolve(std::move(finalPath));
                });
            });
    co_return dlPath;
}

auto RichMediaService::downloadMediaByToken(std::string token, std::string savePath) const
        -> Async::Future<MediaResourceInfo> {
    return DownloadMediaByTokenImpl(std::move(token), std::move(savePath), 0);
}

auto RichMediaService::uploadFileWithoutMsg(Peer peer, std::string filePath, const std::int32_t bizType) const
        -> Async::Future<MediaResourceInfo> {
    const bool isGroup = peer.chatType == static_cast<std::int32_t>(ChatType::Group);
    struct PreparedUpload {
        ResolvedResource resolved;
        std::int32_t     actualBiz{0};
    };
    auto prepRes = co_await NtSubsystem::IoPool().submit(
            [filePath = std::move(filePath), bizType, isGroup]() -> Expected<PreparedUpload> {
                auto resolved = ResolveMediaResource(filePath, "bin");
                if (!resolved) {
                    return Unexpected(std::move(resolved).error());
                }
                std::int32_t actualBiz = bizType;
                if (actualBiz <= 0) {
                    if (InspectImageFile(resolved->localPath).valid) {
                        actualBiz = static_cast<std::int32_t>(
                                Protocol::ResolveRmFileBizType(isGroup, Protocol::RmFileMediaKind::Image));
                    } else if (InspectVideoFile(resolved->localPath).valid) {
                        actualBiz = static_cast<std::int32_t>(
                                Protocol::ResolveRmFileBizType(isGroup, Protocol::RmFileMediaKind::Video));
                    } else if (InspectAudioFile(resolved->localPath).valid) {
                        actualBiz = static_cast<std::int32_t>(
                                Protocol::ResolveRmFileBizType(isGroup, Protocol::RmFileMediaKind::Voice));
                    } else {
                        actualBiz = static_cast<std::int32_t>(
                                Protocol::ResolveRmFileBizType(isGroup, Protocol::RmFileMediaKind::File));
                    }
                }
                return PreparedUpload{.resolved = std::move(*resolved), .actualBiz = actualBiz};
            });
    if (!prepRes) {
        co_return Unexpected(prepRes.error());
    }
    const auto        transferId = NextUploadTransferId();
    const auto        actualBiz  = prepRes->actualBiz;
    const auto&       resolved   = prepRes->resolved;
    const std::string localPath  = PathToUtf8(resolved.localPath);
    std::string       peerUid    = peer.peerUid;
    if (!isGroup && peerUid.empty()) {
        peerUid = NtStore::instance().getSelfAccount().uid;
    }

    MediaResourceInfo out{};
    out.path     = localPath;
    out.url      = MakeFileUri(resolved.localPath);
    out.fileName = resolved.fileName;
    out.md5      = resolved.md5Hex;
    out.size     = resolved.fileSize;

    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<UploadedRichMediaResult>>(
            [transferId, actualBiz, localPath, peerUid](
                    v8::Isolate*                                                  iso,
                    const v8::Local<v8::Context>                                  ctx,
                    const Async::Promise<Async::Future<UploadedRichMediaResult>>& p) {
                const auto rmSvc = ResolveKernelService(iso, ctx, "RichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                    return;
                }
                auto [doneFut, cancelWait] = NtEventRouter::instance().awaitRichMediaUpload(iso, ctx, localPath, 30000);
                const auto params          = v8::Object::New(iso);
                SetProperty(ctx, params, "transferId", v8::Integer::NewFromUnsigned(iso, transferId));
                SetPropertyInt(ctx, params, "bizType", actualBiz);
                SetPropertyStr(ctx, params, "filePath", localPath);
                SetPropertyStr(ctx, params, "peerUid", peerUid);
                SetPropertyBool(ctx, params, "useNTV2", true);
                v8::Local<v8::Value> args[1] = {params};
                auto                 res     = CallMethod(ctx, rmSvc, "uploadRMFileWithoutMsg", args);
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, cancelWait](const v8::Local<v8::Context> c2, const v8::Local<v8::Value> v) {
                            if (auto ok = CheckNtCallResult(iso, c2, v, "uploadRMFileWithoutMsg"); !ok) {
                                cancelWait(ok.error());
                            }
                        },
                        [cancelWait](const std::string& err) {
                            cancelWait(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
                p.resolve(std::move(doneFut));
            });
    if (!waitFut) {
        co_return Unexpected(waitFut.error());
    }
    auto uploaded = co_await std::move(*waitFut);
    if (!uploaded) {
        co_return Unexpected(uploaded.error());
    }
    out.fileId = uploaded->fileId;
    co_return out;
}

auto RichMediaService::getVideoPlayUrl(Peer peer, std::string msgId, std::string elementId) const
        -> Async::Future<std::string> {
    if (elementId.empty()) {
        co_return co_await Client().file().getVideoUrl(std::move(peer), std::move(msgId));
    }
    co_return co_await CallKernel<std::string>(
            "RichMediaService",
            "getVideoPlayUrlV2",
            [peer = std::move(peer), msgId = std::move(msgId), elementId = std::move(elementId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto exParams = v8::Object::New(iso);
                SetPropertyInt(ctx, exParams, "downSourceType", 0);
                SetPropertyInt(ctx, exParams, "triggerType", 0);
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(V8Str(iso, msgId));
                args.emplace_back(V8Str(iso, elementId));
                args.emplace_back(v8::Integer::New(iso, 0));
                args.emplace_back(exParams);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c2,
               const v8::Local<v8::Value>   uv) -> Expected<std::string> {
                if (uv->IsObject()) {
                    if (const auto ur = GetProperty(c2, uv.As<v8::Object>(), "urlResult"); ur->IsObject()) {
                        const auto urObj = ur.As<v8::Object>();
                        for (const std::string_view key: {"domainUrl", "v4IpUrl", "v6IpUrl"}) {
                            const auto arrVal = GetProperty(c2, urObj, key);
                            if (!arrVal->IsArray() || arrVal.As<v8::Array>()->Length() == 0) {
                                continue;
                            }
                            v8::Local<v8::Value> u0;
                            if (arrVal.As<v8::Array>()->Get(c2, 0).ToLocal(&u0) && u0->IsObject()) {
                                if (auto url = ToUtf8(iso, GetProperty(c2, u0.As<v8::Object>(), "url")); !url.empty()) {
                                    return url;
                                }
                            }
                        }
                    }
                }
                return Unexpected(
                        MakeError(ErrorCategory::General, CommonErrorCode::NotFound, "video play URL unavailable"));
            });
}

auto RichMediaService::downloadGroupFile(const std::int64_t groupId,
                                         std::string        fileId,
                                         const std::int32_t busId,
                                         std::string        savePath) const -> Async::Future<MediaResourceInfo> {
    if (groupId <= 0 || fileId.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId or fileId"));
    }

    if (const auto indexed = NtStore::instance().lookupMediaElement(fileId, 3);
        indexed && !indexed->msgId.empty() && !indexed->elementId.empty()) {
        auto byMsg = co_await DownloadMediaByTokenImpl(fileId, savePath, 3);
        if (byMsg && !byMsg->path.empty()) {
            co_return std::move(*byMsg);
        }
        if (!byMsg && byMsg.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout)) {
            (void) co_await CancelTimedOutRichMediaElement(*indexed);
        }
    }

    std::string  fileName;
    std::int64_t fileSize = 0;
    std::string  md5;
    std::int32_t actualBus = busId > 0 ? busId : 102;

    if (auto metaRes = co_await getGroupFileInfo(groupId, fileId); metaRes && *metaRes) {
        const auto& meta = **metaRes;
        fileName         = meta.fileName;
        fileSize         = meta.fileSize;
        md5              = meta.md5;
        if (meta.busId > 0) {
            actualBus = meta.busId;
        }
        if (std::error_code ec; !meta.localPath.empty() && std::filesystem::exists(Utf8ToPath(meta.localPath), ec)) {
            MediaResourceInfo existing{};
            existing.fileId   = fileId;
            existing.path     = meta.localPath;
            existing.fileName = fileName;
            existing.size     = fileSize;
            existing.md5      = md5;
            if (!savePath.empty() && existing.path != savePath) {
                if (!CopyFileUtf8(existing.path, savePath)) {
                    co_return Unexpected(MakeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "failed copying group file to savePath"));
                }
                existing.path = savePath;
            }
            PopulateLocalMediaSummary(existing);
            co_return existing;
        }
    }

    const auto            safeName   = SanitizeFileName(fileName, Md5StringHex(fileId) + ".bin");
    std::filesystem::path targetPath = savePath.empty() ? Host::GetDataDirectory() / "downloads" / "group_files" /
                                                                  std::to_string(groupId) / Utf8ToPath(safeName)
                                                        : Utf8ToPath(savePath);
    std::error_code       ec;
    std::filesystem::create_directories(targetPath.parent_path(), ec);
    const std::string targetPathStr = PathToUtf8(targetPath);

    std::string downloadedPath;
    if (const auto modelId = NtStore::instance().getGroupFileModelId(groupId, fileId);
        !modelId.empty() && modelId != "0") {
        auto dlByModel = co_await NtSessionBridge::instance().runAsync<std::string>(
                [groupId, modelId, targetPathStr](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                    const auto rmSvc = ResolveKernelService(iso, ctx, "RichMediaService");
                    if (rmSvc.IsEmpty()) {
                        p.reject(MakeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                        return;
                    }
                    auto [waitFut, cancelWait] =
                            NtEventRouter::instance().awaitRichMediaDownload(iso, ctx, "model", modelId, 60000);
                    const std::array     models  = {modelId};
                    v8::Local<v8::Value> args[3] = {
                            MakeV8Peer(iso, ctx, Peer::groupPeer(std::to_string(groupId))),
                            MakeV8StringArray(iso, ctx, models),
                            V8Str(iso, targetPathStr),
                    };
                    auto callRes = CallMethod(ctx, rmSvc, "downloadFileForModelId", args);
                    if (!callRes) {
                        cancelWait(callRes.error());
                        p.reject(callRes.error());
                        return;
                    }
                    AttachV8PromiseContinuation(
                            iso,
                            ctx,
                            *callRes,
                            [iso, cancelWait](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                                if (auto ok = CheckNtCallResult(iso, c, v, "downloadFileForModelId"); !ok) {
                                    cancelWait(ok.error());
                                }
                            },
                            [cancelWait](const std::string& err) {
                                cancelWait(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                    std::move(waitFut).then([targetPathStr, p](Expected<std::string> done) mutable {
                        if (!done) {
                            p.reject(done.error());
                            return;
                        }
                        std::string finalPath = *done;
                        if (std::error_code fsEc;
                            finalPath.empty() || !std::filesystem::exists(Utf8ToPath(finalPath), fsEc)) {
                            p.reject(MakeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "group file download completed without an existing file on disk"));
                            return;
                        }
                        if (!targetPathStr.empty() && finalPath != targetPathStr) {
                            if (CopyFileUtf8(finalPath, targetPathStr)) {
                                finalPath = targetPathStr;
                            }
                        }
                        p.resolve(std::move(finalPath));
                    });
                });
        if (dlByModel) {
            downloadedPath = std::move(*dlByModel);
        } else if (dlByModel.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout)) {
            (void) co_await CancelTimedOutTransferTask(Peer::groupPeer(std::to_string(groupId)), modelId);
        }
    }

    if (downloadedPath.empty()) {
        auto urlRes = co_await Client().file().getGroupFileUrl(groupId, fileId, actualBus);
        if (!urlRes) {
            co_return Unexpected(urlRes.error());
        }
        auto httpDl = co_await Client().file().downloadUrl(*urlRes, targetPathStr);
        if (!httpDl) {
            co_return Unexpected(httpDl.error());
        }
        downloadedPath = std::move(*httpDl);
    }

    MediaResourceInfo info{};
    info.fileId   = std::move(fileId);
    info.path     = std::move(downloadedPath);
    info.fileName = !fileName.empty() ? fileName : safeName;
    info.size     = fileSize;
    info.md5      = std::move(md5);
    PopulateLocalMediaSummary(info);
    co_return info;
}

auto RichMediaService::downloadPrivateFile(const std::int64_t userUin,
                                           std::string        fileUuid,
                                           std::string        fileName,
                                           const std::int64_t fileSize,
                                           std::string        savePath) const -> Async::Future<MediaResourceInfo> {
    if (fileUuid.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty private fileUuid"));
    }

    std::string  modelId = "0";
    std::string  fileHash;
    std::int64_t actualSz = fileSize;
    std::string  cachedUid;
    if (const auto indexed = NtStore::instance().lookupMediaElement(fileUuid, 3)) {
        if (!indexed->sourcePath.empty() || (!indexed->msgId.empty() && !indexed->elementId.empty())) {
            auto byMsg = co_await DownloadMediaByTokenImpl(fileUuid, savePath, 3);
            if (byMsg && !byMsg->path.empty()) {
                co_return std::move(*byMsg);
            }
            if (!byMsg && byMsg.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout) &&
                !indexed->msgId.empty() && !indexed->elementId.empty()) {
                (void) co_await CancelTimedOutRichMediaElement(*indexed);
            }
        }
        if (fileName.empty()) {
            fileName = indexed->fileName;
        }
        if (actualSz <= 0) {
            actualSz = indexed->fileSize;
        }
        if (!indexed->fileModelId.empty()) {
            modelId = indexed->fileModelId;
        }
        fileHash  = !indexed->extraKey.empty() ? indexed->extraKey : indexed->md5;
        cachedUid = indexed->peerUid;
    }

    const auto  self = NtStore::instance().getSelfAccount();
    std::string targetUid;
    if (userUin > 0) {
        if (userUin == self.uin && !self.uid.empty()) {
            targetUid = self.uid;
        } else {
            auto uidRes = co_await Client().user().resolveUid(userUin);
            if (!uidRes || uidRes->empty()) {
                co_return Unexpected(MakeError(
                        ErrorCategory::General, CommonErrorCode::NotFound, "private file peer uid not found"));
            }
            targetUid = std::move(*uidRes);
        }
    } else {
        targetUid = !cachedUid.empty() ? cachedUid : self.uid;
    }
    if (targetUid.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidState, "private file peer uid unavailable"));
    }

    const auto            safeName = SanitizeFileName(fileName, Md5StringHex(fileUuid) + ".bin");
    std::filesystem::path targetPath =
            savePath.empty() ? Host::GetDataDirectory() / "downloads" / "c2c_files" / Utf8ToPath(safeName)
                             : Utf8ToPath(savePath);
    std::error_code ec;
    std::filesystem::create_directories(targetPath.parent_path(), ec);
    const std::string targetPathStr = PathToUtf8(targetPath);

    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [targetUid, fileUuid, safeName, actualSz, modelId, targetPathStr](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto rmSvc = ResolveKernelService(iso, ctx, "RichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                    return;
                }
                auto [waitFut, cancelWait] =
                        NtEventRouter::instance().awaitRichMediaDownload(iso, ctx, "file", fileUuid, 60000);

                const auto param = v8::Object::New(iso);
                SetPropertyStr(ctx, param, "fileId", fileUuid);
                SetPropertyStr(ctx, param, "fileName", safeName);
                SetPropertyStr(ctx, param, "fileSize", std::to_string(actualSz));
                SetPropertyStr(ctx, param, "fileModelId", modelId);
                const auto paramArr = v8::Array::New(iso, 1);
                (void) paramArr->Set(ctx, 0, param);

                v8::Local<v8::Value> args[3] = {
                        MakeV8Peer(iso, ctx, Peer::privatePeer(targetUid)),
                        V8Str(iso, targetPathStr),
                        paramArr,
                };
                if (auto res = CallMethod(ctx, rmSvc, "downloadFileForFileUuid", args); !res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                std::move(waitFut).then([targetPathStr, p](Expected<std::string> done) mutable {
                    if (!done) {
                        p.reject(done.error());
                        return;
                    }
                    std::string finalPath = *done;
                    if (std::error_code fsEc;
                        finalPath.empty() || !std::filesystem::exists(Utf8ToPath(finalPath), fsEc)) {
                        p.reject(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "private file download completed without an existing file on disk"));
                        return;
                    }
                    if (!targetPathStr.empty() && finalPath != targetPathStr) {
                        if (CopyFileUtf8(finalPath, targetPathStr)) {
                            finalPath = targetPathStr;
                        }
                    }
                    p.resolve(std::move(finalPath));
                });
            });

    std::string finalPath;
    if (dlPath) {
        finalPath = std::move(*dlPath);
    } else {
        if (dlPath.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout) && !modelId.empty() &&
            modelId != "0") {
            (void) co_await CancelTimedOutTransferTask(Peer::privatePeer(targetUid), modelId);
        }
        if (auto urlRes = co_await Client().file().getPrivateFileUrl(userUin, fileUuid, fileHash); urlRes) {
            if (auto httpDl = co_await Client().file().downloadUrl(*urlRes, targetPathStr); httpDl) {
                finalPath = std::move(*httpDl);
            } else {
                co_return Unexpected(httpDl.error());
            }
        } else {
            co_return Unexpected(dlPath.error());
        }
    }

    MediaResourceInfo info{};
    info.fileId   = std::move(fileUuid);
    info.path     = std::move(finalPath);
    info.fileName = safeName;
    info.size     = actualSz;
    PopulateLocalMediaSummary(info);
    co_return info;
}

auto RichMediaService::renameGroupFile(const std::int64_t groupId,
                                       std::string        fileId,
                                       std::string        parentFolderId,
                                       std::string        newFileName,
                                       const std::int32_t busId) const -> Async::Future<> {
    std::int32_t actualBus    = busId;
    std::string  actualParent = std::move(parentFolderId);
    if (actualParent.empty() || actualBus <= 0) {
        if (auto meta = co_await getGroupFileInfo(groupId, fileId); meta && *meta) {
            if (actualParent.empty() && !(*meta)->parentFolderId.empty()) {
                actualParent = (*meta)->parentFolderId;
            }
            if (actualBus <= 0 && (*meta)->busId > 0) {
                actualBus = (*meta)->busId;
            }
        }
    }
    if (auto r = co_await CallKernelVoid(
                "RichMediaService",
                "renameGroupFile",
                [groupId,
                 fileId       = std::move(fileId),
                 actualParent = std::move(actualParent),
                 newFileName  = std::move(newFileName),
                 actualBus](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8::Integer::New(iso, actualBus > 0 ? actualBus : 102));
                    args.emplace_back(V8Str(iso, fileId));
                    args.emplace_back(V8Str(iso, actualParent.empty() ? "/" : actualParent));
                    args.emplace_back(V8Str(iso, newFileName));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
    co_return {};
}

auto RichMediaService::transGroupFile(const std::int64_t groupId, std::string fileId) const -> Async::Future<> {
    return CallKernelVoid("RichMediaService",
                          "transGroupFile",
                          [groupId, fileId = std::move(fileId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                              args.emplace_back(V8Str(iso, fileId));
                          });
}

auto RichMediaService::getGroupFileInfo(const std::int64_t groupId, std::string fileId) const
        -> Async::Future<std::optional<GroupFileInfo>> {
    if (groupId <= 0 || fileId.empty()) {
        co_return std::nullopt;
    }
    if (auto oidbRes = co_await Protocol::QueryGroupFileInfo0x6d8_0(groupId, fileId); oidbRes && *oidbRes) {
        co_return std::move(*oidbRes);
    }
    auto rootRes = co_await Client().file().getGroupRootFiles(groupId);
    if (!rootRes) {
        co_return Unexpected(rootRes.error());
    }
    for (auto& f: rootRes->files) {
        if (f.fileId == fileId) {
            co_return std::move(f);
        }
    }
    for (const auto& folder: rootRes->folders) {
        if (folder.folderId.empty()) {
            continue;
        }
        if (auto subRes = co_await Client().file().getGroupFolderFiles(groupId, folder.folderId); subRes) {
            for (auto& f: subRes->files) {
                if (f.fileId == fileId) {
                    co_return std::move(f);
                }
            }
        }
    }
    co_return std::nullopt;
}

auto RichMediaService::searchGroupFiles(std::vector<std::int64_t> groupIds,
                                        std::string               keyword,
                                        const std::int32_t count) const -> Async::Future<std::vector<GroupFileInfo>> {
    if (keyword.empty()) {
        co_return std::vector<GroupFileInfo>{};
    }
    std::vector<std::string> groupStrs;
    std::vector<std::string> groupNames;
    if (groupIds.empty()) {
        if (auto allGroups = co_await Client().group().getList(false); allGroups) {
            groupStrs.reserve(allGroups->size());
            groupNames.reserve(allGroups->size());
            for (const auto& g: *allGroups) {
                if (g.groupId > 0) {
                    const auto code = std::to_string(g.groupId);
                    groupStrs.push_back(code);
                    groupNames.push_back(!g.groupName.empty() ? g.groupName : code);
                }
            }
        }
    } else {
        groupStrs.reserve(groupIds.size());
        groupNames.reserve(groupIds.size());
        for (const auto gid: groupIds) {
            if (gid > 0) {
                const auto code = std::to_string(gid);
                groupStrs.push_back(code);
                if (const auto g = NtStore::instance().getGroup(gid); g && !g->groupName.empty()) {
                    groupNames.push_back(g->groupName);
                } else {
                    groupNames.push_back(code);
                }
            }
        }
    }
    if (groupStrs.empty()) {
        co_return std::vector<GroupFileInfo>{};
    }

    const std::int32_t effectiveCount = count > 0 ? count : 20;
    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::vector<GroupFileInfo>>>(
            [groupStrs  = std::move(groupStrs),
             groupNames = std::move(groupNames),
             keyword    = std::move(keyword),
             effectiveCount](v8::Isolate*                                                     iso,
                             const v8::Local<v8::Context>                                     ctx,
                             const Async::Promise<Async::Future<std::vector<GroupFileInfo>>>& p) {
                const auto rmSvc = ResolveKernelService(iso, ctx, "RichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                    return;
                }
                const std::array keywords = {keyword};
                const auto       params   = v8::Object::New(iso);
                SetProperty(ctx, params, "groupIds", MakeV8StringArray(iso, ctx, groupStrs));
                SetProperty(ctx, params, "groupNames", MakeV8StringArray(iso, ctx, groupNames));
                SetPropertyInt(ctx, params, "fileType", 1000);
                SetPropertyStr(ctx, params, "context", "");
                SetPropertyInt(ctx, params, "count", effectiveCount);
                SetPropertyInt(ctx, params, "sortType", 0);

                v8::Local<v8::Value> args[2] = {MakeV8StringArray(iso, ctx, keywords), params};
                auto                 res     = CallMethod(ctx, rmSvc, "searchGroupFile", args);
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                if ((*res)->IsNumber() || (*res)->IsBigInt()) {
                    const auto reqId = ToInt32(ctx, *res, -1);
                    if (reqId < 0) {
                        p.reject(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "searchGroupFile returned invalid searchId"));
                        return;
                    }
                    p.resolve(NtEventRouter::instance().awaitGroupFileSearch(iso, ctx, reqId, 8000).future);
                    return;
                }
                auto [fallbackFut, cancelFallback] = NtEventRouter::instance().awaitGroupFileSearch(iso, ctx, -1, 8000);
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p, cancelFallback, fallbackFut = std::move(fallbackFut)](
                                const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (v->IsNumber() || v->IsBigInt()) {
                                if (const auto reqId = ToInt32(c, v, -1); reqId >= 0 && !fallbackFut.ready()) {
                                    cancelFallback(MakeError(ErrorCategory::General,
                                                             CommonErrorCode::Cancelled,
                                                             "replaced by concrete searchId"));
                                    p.resolve(
                                            NtEventRouter::instance().awaitGroupFileSearch(iso, c, reqId, 8000).future);
                                } else {
                                    p.resolve(std::move(fallbackFut));
                                }
                                return;
                            }
                            if (auto ok = CheckNtCallResult(iso, c, v, "searchGroupFile"); !ok) {
                                cancelFallback(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(fallbackFut));
                        },
                        [p, cancelFallback](const std::string& err) mutable {
                            const auto e = MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err);
                            cancelFallback(e);
                            p.reject(e);
                        });
            });
    if (!waitFut) {
        co_return Unexpected(waitFut.error());
    }
    auto matches = co_await std::move(*waitFut);
    if (!matches) {
        co_return Unexpected(matches.error());
    }
    if (count > 0 && matches->size() > static_cast<std::size_t>(count)) {
        matches->resize(static_cast<std::size_t>(count));
    }
    co_return std::move(*matches);
}

auto RichMediaService::cancelTransferTask(Peer peer, std::vector<std::string> fileModelIds) const -> Async::Future<> {
    return CallKernelVoid(
            "RichMediaService",
            "cancelTransferTask",
            [peer = std::move(peer), fileModelIds = std::move(fileModelIds)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto statusTypes = v8::Array::New(iso, 2);
                (void) statusTypes->Set(ctx, 0, v8::Integer::New(iso, 1));
                (void) statusTypes->Set(ctx, 1, v8::Integer::New(iso, 2));
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(MakeV8StringArray(iso, ctx, fileModelIds));
                args.emplace_back(statusTypes);
            });
}

auto RichMediaService::translateImage(std::string imageFile, std::string targetLang) const
        -> Async::Future<std::string> {
    auto resolved = co_await ResolveMediaResourceAsync(std::move(imageFile), "jpg");
    if (!resolved) {
        co_return Unexpected(resolved.error());
    }
    const std::string localPath = PathToUtf8(resolved->localPath);
    co_return co_await CallKernel<std::string>(
            "RichMediaService",
            "imageTranslate",
            [localPath, targetLang = std::move(targetLang)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, localPath));
                args.emplace_back(V8Str(iso, targetLang.empty() ? "zh" : targetLang));
                args.emplace_back(v8::Integer::New(iso, 300));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (v->IsObject()) {
                    if (const auto rsp = GetProperty(c, v.As<v8::Object>(), "rsp"); rsp->IsObject()) {
                        return V8ToJson(iso, c, rsp).dump();
                    }
                }
                return V8ToJson(iso, c, v).dump();
            });
}

auto RichMediaService::getTempDir(std::string kind) const -> Async::Future<std::string> {
    std::string  method      = "getRichMeidaTmpPath";
    std::int32_t elementType = 3;
    if (kind == "pic" || kind == "image") {
        method      = "getPicTmpPath";
        elementType = 2;
    } else if (kind == "video") {
        method      = "getVideoTmpPath";
        elementType = 5;
    } else if (kind == "ptt" || kind == "voice" || kind == "audio") {
        method      = "getPttTmpPath";
        elementType = 4;
    } else if (kind == "file") {
        method      = "getFileTmpPath";
        elementType = 3;
    }
    co_return co_await NtSessionBridge::instance().runAsync<std::string>([method = std::move(method), elementType](
                                                                                 v8::Isolate*                       iso,
                                                                                 const v8::Local<v8::Context>       ctx,
                                                                                 const Async::Promise<std::string>& p) {
        const auto rmSvc = ResolveKernelService(iso, ctx, "RichMediaService");
        if (rmSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
            return;
        }
        if (const auto res = CallMethod(ctx, rmSvc, method); res && !res->IsEmpty()) {
            if ((*res)->IsArray() && res->As<v8::Array>()->Length() > 0) {
                v8::Local<v8::Value> first;
                if (res->As<v8::Array>()->Get(ctx, 0).ToLocal(&first) && first->IsString()) {
                    if (auto dir = ToUtf8(iso, first); !dir.empty()) {
                        p.resolve(std::move(dir));
                        return;
                    }
                }
            } else if ((*res)->IsString()) {
                if (auto dir = ToUtf8(iso, *res); !dir.empty()) {
                    p.resolve(std::move(dir));
                    return;
                }
            }
        }
        v8::Local<v8::Value> dirArgs[3] = {
                v8::Integer::New(iso, elementType),
                v8::Integer::New(iso, 1),
                v8::Boolean::New(iso, true),
        };
        if (const auto dirRes = CallMethod(ctx, rmSvc, "getRichMediaFileDir", dirArgs);
            dirRes && !dirRes->IsEmpty() && (*dirRes)->IsString()) {
            if (auto dir = ToUtf8(iso, *dirRes); !dir.empty()) {
                p.resolve(std::move(dir));
                return;
            }
        }
        p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "RichMedia temp dir unavailable"));
    });
}

} // namespace CloverNT::Nt
