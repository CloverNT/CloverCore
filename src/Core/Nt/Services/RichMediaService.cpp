#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace FileMediaDetail;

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
                if (peer.chatType == 4 || !peer.guildId.empty()) {
                    setPropStr(ctx, getReq, "guildId", !peer.guildId.empty() ? peer.guildId : peer.peerUid);
                }
                setPropStr(ctx, getReq, "elementId", elementId);
                setPropInt(ctx, getReq, "downloadType", downloadType > 0 ? downloadType : 1);
                setPropInt(ctx, getReq, "thumbSize", thumbSize >= 0 ? thumbSize : 0);
                setPropStr(ctx, getReq, "filePath", savePath);
                setPropStr(ctx, getReq, "fileModelId", "0");
                setPropInt(ctx, getReq, "downSourceType", 1);
                setPropInt(ctx, getReq, "triggerType", 0);

                v8::Local<v8::Value> args[1] = {getReq};
                if (auto res = callMethod(ctx, msgSvc, "downloadRichMedia", args); !res) {
                    NtEventRouter::instance().cancelRichMediaDownload(msgId, elementId, res.error());
                    p.reject(res.error());
                    return;
                }
                std::move(waitFut).then([msgId, elementId, savePath, p](Expected<std::string> done) mutable {
                    if (!done) {
                        p.reject(done.error());
                        return;
                    }
                    std::string finalPath = *done;
                    if (std::error_code ec; finalPath.empty() || !std::filesystem::exists(utf8ToPath(finalPath), ec)) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "downloadRichMedia completed without an existing file on disk"));
                        return;
                    }
                    if (!savePath.empty() && finalPath != savePath) {
                        if (!copyFileUtf8(finalPath, savePath)) {
                            p.reject(makeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "failed copying downloaded media to savePath"));
                            return;
                        }
                        finalPath = savePath;
                    }
                    NtStore::instance().updateMediaElementPath(msgId, elementId, finalPath);
                    p.resolve(std::move(finalPath));
                });
            });
    co_return dlPath;
}

auto NtEngineServiceBackend::downloadMediaByToken(std::string token, std::string savePath)
        -> Async::Future<Nt::MediaResourceInfo> {
    return downloadMediaByTokenImpl(*this, std::move(token), std::move(savePath), 0);
}

auto NtEngineServiceBackend::uploadFileWithoutMsg(Nt::Peer peer, std::string filePath, const std::int32_t bizType)
        -> Async::Future<Nt::MediaResourceInfo> {
    auto resolved = resolveMediaResource(filePath, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const auto   transferId = nextUploadTransferId();
    const bool   isGroup    = peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group);
    std::int32_t actualBiz  = bizType;
    if (actualBiz <= 0) {
        if (inspectImageFile(resolved->localPath).valid) {
            actualBiz = isGroup ? 6 : 5; // RMFileBizType::GroupPic / C2CPic
        } else if (inspectVideoFile(resolved->localPath).valid) {
            actualBiz = isGroup ? 9 : 8; // RMFileBizType::GroupVideo / C2CVideo
        } else if (inspectAudioFile(resolved->localPath).valid) {
            actualBiz = isGroup ? 11 : 10; // RMFileBizType::GroupPtt / C2CPtt
        } else {
            actualBiz = isGroup ? 3 : 2; // RMFileBizType::GroupFile / C2CFile
        }
    }
    const std::string localPath = pathToUtf8(resolved->localPath);
    const std::string peerUid   = peer.peerUid;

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
                auto       doneFut = NtEventRouter::instance().awaitRichMediaUpload(iso, ctx, localPath, 30000);
                const auto params  = v8::Object::New(iso);
                setProp(ctx, params, "transferId", v8::Integer::NewFromUnsigned(iso, transferId));
                setPropInt(ctx, params, "bizType", actualBiz);
                setPropStr(ctx, params, "filePath", localPath);
                setPropStr(ctx, params, "peerUid", peerUid);
                setPropBool(ctx, params, "useNTV2", true);
                v8::Local<v8::Value> args[1] = {params};
                if (auto res = callMethod(ctx, rmSvc, "uploadRMFileWithoutMsg", args); !res) {
                    NtEventRouter::instance().cancelRichMediaUpload(localPath, res.error());
                    p.reject(res.error());
                    return;
                }
                p.resolve(std::move(doneFut));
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
    co_return co_await callKernel<std::string>(
            "RichMediaService",
            "getVideoPlayUrlV2",
            [peer = std::move(peer), msgId = std::move(msgId), elementId = std::move(elementId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto exParams = v8::Object::New(iso);
                setPropInt(ctx, exParams, "downSourceType", 0);
                setPropInt(ctx, exParams, "triggerType", 0);
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(v8Str(iso, msgId));
                args.emplace_back(v8Str(iso, elementId));
                args.emplace_back(v8::Integer::New(iso, 0));
                args.emplace_back(exParams);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c2,
               const v8::Local<v8::Value>   uv) -> Expected<std::string> {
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
                                if (auto url = toUtf8(iso, getProp(c2, u0.As<v8::Object>(), "url")); !url.empty()) {
                                    return url;
                                }
                            }
                        }
                    }
                }
                return unexpected(
                        makeError(ErrorCategory::General, CommonErrorCode::NotFound, "video play URL unavailable"));
            });
}

auto NtEngineServiceBackend::downloadGroupFile(const std::int64_t groupId,
                                               std::string        fileId,
                                               const std::int32_t busId,
                                               std::string        savePath) -> Async::Future<Nt::MediaResourceInfo> {
    if (groupId <= 0 || fileId.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId or fileId"));
    }

    if (const auto indexed = NtStore::instance().lookupMediaElement(fileId, 3);
        indexed && !indexed->msgId.empty() && !indexed->elementId.empty()) {
        if (auto byMsg = co_await downloadMediaByTokenImpl(*this, fileId, savePath, 3); byMsg && !byMsg->path.empty()) {
            co_return std::move(*byMsg);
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
        if (std::error_code ec; !meta.localPath.empty() && std::filesystem::exists(utf8ToPath(meta.localPath), ec)) {
            Nt::MediaResourceInfo existing{};
            existing.fileId   = fileId;
            existing.path     = meta.localPath;
            existing.fileName = fileName;
            existing.size     = fileSize;
            existing.md5      = md5;
            if (!savePath.empty() && existing.path != savePath) {
                if (!copyFileUtf8(existing.path, savePath)) {
                    co_return unexpected(makeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "failed copying group file to savePath"));
                }
                existing.path = savePath;
            }
            populateLocalMediaSummary(existing);
            co_return existing;
        }
    }

    const auto            safeName   = sanitizeFileName(fileName, md5StringHex(fileId) + ".bin");
    std::filesystem::path targetPath = savePath.empty() ? Host::dataDirectory() / "downloads" / "group_files" /
                                                                  std::to_string(groupId) / utf8ToPath(safeName)
                                                        : utf8ToPath(savePath);
    std::error_code       ec;
    std::filesystem::create_directories(targetPath.parent_path(), ec);
    const std::string targetPathStr = pathToUtf8(targetPath);

    std::string downloadedPath;
    if (const auto modelId = NtStore::instance().getGroupFileModelId(groupId, fileId);
        !modelId.empty() && modelId != "0") {
        auto dlByModel = co_await NtSessionBridge::instance().runAsync<std::string>(
                [groupId, modelId, targetPathStr](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                    const auto rmSvc = resolveKernelService(iso, ctx, "RichMediaService");
                    if (rmSvc.IsEmpty()) {
                        p.reject(makeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                        return;
                    }
                    auto waitFut = NtEventRouter::instance().awaitRichMediaDownload(iso, ctx, "model", modelId, 60000);
                    const std::array     models  = {modelId};
                    v8::Local<v8::Value> args[3] = {
                            makeV8Peer(iso, ctx, Nt::Peer::groupPeer(std::to_string(groupId))),
                            makeV8StringArray(iso, ctx, models),
                            v8Str(iso, targetPathStr),
                    };
                    auto callRes = callMethod(ctx, rmSvc, "downloadFileForModelId", args);
                    if (!callRes) {
                        NtEventRouter::instance().cancelRichMediaDownload("model", modelId, callRes.error());
                        p.reject(callRes.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *callRes,
                            [iso, modelId](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                                if (auto ok = checkNtCallResult(iso, c, v, "downloadFileForModelId"); !ok) {
                                    NtEventRouter::instance().cancelRichMediaDownload("model", modelId, ok.error());
                                }
                            },
                            [modelId](const std::string& err) {
                                NtEventRouter::instance().cancelRichMediaDownload(
                                        "model",
                                        modelId,
                                        makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                    std::move(waitFut).then([targetPathStr, p](Expected<std::string> done) mutable {
                        if (!done) {
                            p.reject(done.error());
                            return;
                        }
                        std::string     finalPath = *done;
                        if (std::error_code fsEc;
                            finalPath.empty() || !std::filesystem::exists(utf8ToPath(finalPath), fsEc)) {
                            p.reject(makeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "group file download completed without an existing file on disk"));
                            return;
                        }
                        if (!targetPathStr.empty() && finalPath != targetPathStr) {
                            if (copyFileUtf8(finalPath, targetPathStr)) {
                                finalPath = targetPathStr;
                            }
                        }
                        p.resolve(std::move(finalPath));
                    });
                });
        if (dlByModel) {
            downloadedPath = std::move(*dlByModel);
        }
    }

    if (downloadedPath.empty()) {
        auto urlRes = co_await getGroupFileUrl(groupId, fileId, actualBus);
        if (!urlRes) {
            co_return unexpected(urlRes.error());
        }
        auto httpDl = co_await downloadUrl(*urlRes, targetPathStr);
        if (!httpDl) {
            co_return unexpected(httpDl.error());
        }
        downloadedPath = std::move(*httpDl);
    }

    Nt::MediaResourceInfo info{};
    info.fileId   = std::move(fileId);
    info.path     = std::move(downloadedPath);
    info.fileName = !fileName.empty() ? fileName : safeName;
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

    std::string  modelId = "0";
    std::string  fileHash;
    std::int64_t actualSz = fileSize;
    std::string  cachedUid;
    if (const auto indexed = NtStore::instance().lookupMediaElement(fileUuid, 3)) {
        if (!indexed->sourcePath.empty() || (!indexed->msgId.empty() && !indexed->elementId.empty())) {
            if (auto byMsg = co_await downloadMediaByTokenImpl(*this, fileUuid, savePath, 3);
                byMsg && !byMsg->path.empty()) {
                co_return std::move(*byMsg);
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
            auto uidRes = co_await resolveUid(userUin);
            if (!uidRes || uidRes->empty()) {
                co_return unexpected(makeError(
                        ErrorCategory::General, CommonErrorCode::NotFound, "private file peer uid not found"));
            }
            targetUid = std::move(*uidRes);
        }
    } else {
        targetUid = !cachedUid.empty() ? cachedUid : self.uid;
    }
    if (targetUid.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidState, "private file peer uid unavailable"));
    }

    const auto            safeName = sanitizeFileName(fileName, md5StringHex(fileUuid) + ".bin");
    std::filesystem::path targetPath =
            savePath.empty() ? Host::dataDirectory() / "downloads" / "c2c_files" / utf8ToPath(safeName)
                             : utf8ToPath(savePath);
    std::error_code ec;
    std::filesystem::create_directories(targetPath.parent_path(), ec);
    const std::string targetPathStr = pathToUtf8(targetPath);

    auto dlPath = co_await NtSessionBridge::instance().runAsync<std::string>(
            [targetUid, fileUuid, safeName, actualSz, modelId, targetPathStr](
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
                setPropStr(ctx, param, "fileSize", std::to_string(actualSz));
                setPropStr(ctx, param, "fileModelId", modelId);
                const auto paramArr = v8::Array::New(iso, 1);
                (void) paramArr->Set(ctx, 0, param);

                v8::Local<v8::Value> args[3] = {
                        makeV8Peer(iso, ctx, Nt::Peer::privatePeer(targetUid)),
                        v8Str(iso, targetPathStr),
                        paramArr,
                };
                if (auto res = callMethod(ctx, rmSvc, "downloadFileForFileUuid", args); !res) {
                    NtEventRouter::instance().cancelRichMediaDownload("file", fileUuid, res.error());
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
                        finalPath.empty() || !std::filesystem::exists(utf8ToPath(finalPath), fsEc)) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "private file download completed without an existing file on disk"));
                        return;
                    }
                    if (!targetPathStr.empty() && finalPath != targetPathStr) {
                        if (copyFileUtf8(finalPath, targetPathStr)) {
                            finalPath = targetPathStr;
                        }
                    }
                    p.resolve(std::move(finalPath));
                });
            });

    std::string finalPath;
    if (dlPath) {
        finalPath = std::move(*dlPath);
    } else if (auto urlRes = co_await getPrivateFileUrl(userUin, fileUuid, fileHash); urlRes) {
        if (auto httpDl = co_await downloadUrl(*urlRes, targetPathStr); httpDl) {
            finalPath = std::move(*httpDl);
        } else {
            co_return unexpected(httpDl.error());
        }
    } else {
        co_return unexpected(dlPath.error());
    }

    Nt::MediaResourceInfo info{};
    info.fileId   = std::move(fileUuid);
    info.path     = std::move(finalPath);
    info.fileName = safeName;
    info.size     = actualSz;
    populateLocalMediaSummary(info);
    co_return info;
}

auto NtEngineServiceBackend::renameGroupFile(const std::int64_t groupId,
                                             std::string        fileId,
                                             std::string        parentFolderId,
                                             std::string        newFileName,
                                             const std::int32_t busId) -> Async::Future<void> {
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
    if (auto r = co_await callKernelVoid(
                "RichMediaService",
                "renameGroupFile",
                [groupId,
                 fileId       = std::move(fileId),
                 actualParent = std::move(actualParent),
                 newFileName  = std::move(newFileName),
                 actualBus](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8::Integer::New(iso, actualBus > 0 ? actualBus : 102));
                    args.emplace_back(v8Str(iso, fileId));
                    args.emplace_back(v8Str(iso, actualParent.empty() ? "/" : actualParent));
                    args.emplace_back(v8Str(iso, newFileName));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
    co_return;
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
    if (groupId <= 0 || fileId.empty()) {
        co_return std::nullopt;
    }
    if (auto oidbRes = co_await PacketFallback::queryGroupFileInfo0x6d8_0(groupId, fileId); oidbRes && *oidbRes) {
        co_return std::move(*oidbRes);
    }
    auto rootRes = co_await getGroupFiles(groupId, "/");
    if (!rootRes) {
        co_return unexpected(rootRes.error());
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
        if (auto subRes = co_await getGroupFiles(groupId, folder.folderId); subRes) {
            for (auto& f: subRes->files) {
                if (f.fileId == fileId) {
                    co_return std::move(f);
                }
            }
        }
    }
    co_return std::nullopt;
}

auto NtEngineServiceBackend::searchGroupFiles(std::vector<std::int64_t> groupIds,
                                              std::string               keyword,
                                              const std::int32_t        count)
        -> Async::Future<std::vector<Nt::GroupFileInfo>> {
    if (keyword.empty()) {
        co_return std::vector<Nt::GroupFileInfo>{};
    }
    std::vector<std::string> groupStrs;
    std::vector<std::string> groupNames;
    if (groupIds.empty()) {
        if (auto allGroups = co_await getGroupList(false); allGroups) {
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
        co_return std::vector<Nt::GroupFileInfo>{};
    }

    const std::int32_t effectiveCount = count > 0 ? count : 20;
    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::vector<Nt::GroupFileInfo>>>(
            [groupStrs  = std::move(groupStrs),
             groupNames = std::move(groupNames),
             keyword    = std::move(keyword),
             effectiveCount](v8::Isolate*                                                         iso,
                             const v8::Local<v8::Context>                                         ctx,
                             const Async::Promise<Async::Future<std::vector<Nt::GroupFileInfo>>>& p) {
                const auto rmSvc = resolveKernelService(iso, ctx, "RichMediaService");
                if (rmSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                    return;
                }
                const std::array keywords = {keyword};
                const auto       params   = v8::Object::New(iso);
                setProp(ctx, params, "groupIds", makeV8StringArray(iso, ctx, groupStrs));
                setProp(ctx, params, "groupNames", makeV8StringArray(iso, ctx, groupNames));
                setPropInt(ctx, params, "fileType", 1000);
                setPropStr(ctx, params, "context", "");
                setPropInt(ctx, params, "count", effectiveCount);
                setPropInt(ctx, params, "sortType", 0);

                v8::Local<v8::Value> args[2] = {makeV8StringArray(iso, ctx, keywords), params};
                auto                 res     = callMethod(ctx, rmSvc, "searchGroupFile", args);
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                if ((*res)->IsNumber() || (*res)->IsBigInt()) {
                    const auto reqId = toInt32(ctx, *res, -1);
                    if (reqId < 0) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "searchGroupFile returned invalid searchId"));
                        return;
                    }
                    p.resolve(NtEventRouter::instance().awaitGroupFileSearch(iso, ctx, reqId, 8000));
                    return;
                }
                auto fallbackWait = NtEventRouter::instance().awaitGroupFileSearch(iso, ctx, -1, 8000);
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, p, fallbackWait = std::move(fallbackWait)](const v8::Local<v8::Context> c,
                                                                         const v8::Local<v8::Value>   v) mutable {
                            if (v->IsNumber() || v->IsBigInt()) {
                                const auto reqId = toInt32(c, v, -1);
                                p.resolve(reqId >= 0
                                                  ? NtEventRouter::instance().awaitGroupFileSearch(iso, c, reqId, 8000)
                                                  : std::move(fallbackWait));
                                return;
                            }
                            if (auto ok = checkNtCallResult(iso, c, v, "searchGroupFile"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(fallbackWait));
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!waitFut) {
        co_return unexpected(waitFut.error());
    }
    auto matches = co_await std::move(*waitFut);
    if (!matches) {
        co_return unexpected(matches.error());
    }
    if (count > 0 && matches->size() > static_cast<std::size_t>(count)) {
        matches->resize(static_cast<std::size_t>(count));
    }
    co_return std::move(*matches);
}

auto NtEngineServiceBackend::moveGroupFile(const std::int64_t groupId,
                                           std::string        fileId,
                                           std::string        srcFolderId,
                                           std::string        dstFolderId,
                                           const std::int32_t busId) -> Async::Future<void> {
    std::int32_t actualBus = busId;
    std::string  actualSrc = std::move(srcFolderId);
    if (actualSrc.empty() || actualBus <= 0) {
        if (auto meta = co_await getGroupFileInfo(groupId, fileId); meta && *meta) {
            if (actualSrc.empty() && !(*meta)->parentFolderId.empty()) {
                actualSrc = (*meta)->parentFolderId;
            }
            if (actualBus <= 0 && (*meta)->busId > 0) {
                actualBus = (*meta)->busId;
            }
        }
    }
    if (auto r = co_await callKernelVoid(
                "RichMediaService",
                "moveGroupFile",
                [groupId,
                 fileId    = std::move(fileId),
                 actualSrc = std::move(actualSrc),
                 dst       = std::move(dstFolderId),
                 actualBus](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto busArr = v8::Array::New(iso, 1);
                    (void) busArr->Set(ctx, 0, v8::Integer::New(iso, actualBus > 0 ? actualBus : 102));
                    const std::array files = {fileId};
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(busArr);
                    args.emplace_back(makeV8StringArray(iso, ctx, files));
                    args.emplace_back(v8Str(iso, actualSrc.empty() ? "/" : actualSrc));
                    args.emplace_back(v8Str(iso, dst.empty() ? "/" : dst));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::cancelTransferTask(Nt::Peer peer, std::vector<std::string> fileModelIds)
        -> Async::Future<void> {
    return callKernelVoid(
            "RichMediaService",
            "cancelTransferTask",
            [peer = std::move(peer), fileModelIds = std::move(fileModelIds)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto statusTypes = v8::Array::New(iso, 2);
                (void) statusTypes->Set(ctx, 0, v8::Integer::New(iso, 1));
                (void) statusTypes->Set(ctx, 1, v8::Integer::New(iso, 2));
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(makeV8StringArray(iso, ctx, fileModelIds));
                args.emplace_back(statusTypes);
            });
}

auto NtEngineServiceBackend::translateImage(std::string imageFile, std::string targetLang)
        -> Async::Future<std::string> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const std::string localPath = pathToUtf8(resolved->localPath);
    co_return co_await callKernel<std::string>(
            "RichMediaService",
            "imageTranslate",
            [localPath, targetLang = std::move(targetLang)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, localPath));
                args.emplace_back(v8Str(iso, targetLang.empty() ? "zh" : targetLang));
                args.emplace_back(v8::Integer::New(iso, 300));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (v->IsObject()) {
                    if (const auto rsp = getProp(c, v.As<v8::Object>(), "rsp"); rsp->IsObject()) {
                        return v8ToJson(iso, c, rsp).dump();
                    }
                }
                return v8ToJson(iso, c, v).dump();
            });
}

auto NtEngineServiceBackend::getRichMediaTempDir(const std::string kind) -> Async::Future<std::string> {
    std::string  method      = "getRichMeidaTmpPath";
    std::int32_t elementType = 3;
    if (kind == "pic" || kind == "image") {
        method      = "getPicTmpPath";
        elementType = 2;
    } else if (kind == "video") {
        method      = "getVideoTmpPath";
        elementType = 5;
    } else if (kind == "ptt" || kind == "record" || kind == "audio") {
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
        const auto rmSvc = resolveKernelService(iso, ctx, "RichMediaService");
        if (rmSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
            return;
        }
        if (const auto res = callMethod(ctx, rmSvc, method); res && !res->IsEmpty()) {
            if ((*res)->IsArray() && res->As<v8::Array>()->Length() > 0) {
                v8::Local<v8::Value> first;
                if (res->As<v8::Array>()->Get(ctx, 0).ToLocal(&first) && first->IsString()) {
                    if (auto dir = toUtf8(iso, first); !dir.empty()) {
                        p.resolve(std::move(dir));
                        return;
                    }
                }
            } else if ((*res)->IsString()) {
                if (auto dir = toUtf8(iso, *res); !dir.empty()) {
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
        if (const auto dirRes = callMethod(ctx, rmSvc, "getRichMediaFileDir", dirArgs);
            dirRes && !dirRes->IsEmpty() && (*dirRes)->IsString()) {
            if (auto dir = toUtf8(iso, *dirRes); !dir.empty()) {
                p.resolve(std::move(dir));
                return;
            }
        }
        p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "RichMedia temp dir unavailable"));
    });
}

} // namespace CloverNT::Core::NtEngine
