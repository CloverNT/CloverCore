#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace FileMediaDetail;

auto NtEngineServiceBackend::uploadGroupFile(const std::int64_t groupId,
                                             std::string        file,
                                             std::string        name,
                                             std::string        parentFolderId) -> Async::Future<Nt::FileUploadResult> {
    if (groupId <= 0) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId"));
    }
    auto resolved = resolveMediaResource(file, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    const std::string  finalName    = name.empty() ? resolved->fileName : std::move(name);
    const std::string  md5          = resolved->md5Hex;
    const auto         size         = resolved->fileSize;
    Nt::MessageSegment fileSeg      = Nt::toSegment(Nt::FileSeg{
            .file = pathToUtf8(resolved->localPath),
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
    for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(sent->msgId)) {
        if (el.elementType == 3 && !el.fileUuid.empty()) {
            fileId = el.fileUuid;
            break;
        }
    }
    if (fileId.empty()) {
        if (auto msgRec = co_await getMessage(peer, sent->msgId); msgRec && *msgRec) {
            for (const auto& s: (*msgRec)->segments) {
                if (s.type == "file" && s.id && !s.id->empty()) {
                    fileId = *s.id;
                    break;
                }
            }
        }
    }
    if (fileId.empty()) {
        if (auto listing = co_await getGroupFiles(groupId, targetFolder); listing) {
            auto eqIgnoreCase = [](const std::string_view a, const std::string_view b) noexcept {
                if (a.size() != b.size()) {
                    return false;
                }
                for (std::size_t i = 0; i < a.size(); ++i) {
                    const char ca = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
                    const char cb = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
                    if (ca != cb) {
                        return false;
                    }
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
            .file = pathToUtf8(resolved->localPath),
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
    for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(sent->msgId)) {
        if (el.elementType == 3 && !el.fileUuid.empty()) {
            fileId = el.fileUuid;
            break;
        }
    }
    if (fileId.empty()) {
        if (auto msgRec = co_await getMessage(peer, sent->msgId); msgRec && *msgRec) {
            for (const auto& s: (*msgRec)->segments) {
                if (s.type == "file" && s.id && !s.id->empty()) {
                    fileId = *s.id;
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

auto NtEngineServiceBackend::getGroupFiles(const std::int64_t groupId, std::string folderId)
        -> Async::Future<Nt::GroupFileListResult> {
    if (groupId <= 0) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId"));
    }
    const std::string               normalizedFolder = folderId.empty() ? "/" : std::move(folderId);
    Nt::GroupFileListResult         combined{};
    std::unordered_set<std::string> seenFolders;
    std::unordered_set<std::string> seenFiles;
    std::int32_t                    startIndex = 0;

    for (int page = 0; page < 50; ++page) {
        auto batchFut = co_await NtSessionBridge::instance().runAsync<Async::Future<GroupFileBatchResult>>(
                [groupId, normalizedFolder, startIndex](v8::Isolate*                                               iso,
                                                        const v8::Local<v8::Context>                               ctx,
                                                        const Async::Promise<Async::Future<GroupFileBatchResult>>& p) {
                    const auto rmSvc = NtSessionBridge::instance().getService(iso, ctx, "getRichMediaService");
                    if (rmSvc.IsEmpty()) {
                        p.reject(makeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                        return;
                    }
                    const auto form = v8::Object::New(iso);
                    setPropInt(ctx, form, "sortType", 1);
                    setPropInt(ctx, form, "fileCount", 200);
                    setPropInt(ctx, form, "startIndex", startIndex);
                    setPropInt(ctx, form, "sortOrder", 2);
                    setPropInt(ctx, form, "showOnlinedocFolder", 0);
                    setPropStr(ctx, form, "folderId", normalizedFolder);
                    v8::Local<v8::Value> args[2] = {v8Str(iso, std::to_string(groupId)), form};
                    const auto           res     = callMethod(ctx, rmSvc, "getGroupFileList", args);
                    if (!res) {
                        p.reject(res.error());
                        return;
                    }
                    const auto reqId = toInt32(ctx, *res, -1);
                    if (reqId < 0) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "getGroupFileList returned invalid reqId"));
                        return;
                    }
                    p.resolve(NtEventRouter::instance().awaitGroupFileList(iso, ctx, reqId, 8000));
                });
        if (!batchFut) {
            co_return unexpected(batchFut.error());
        }
        auto batch = co_await std::move(*batchFut);
        if (!batch) {
            co_return unexpected(batch.error());
        }
        for (const auto& [fId, mId]: batch->fileModelIds) {
            NtStore::instance().recordGroupFileModelId(groupId, fId, mId);
        }
        for (auto& folder: batch->items.folders) {
            if (folder.folderId.empty() || seenFolders.insert(folder.folderId).second) {
                combined.folders.push_back(std::move(folder));
            }
        }
        for (auto& file: batch->items.files) {
            if (file.fileId.empty() || seenFiles.insert(file.fileId).second) {
                combined.files.push_back(std::move(file));
            }
        }
        if (batch->isEnd || batch->nextIndex <= startIndex) {
            break;
        }
        startIndex = batch->nextIndex;
    }

    co_return combined;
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
                    if (const auto subVal = getProp(c, v.As<v8::Object>(), "groupSpaceResult"); subVal->IsObject()) {
                        const auto target = subVal.As<v8::Object>();
                        info.totalSpace   = toInt64(c, getProp(c, target, "totalSpace"));
                        info.usedSpace    = toInt64(c, getProp(c, target, "usedSpace"));
                    }
                }
                return info;
            });
}

auto NtEngineServiceBackend::createGroupFolder(const std::int64_t groupId,
                                               std::string        folderName,
                                               const std::string  parentFolderId) -> Async::Future<std::string> {
    if (!parentFolderId.empty() && parentFolderId != "/") {
        return Async::Future<std::string>::rejected(
                makeError(ErrorCategory::General,
                          CommonErrorCode::InvalidArgument,
                          "QQNT group folders only support root parentFolderId '/'"));
    }
    return callKernel<std::string>(
            "RichMediaService",
            "createGroupFolder",
            [groupId, folderName = std::move(folderName)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8Str(iso, folderName));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c,
               const v8::Local<v8::Value>   v) -> Expected<std::string> {
                if (v->IsObject()) {
                    if (const auto rw = getProp(c, v.As<v8::Object>(), "resultWithGroupItem"); rw->IsObject()) {
                        if (const auto item = getProp(c, rw.As<v8::Object>(), "groupItem"); item->IsObject()) {
                            if (const auto fi = getProp(c, item.As<v8::Object>(), "folderInfo"); fi->IsObject()) {
                                if (auto id = toUtf8(iso, getProp(c, fi.As<v8::Object>(), "folderId")); !id.empty()) {
                                    return id;
                                }
                            }
                        }
                    }
                }
                return unexpected(makeError(ErrorCategory::General,
                                            CommonErrorCode::OperationFailed,
                                            "createGroupFolder returned empty id"));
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

auto NtEngineServiceBackend::getGroupFileUrl(const std::int64_t groupId, std::string fileId, const std::int32_t busId)
        -> Async::Future<std::string> {
    if (groupId <= 0 || fileId.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId or fileId"));
    }
    std::int32_t actualBus = busId;
    if (actualBus <= 0) {
        if (const auto meta = co_await getGroupFileInfo(groupId, fileId); meta && *meta && (*meta)->busId > 0) {
            actualBus = (*meta)->busId;
        } else {
            actualBus = 102;
        }
    }
    co_return co_await PacketFallback::queryGroupFileDownloadUrl0x6d6_2(groupId, std::move(fileId), actualBus);
}

auto NtEngineServiceBackend::getPrivateFileUrl(const std::int64_t userUin, std::string fileUuid, std::string fileHash)
        -> Async::Future<std::string> {
    if (fileUuid.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty private fileUuid"));
    }
    if (fileHash.empty()) {
        if (const auto indexed = NtStore::instance().lookupMediaElement(fileUuid, 3)) {
            fileHash = !indexed->extraKey.empty() ? indexed->extraKey : indexed->md5;
        }
    }
    const auto  self        = NtStore::instance().getSelfAccount();
    std::string receiverUid = self.uid;
    if (receiverUid.empty() && userUin > 0) {
        if (auto uidRes = co_await resolveUid(userUin); uidRes && !uidRes->empty()) {
            receiverUid = std::move(*uidRes);
        }
    }
    co_return co_await PacketFallback::queryPrivateFileDownloadUrl0xe37_1200(
            std::move(receiverUid), std::move(fileUuid), std::move(fileHash));
}

auto NtEngineServiceBackend::getImageInfo(std::string fileIdOrMd5) -> Async::Future<Nt::MediaResourceInfo> {
    return downloadMediaByTokenImpl(*this, std::move(fileIdOrMd5), "", 2);
}

auto NtEngineServiceBackend::getImageUrl(std::string fileIdOrMd5, const bool isGroup) -> Async::Future<std::string> {
    if (fileIdOrMd5.empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty image token"));
    }
    if (fileIdOrMd5.starts_with("http://") || fileIdOrMd5.starts_with("https://") ||
        fileIdOrMd5.starts_with("file://")) {
        co_return fileIdOrMd5;
    }

    auto attachRkeyIfNeeded = [&](std::string rawUrl, const bool useGroupRkey) -> Async::Future<std::string> {
        if (rawUrl.empty()) {
            co_return std::string{};
        }
        if (rawUrl.starts_with('/')) {
            rawUrl = "https://multimedia.nt.qq.com.cn" + rawUrl;
        }
        if (rawUrl.find("multimedia.nt.qq.com.cn") != std::string::npos && rawUrl.find("rkey=") == std::string::npos) {
            if (auto rkey = co_await PacketFallback::queryNtv2Rkey0x9067_202(useGroupRkey); rkey && !rkey->empty()) {
                if (rkey->starts_with('&') || rkey->starts_with('?')) {
                    const char sep = (rawUrl.find('?') == std::string::npos) ? '?' : '&';
                    rawUrl.push_back(sep);
                    rawUrl.append(rkey->substr(1));
                } else {
                    const char sep = (rawUrl.find('?') == std::string::npos) ? '?' : '&';
                    rawUrl += std::format("{}rkey={}", sep, *rkey);
                }
            }
        }
        co_return rawUrl;
    };

    if (const auto indexed = NtStore::instance().lookupMediaElement(fileIdOrMd5, 2);
        indexed && !indexed->originUrl.empty()) {
        const bool useGroupRkey = (indexed->chatType == 2) || (indexed->chatType == 0 && isGroup);
        if (auto resolvedUrl = co_await attachRkeyIfNeeded(indexed->originUrl, useGroupRkey);
            resolvedUrl && !resolvedUrl->empty()) {
            co_return std::move(*resolvedUrl);
        }
    }

    auto info = co_await downloadMediaByTokenImpl(*this, std::move(fileIdOrMd5), "", 2);
    if (!info) {
        co_return unexpected(info.error());
    }
    if (!info->url.empty() &&
        (info->url.starts_with("http://") || info->url.starts_with("https://") || info->url.starts_with('/'))) {
        if (auto resolvedUrl = co_await attachRkeyIfNeeded(info->url, isGroup); resolvedUrl && !resolvedUrl->empty()) {
            co_return std::move(*resolvedUrl);
        }
    }
    co_return !info->url.empty() ? std::move(info->url) : makeFileUri(utf8ToPath(info->path));
}

auto NtEngineServiceBackend::getRecordInfo(std::string fileId, std::string outFormat)
        -> Async::Future<Nt::MediaResourceInfo> {
    (void) outFormat;
    auto info = co_await downloadMediaByTokenImpl(*this, std::move(fileId), "", 4);
    if (!info) {
        co_return unexpected(info.error());
    }
    if (info->duration <= 0 && !info->path.empty()) {
        if (const auto audio = inspectAudioFile(utf8ToPath(info->path)); audio.valid && audio.durationSeconds > 0) {
            info->duration = audio.durationSeconds;
        }
    }
    co_return std::move(*info);
}

auto NtEngineServiceBackend::getVideoUrl(Nt::Peer peer, std::string msgId) -> Async::Future<std::string> {
    if (msgId.empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty msgId"));
    }
    std::string elemId;
    for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(msgId)) {
        if (el.elementType == 5 && !el.elementId.empty()) {
            elemId = el.elementId;
            break;
        }
    }
    if (elemId.empty()) {
        (void) co_await getMessage(peer, msgId);
        for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(msgId)) {
            if (el.elementType == 5 && !el.elementId.empty()) {
                elemId = el.elementId;
                break;
            }
        }
    }
    if (elemId.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::NotFound, "video element not found in message"));
    }
    co_return co_await getVideoPlayUrl(std::move(peer), std::move(msgId), std::move(elemId));
}

auto NtEngineServiceBackend::downloadUrl(std::string url, std::string destPath) -> Async::Future<std::string> {
    if (url.empty()) {
        return Async::Future<std::string>::rejected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty download url"));
    }
    Async::Promise<std::string> promise;
    auto                        future = promise.getFuture();
    auto                        task   = [promise, url = std::move(url), destPath = std::move(destPath)]() mutable {
        const auto fallbackName = extractUrlFileName(url, md5StringHex(url) + ".bin");
        const auto target       = destPath.empty() ? (Host::dataDirectory() / "downloads" / utf8ToPath(fallbackName))
                                                   : utf8ToPath(destPath);
        if (auto res = downloadHttpToFile(url, target); !res) {
            promise.reject(res.error());
        } else {
            promise.resolve(pathToUtf8(*res));
        }
    };
    if (const auto br = Modules::Manager::getInstance().getModule<Modules::BridgeRuntime>();
        br && br->postToWorkerPool(task)) {
        return future;
    }
    task();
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

} // namespace CloverNT::Core::NtEngine
