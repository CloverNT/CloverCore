#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Services/FileMediaInternal.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::FileMediaDetail;

namespace {

    [[nodiscard]] auto GetGroupFilesImpl(const std::int64_t groupId, std::string folderId)
            -> Async::Future<GroupFileListResult> {
        if (groupId <= 0) {
            co_return Unexpected(
                    MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId"));
        }
        const std::string               normalizedFolder = folderId.empty() ? "/" : std::move(folderId);
        GroupFileListResult             combined{};
        std::unordered_set<std::string> seenFolders;
        std::unordered_set<std::string> seenFiles;
        std::int32_t                    startIndex = 0;

        for (int page = 0; page < 50; ++page) {
            auto batchFut = co_await NtSessionBridge::instance().runAsync<Async::Future<GroupFileBatchResult>>(
                    [groupId, normalizedFolder, startIndex](
                            v8::Isolate*                                               iso,
                            const v8::Local<v8::Context>                               ctx,
                            const Async::Promise<Async::Future<GroupFileBatchResult>>& p) {
                        const auto rmSvc = NtSessionBridge::instance().getService(iso, ctx, "getRichMediaService");
                        if (rmSvc.IsEmpty()) {
                            p.reject(MakeError(ErrorCategory::Plugin,
                                               CommonErrorCode::InvalidState,
                                               "RichMediaService unavailable"));
                            return;
                        }
                        const auto form = v8::Object::New(iso);
                        SetPropertyInt(ctx, form, "sortType", 1);
                        SetPropertyInt(ctx, form, "fileCount", 200);
                        SetPropertyInt(ctx, form, "startIndex", startIndex);
                        SetPropertyInt(ctx, form, "sortOrder", 2);
                        SetPropertyInt(ctx, form, "showOnlinedocFolder", 0);
                        SetPropertyStr(ctx, form, "folderId", normalizedFolder);
                        v8::Local<v8::Value> args[2] = {V8Str(iso, std::to_string(groupId)), form};
                        const auto           res     = CallMethod(ctx, rmSvc, "getGroupFileList", args);
                        if (!res) {
                            p.reject(res.error());
                            return;
                        }
                        const auto reqId = ToInt32(ctx, *res, -1);
                        if (reqId < 0) {
                            p.reject(MakeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "getGroupFileList returned invalid reqId"));
                            return;
                        }
                        p.resolve(NtEventRouter::instance().awaitGroupFileList(iso, ctx, reqId, 8000).future);
                    });
            if (!batchFut) {
                co_return Unexpected(batchFut.error());
            }
            auto batch = co_await std::move(*batchFut);
            if (!batch) {
                co_return Unexpected(batch.error());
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

} // namespace

auto FileService::uploadGroupFile(const std::int64_t groupId,
                                  std::string        file,
                                  std::string        name,
                                  std::string        parentFolderId) const -> Async::Future<FileUploadResult> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId"));
    }
    auto resolved = co_await ResolveMediaResourceAsync(std::move(file), "bin");
    if (!resolved) {
        co_return Unexpected(resolved.error());
    }
    const std::string finalName    = name.empty() ? resolved->fileName : std::move(name);
    const std::string md5          = resolved->md5Hex;
    const auto        size         = resolved->fileSize;
    const std::string targetFolder = (parentFolderId.empty() || parentFolderId == "/") ? "/" : parentFolderId;
    MessageSegment    fileSeg      = ToSegment(FileSeg{
            .file     = PathToUtf8(resolved->localPath),
            .name     = finalName,
            .md5      = md5,
            .size     = size,
            .folderId = targetFolder != "/" ? targetFolder : std::string{},
    });
    const auto        peer         = Peer::groupPeer(std::to_string(groupId));
    auto              sent         = co_await Client().message().sendMessage(
            peer, SendableMessage{std::vector<MessageSegment>{std::move(fileSeg)}});
    if (!sent) {
        co_return Unexpected(sent.error());
    }
    std::string fileId;
    for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(sent->msgId)) {
        if (el.elementType == 3 && !el.fileUuid.empty()) {
            fileId = el.fileUuid;
            break;
        }
    }
    if (fileId.empty()) {
        if (auto msgRec = co_await Client().message().getMessage(peer, sent->msgId); msgRec && *msgRec) {
            for (const auto& s: (*msgRec)->segments) {
                if (const auto* f = s.asIf<FileSeg>(); f != nullptr && !f->fileId.empty()) {
                    fileId = f->fileId;
                    break;
                }
            }
        }
    }
    if (fileId.empty()) {
        if (auto listing = co_await GetGroupFilesImpl(groupId, targetFolder); listing) {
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
    co_return FileUploadResult{
            .fileId   = std::move(fileId),
            .fileName = finalName,
            .fileSize = size,
            .md5      = md5,
    };
}

auto FileService::uploadPrivateFile(const std::int64_t userUin, std::string file, std::string name) const
        -> Async::Future<FileUploadResult> {
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::NotFound, "target user uid not found"));
    }
    auto resolved = co_await ResolveMediaResourceAsync(std::move(file), "bin");
    if (!resolved) {
        co_return Unexpected(resolved.error());
    }
    const std::string finalName = name.empty() ? resolved->fileName : std::move(name);
    const std::string md5       = resolved->md5Hex;
    const auto        size      = resolved->fileSize;
    MessageSegment    fileSeg   = ToSegment(FileSeg{
            .file = PathToUtf8(resolved->localPath),
            .name = finalName,
            .md5  = md5,
            .size = size,
    });
    const auto        peer      = Peer::privatePeer(*uid);
    auto sent = co_await Client().message().sendMessage(peer, SendableMessage{std::vector{std::move(fileSeg)}});
    if (!sent) {
        co_return Unexpected(sent.error());
    }
    std::string fileId;
    for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(sent->msgId)) {
        if (el.elementType == 3 && !el.fileUuid.empty()) {
            fileId = el.fileUuid;
            break;
        }
    }
    if (fileId.empty()) {
        if (auto msgRec = co_await Client().message().getMessage(peer, sent->msgId); msgRec && *msgRec) {
            for (const auto& s: (*msgRec)->segments) {
                if (const auto* f = s.asIf<FileSeg>(); f != nullptr && !f->fileId.empty()) {
                    fileId = f->fileId;
                    break;
                }
            }
        }
    }
    co_return FileUploadResult{
            .fileId   = std::move(fileId),
            .fileName = finalName,
            .fileSize = size,
            .md5      = md5,
    };
}

auto FileService::getGroupRootFiles(const std::int64_t groupId) const -> Async::Future<GroupFileListResult> {
    return GetGroupFilesImpl(groupId, "/");
}

auto FileService::getGroupFolderFiles(const std::int64_t groupId, std::string folderId) const
        -> Async::Future<GroupFileListResult> {
    return GetGroupFilesImpl(groupId, std::move(folderId));
}

auto FileService::getGroupFileSpace(const std::int64_t groupId) const -> Async::Future<GroupFileSpaceInfo> {
    return CallKernel<GroupFileSpaceInfo>(
            "RichMediaService",
            "getGroupSpace",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                GroupFileSpaceInfo info{};
                if (v->IsObject()) {
                    if (const auto subVal = GetProperty(c, v.As<v8::Object>(), "groupSpaceResult");
                        subVal->IsObject()) {
                        const auto target = subVal.As<v8::Object>();
                        info.totalSpace   = ToInt64(c, GetProperty(c, target, "totalSpace"));
                        info.usedSpace    = ToInt64(c, GetProperty(c, target, "usedSpace"));
                    }
                }
                return info;
            });
}

auto FileService::createGroupFolder(const std::int64_t groupId,
                                    std::string        folderName,
                                    const std::string  parentFolderId) const -> Async::Future<std::string> {
    if (!parentFolderId.empty() && parentFolderId != "/") {
        return Async::Future<std::string>::rejected(
                MakeError(ErrorCategory::General,
                          CommonErrorCode::InvalidArgument,
                          "QQNT group folders only support root parentFolderId '/'"));
    }
    return CallKernel<std::string>(
            "RichMediaService",
            "createGroupFolder",
            [groupId, folderName = std::move(folderName)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(V8Str(iso, folderName));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> c,
               const v8::Local<v8::Value>   v) -> Expected<std::string> {
                if (v->IsObject()) {
                    if (const auto rw = GetProperty(c, v.As<v8::Object>(), "resultWithGroupItem"); rw->IsObject()) {
                        if (const auto item = GetProperty(c, rw.As<v8::Object>(), "groupItem"); item->IsObject()) {
                            if (const auto fi = GetProperty(c, item.As<v8::Object>(), "folderInfo"); fi->IsObject()) {
                                if (auto id = ToUtf8(iso, GetProperty(c, fi.As<v8::Object>(), "folderId"));
                                    !id.empty()) {
                                    return id;
                                }
                            }
                        }
                    }
                }
                return Unexpected(MakeError(ErrorCategory::General,
                                            CommonErrorCode::OperationFailed,
                                            "createGroupFolder returned empty id"));
            });
}

auto FileService::deleteGroupFolder(const std::int64_t groupId, std::string folderId) const -> Async::Future<> {
    return CallKernelVoid("RichMediaService",
                          "deleteGroupFolder",
                          [groupId, folderId = std::move(folderId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                              args.emplace_back(V8Str(iso, folderId));
                          });
}

auto FileService::renameGroupFolder(const std::int64_t groupId, std::string folderId, std::string newName) const
        -> Async::Future<> {
    return CallKernelVoid("RichMediaService",
                          "renameGroupFolder",
                          [groupId, folderId = std::move(folderId), newName = std::move(newName)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                              args.emplace_back(V8Str(iso, folderId));
                              args.emplace_back(V8Str(iso, newName));
                          });
}

auto FileService::deleteGroupFile(const std::int64_t groupId, std::string fileId, const std::int32_t busId) const
        -> Async::Future<> {
    return CallKernelVoid("RichMediaService",
                          "deleteGroupFile",
                          [groupId, fileId = std::move(fileId), busId](v8::Isolate*                       iso,
                                                                       const v8::Local<v8::Context>       ctx,
                                                                       std::vector<v8::Local<v8::Value>>& args) {
                              const auto busArr = v8::Array::New(iso, 1);
                              (void) busArr->Set(ctx, 0, v8::Integer::New(iso, busId > 0 ? busId : 102));
                              const std::array files = {fileId};
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                              args.emplace_back(busArr);
                              args.emplace_back(MakeV8StringArray(iso, ctx, files));
                          });
}

auto FileService::renameGroupFile(const std::int64_t groupId,
                                  std::string        fileId,
                                  std::string        parentFolderId,
                                  std::string        newName,
                                  const std::int32_t busId) const -> Async::Future<> {
    return Client().richMedia().renameGroupFile(
            groupId, std::move(fileId), std::move(parentFolderId), std::move(newName), busId);
}

auto FileService::transGroupFile(const std::int64_t groupId, std::string fileId) const -> Async::Future<> {
    return Client().richMedia().transGroupFile(groupId, std::move(fileId));
}

auto FileService::moveGroupFile(const std::int64_t groupId,
                                std::string        fileId,
                                std::string        srcFolderId,
                                std::string        dstFolderId,
                                const std::int32_t busId) const -> Async::Future<> {
    std::int32_t actualBus = busId;
    std::string  actualSrc = std::move(srcFolderId);
    if (actualSrc.empty() || actualBus <= 0) {
        if (auto meta = co_await Client().richMedia().getGroupFileInfo(groupId, fileId); meta && *meta) {
            if (actualSrc.empty() && !(*meta)->parentFolderId.empty()) {
                actualSrc = (*meta)->parentFolderId;
            }
            if (actualBus <= 0 && (*meta)->busId > 0) {
                actualBus = (*meta)->busId;
            }
        }
    }
    if (auto r = co_await CallKernelVoid(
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
                    args.emplace_back(V8Str(iso, std::to_string(groupId)));
                    args.emplace_back(busArr);
                    args.emplace_back(MakeV8StringArray(iso, ctx, files));
                    args.emplace_back(V8Str(iso, actualSrc.empty() ? "/" : actualSrc));
                    args.emplace_back(V8Str(iso, dst.empty() ? "/" : dst));
                });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FileService::getGroupFileUrl(const std::int64_t groupId, std::string fileId, const std::int32_t busId) const
        -> Async::Future<std::string> {
    if (groupId <= 0 || fileId.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "invalid groupId or fileId"));
    }
    std::int32_t actualBus = busId;
    if (actualBus <= 0) {
        if (const auto meta = co_await Client().richMedia().getGroupFileInfo(groupId, fileId);
            meta && *meta && (*meta)->busId > 0) {
            actualBus = (*meta)->busId;
        } else {
            actualBus = 102;
        }
    }
    co_return co_await Protocol::QueryGroupFileDownloadUrl0x6d6_2(groupId, std::move(fileId), actualBus);
}

auto FileService::getPrivateFileUrl(const std::int64_t userUin, std::string fileUuid, std::string fileHash) const
        -> Async::Future<std::string> {
    if (fileUuid.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty private fileUuid"));
    }
    if (fileHash.empty()) {
        if (const auto indexed = NtStore::instance().lookupMediaElement(fileUuid, 3)) {
            fileHash = !indexed->extraKey.empty() ? indexed->extraKey : indexed->md5;
        }
    }
    const auto  self        = NtStore::instance().getSelfAccount();
    std::string receiverUid = self.uid;
    if (receiverUid.empty() && userUin > 0) {
        if (auto uidRes = co_await Client().user().resolveUid(userUin); uidRes && !uidRes->empty()) {
            receiverUid = std::move(*uidRes);
        }
    }
    co_return co_await Protocol::QueryPrivateFileDownloadUrl0xe37_1200(
            std::move(receiverUid), std::move(fileUuid), std::move(fileHash));
}

auto FileService::getImageInfo(std::string fileIdOrMd5) const -> Async::Future<MediaResourceInfo> {
    return DownloadMediaByTokenImpl(std::move(fileIdOrMd5), "", 2);
}

auto FileService::getImageUrl(std::string fileIdOrMd5, const bool isGroup) const -> Async::Future<std::string> {
    if (fileIdOrMd5.empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty image token"));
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
            if (auto rkey = co_await Protocol::QueryNtv2Rkey0x9067_202(useGroupRkey); rkey && !rkey->empty()) {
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

    auto info = co_await DownloadMediaByTokenImpl(std::move(fileIdOrMd5), "", 2);
    if (!info) {
        co_return Unexpected(info.error());
    }
    if (!info->url.empty() &&
        (info->url.starts_with("http://") || info->url.starts_with("https://") || info->url.starts_with('/'))) {
        if (auto resolvedUrl = co_await attachRkeyIfNeeded(info->url, isGroup); resolvedUrl && !resolvedUrl->empty()) {
            co_return std::move(*resolvedUrl);
        }
    }
    co_return !info->url.empty() ? std::move(info->url) : MakeFileUri(Utf8ToPath(info->path));
}

auto FileService::getRecordInfo(std::string fileId) const -> Async::Future<MediaResourceInfo> {
    auto info = co_await DownloadMediaByTokenImpl(std::move(fileId), "", 4);
    if (!info) {
        co_return Unexpected(info.error());
    }
    if (info->duration <= 0 && !info->path.empty()) {
        if (const auto audio = InspectAudioFile(Utf8ToPath(info->path)); audio.valid && audio.durationSeconds > 0) {
            info->duration = audio.durationSeconds;
        }
    }
    co_return std::move(*info);
}

auto FileService::getVideoUrl(Peer peer, std::string msgId) const -> Async::Future<std::string> {
    if (msgId.empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty msgId"));
    }
    std::string elemId;
    for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(msgId)) {
        if (el.elementType == 5 && !el.elementId.empty()) {
            elemId = el.elementId;
            break;
        }
    }
    if (elemId.empty()) {
        (void) co_await Client().message().getMessage(peer, msgId);
        for (const auto& el: NtStore::instance().lookupMediaElementsByMsgId(msgId)) {
            if (el.elementType == 5 && !el.elementId.empty()) {
                elemId = el.elementId;
                break;
            }
        }
    }
    if (elemId.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::NotFound, "video element not found in message"));
    }
    co_return co_await Client().richMedia().getVideoPlayUrl(std::move(peer), std::move(msgId), std::move(elemId));
}

auto FileService::downloadUrl(std::string url, std::string destPath) const -> Async::Future<std::string> {
    if (url.empty()) {
        return Async::Future<std::string>::rejected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty download url"));
    }
    return NtSubsystem::IoPool().submit([url      = std::move(url),
                                         destPath = std::move(destPath)]() -> Expected<std::string> {
        const auto fallbackName = ExtractUrlFileName(url, Md5StringHex(url) + ".bin");
        const auto target       = destPath.empty() ? (Host::GetDataDirectory() / "downloads" / Utf8ToPath(fallbackName))
                                                   : Utf8ToPath(destPath);
        auto       res          = DownloadHttpToFile(url, target);
        if (!res) {
            return Unexpected(res.error());
        }
        return PathToUtf8(*res);
    });
}

auto FileService::cleanCache() const -> Async::Future<> {
    const auto      dataDir = Host::GetDataDirectory();
    std::error_code ec;
    std::filesystem::remove_all(dataDir / "temp_media", ec);
    ec.clear();
    std::filesystem::remove_all(dataDir / "staged_outbound", ec);
    ec.clear();
    std::filesystem::remove_all(dataDir / "vas_cache", ec);
    if (NtSessionBridge::instance().isSessionReady()) {
        (void) co_await CallKernelVoid(
                "StorageCleanService",
                "clearAllChatCacheInfo",
                [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
                false);
    }
    co_return {};
}

} // namespace CloverNT::Nt
