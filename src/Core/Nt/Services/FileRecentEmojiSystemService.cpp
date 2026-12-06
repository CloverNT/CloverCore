#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Modules/BridgeRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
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
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <Windows.h>
#else
    #include <sys/utsname.h>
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
                ch == '|' || static_cast<unsigned char>(ch) < 0x20u) {
                ch = '_';
            }
        }
        return name.empty() ? std::string{fallback} : name;
    }

    [[nodiscard]] auto extractUrlFileName(const std::string_view url, const std::string_view fallback) -> std::string {
        auto clean = url;
        if (const auto qPos = clean.find_first_of("?#"); qPos != std::string_view::npos) {
            clean = clean.substr(0, qPos);
        }
        if (const auto slash = clean.rfind('/'); slash != std::string_view::npos && slash + 1 < clean.size()) {
            auto leaf = std::string{clean.substr(slash + 1)};
            if (!leaf.empty() && leaf != "." && leaf != "..") {
                return sanitizeFileName(std::move(leaf), fallback);
            }
        }
        return std::string{fallback};
    }

    [[nodiscard]] auto
    toIdString(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) -> std::string {
        if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
            return {};
        }
        if (val->IsString()) {
            return toUtf8(isolate, val);
        }
        if (val->IsBigInt() || val->IsNumber()) {
            return std::to_string(toInt64(ctx, val));
        }
        return {};
    }

    [[nodiscard]] auto parsePositiveShortId(const std::string_view s) noexcept -> std::int32_t {
        if (s.empty()) {
            return 0;
        }
        std::int64_t parsed  = 0;
        const auto*  end     = s.data() + s.size();
        const auto [ptr, ec] = std::from_chars(s.data(), end, parsed);
        if (ec != std::errc{} || ptr != end || parsed <= 0 || parsed > INT32_MAX) {
            return 0;
        }
        return static_cast<std::int32_t>(parsed);
    }

    [[nodiscard]] bool copyFileUtf8(const std::string_view srcUtf8, const std::string_view dstUtf8) {
        if (srcUtf8.empty() || dstUtf8.empty()) {
            return false;
        }
        const auto      srcPath = utf8ToPath(srcUtf8);
        const auto      dstPath = utf8ToPath(dstUtf8);
        std::error_code ec;
        if (std::filesystem::equivalent(srcPath, dstPath, ec) && !ec) {
            return true;
        }
        ec.clear();
        if (const auto parent = dstPath.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            ec.clear();
        }
        std::filesystem::copy_file(srcPath, dstPath, std::filesystem::copy_options::overwrite_existing, ec);
        return !ec;
    }

    [[nodiscard]] auto parseGroupFileObj(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::int64_t           groupId,
                                         const v8::Local<v8::Object>  fo) -> Nt::GroupFileInfo {
        auto fileId = toUtf8(isolate, getProp(ctx, fo, "fileId"));
        if (fileId.empty()) {
            fileId = toUtf8(isolate, getProp(ctx, fo, "strFileId"));
        }
        const auto modelId = toIdString(isolate, ctx, getProp(ctx, fo, "fileModelId"));
        if (groupId > 0 && !fileId.empty() && !modelId.empty() && modelId != "0") {
            NtStore::instance().recordGroupFileModelId(groupId, fileId, modelId);
        }
        auto fileName = toUtf8(isolate, getProp(ctx, fo, "fileName"));
        if (fileName.empty()) {
            fileName = toUtf8(isolate, getProp(ctx, fo, "strFileName"));
        }
        auto parentFolderId = toUtf8(isolate, getProp(ctx, fo, "parentFolderId"));
        if (parentFolderId.empty()) {
            parentFolderId = toUtf8(isolate, getProp(ctx, fo, "strParentFolderId"));
        }
        auto uploaderName = toUtf8(isolate, getProp(ctx, fo, "uploaderName"));
        if (uploaderName.empty()) {
            uploaderName = toUtf8(isolate, getProp(ctx, fo, "strUploaderName"));
        }
        auto localPath = toUtf8(isolate, getProp(ctx, fo, "localPath"));
        if (localPath.empty()) {
            localPath = toUtf8(isolate, getProp(ctx, fo, "strLocalPath"));
        }
        const auto shaVal = getProp(ctx, fo, "sha");
        const auto md5Val = getProp(ctx, fo, "md5");
        return Nt::GroupFileInfo{
                .fileId         = std::move(fileId),
                .fileName       = std::move(fileName),
                .fileSize       = toInt64(ctx, getProp(ctx, fo, "fileSize")),
                .busId          = toInt32(ctx, getProp(ctx, fo, "busId"), 102),
                .parentFolderId = std::move(parentFolderId),
                .uploadTime     = toInt64(ctx, getProp(ctx, fo, "uploadTime")),
                .deadTime       = toInt64(ctx, getProp(ctx, fo, "deadTime")),
                .modifyTime     = toInt64(ctx, getProp(ctx, fo, "modifyTime")),
                .downloadTimes  = toInt32(ctx, getProp(ctx, fo, "downloadTimes")),
                .uploaderUin    = toInt64(ctx, getProp(ctx, fo, "uploaderUin")),
                .uploaderName   = std::move(uploaderName),
                .sha1      = shaVal->IsArrayBufferView() ? bytesToHex(extractV8Bytes(shaVal)) : toUtf8(isolate, shaVal),
                .md5       = md5Val->IsArrayBufferView() ? bytesToHex(extractV8Bytes(md5Val)) : toUtf8(isolate, md5Val),
                .localPath = std::move(localPath),
        };
    }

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
                    (!infoVal.IsEmpty() && infoVal->IsObject()) ? infoVal.As<v8::Object>() : v8::Local<v8::Object>{};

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

    void populateLocalMediaSummary(Nt::MediaResourceInfo& info) {
        if (info.path.empty()) {
            return;
        }
        const auto p = utf8ToPath(info.path);
        if (std::error_code ec; std::filesystem::exists(p, ec)) {
            if (info.fileName.empty()) {
                info.fileName = pathToUtf8(p.filename());
            }
            if (info.url.empty()) {
                info.url = makeFileUri(p);
            }
            if (info.size <= 0 || info.md5.empty()) {
                if (const auto summary = hashFileStream(p)) {
                    if (info.size <= 0) {
                        info.size = summary->fileSize;
                    }
                    if (info.md5.empty()) {
                        info.md5 = summary->md5Hex;
                    }
                }
            }
            if (info.width <= 0 && info.height <= 0) {
                if (const auto img = inspectImageFile(p); img.valid) {
                    info.width  = img.width;
                    info.height = img.height;
                }
            }
        }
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

    [[nodiscard]] auto downloadMediaByTokenImpl(NtEngineServiceBackend& self,
                                                std::string             token,
                                                std::string             savePath,
                                                const std::int32_t      preferredElementType)
            -> Async::Future<Nt::MediaResourceInfo> {
        Nt::MediaResourceInfo info{};
        info.fileId = token;

        if (token.empty()) {
            co_return unexpected(
                    makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty media token"));
        }

        if (token.starts_with("file://")) {
            auto resolved = resolveMediaResource(token, "bin");
            if (!resolved) {
                co_return unexpected(resolved.error());
            }
            info.path     = pathToUtf8(resolved->localPath);
            info.fileName = resolved->fileName;
            info.md5      = resolved->md5Hex;
            info.size     = resolved->fileSize;
            if (!savePath.empty() && info.path != savePath) {
                if (!copyFileUtf8(info.path, savePath)) {
                    co_return unexpected(makeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "failed copying file to savePath"));
                }
                info.path = savePath;
            }
            populateLocalMediaSummary(info);
            co_return info;
        }

        if (!token.starts_with("http://") && !token.starts_with("https://") && !token.starts_with("base64://") &&
            !token.starts_with("data:")) {
            const auto directPath = utf8ToPath(token);
            if (std::error_code ec;
                std::filesystem::exists(directPath, ec) && std::filesystem::is_regular_file(directPath, ec)) {
                info.path = pathToUtf8(directPath);
                if (!savePath.empty() && info.path != savePath) {
                    if (!copyFileUtf8(info.path, savePath)) {
                        co_return unexpected(makeError(ErrorCategory::General,
                                                       CommonErrorCode::OperationFailed,
                                                       "failed copying local file to savePath"));
                    }
                    info.path = savePath;
                }
                populateLocalMediaSummary(info);
                co_return info;
            }
        }

        auto indexed = NtStore::instance().lookupMediaElement(token, preferredElementType);
        if (!indexed) {
            std::optional<StoredMessageRef> msgRef = NtStore::instance().lookupMessageByRawMsgId(token);
            if (!msgRef) {
                if (const auto shortId = parsePositiveShortId(token); shortId > 0) {
                    msgRef = NtStore::instance().lookupMessageById(shortId);
                }
            }
            if (msgRef) {
                (void) co_await self.getMessage(Nt::Peer{.chatType = msgRef->chatType, .peerUid = msgRef->peerUid},
                                                msgRef->msgId);
                if (auto elems = NtStore::instance().lookupMediaElementsByMsgId(msgRef->msgId); !elems.empty()) {
                    for (auto& el: elems) {
                        if (preferredElementType == 0 || el.elementType == preferredElementType) {
                            indexed = std::move(el);
                            break;
                        }
                    }
                    if (!indexed && preferredElementType == 0) {
                        indexed = std::move(elems.front());
                    }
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

            if (std::error_code ec;
                !indexed->sourcePath.empty() && std::filesystem::exists(utf8ToPath(indexed->sourcePath), ec)) {
                info.path = indexed->sourcePath;
                if (!savePath.empty() && info.path != savePath) {
                    if (!copyFileUtf8(info.path, savePath)) {
                        co_return unexpected(makeError(ErrorCategory::General,
                                                       CommonErrorCode::OperationFailed,
                                                       "failed copying cached media to savePath"));
                    }
                    info.path = savePath;
                }
                populateLocalMediaSummary(info);
                co_return info;
            }

            if (indexed->elementType == 11 && !indexed->fileUuid.empty()) {
                if (auto mf = co_await self.fetchMarketFaceInfo(
                            indexed->fileUuid, indexed->extraKey, indexed->subElementType);
                    mf && !mf->path.empty()) {
                    if (std::error_code ec; std::filesystem::exists(utf8ToPath(mf->path), ec)) {
                        info.path = mf->path;
                        info.url  = mf->url;
                        if (!savePath.empty() && info.path != savePath) {
                            if (!copyFileUtf8(info.path, savePath)) {
                                co_return unexpected(makeError(ErrorCategory::General,
                                                               CommonErrorCode::OperationFailed,
                                                               "failed copying market face to savePath"));
                            }
                            info.path = savePath;
                        }
                        populateLocalMediaSummary(info);
                        co_return info;
                    }
                }
            }

            if (!indexed->msgId.empty() && !indexed->elementId.empty()) {
                auto dl = co_await self.downloadMessageMedia(
                        Nt::Peer{.chatType = indexed->chatType, .peerUid = indexed->peerUid},
                        indexed->msgId,
                        indexed->elementId,
                        1,
                        0,
                        savePath);
                if (!dl) {
                    co_return unexpected(dl.error());
                }
                info.path = std::move(*dl);
                populateLocalMediaSummary(info);
                co_return info;
            }
        }

        if (token.starts_with("http://") || token.starts_with("https://")) {
            auto dl = co_await self.downloadUrl(token, savePath);
            if (!dl) {
                co_return unexpected(dl.error());
            }
            info.path = std::move(*dl);
            info.url  = token;
            populateLocalMediaSummary(info);
            co_return info;
        }

        if (token.starts_with("base64://") || token.starts_with("data:")) {
            auto resolved = resolveMediaResource(token, "bin");
            if (!resolved) {
                co_return unexpected(resolved.error());
            }
            const auto      outPath = savePath.empty()
                                              ? (Host::dataDirectory() / "downloads" / utf8ToPath(resolved->fileName))
                                              : utf8ToPath(savePath);
            std::error_code ec;
            std::filesystem::create_directories(outPath.parent_path(), ec);
            ec.clear();
            std::filesystem::copy_file(
                    resolved->localPath, outPath, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                co_return unexpected(makeError(
                        ErrorCategory::General, CommonErrorCode::OperationFailed, "failed writing decoded media file"));
            }
            info.path     = pathToUtf8(outPath);
            info.fileName = resolved->fileName;
            info.md5      = resolved->md5Hex;
            info.size     = resolved->fileSize;
            info.url      = makeFileUri(outPath);
            populateLocalMediaSummary(info);
            co_return info;
        }

        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::NotFound, "media resource not found: " + token));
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
                        std::error_code fsEc;
                        if (finalPath.empty() || !std::filesystem::exists(utf8ToPath(finalPath), fsEc)) {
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

auto NtEngineServiceBackend::getRichMediaTempDir(std::string kind) -> Async::Future<std::string> {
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
        const bool firstPage = (page == 0);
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
                                const auto pv = lookupV8MapOrObject(iso, c, *pathMap, item.emojiId);
                                if (!pv.IsEmpty() && pv->IsObject()) {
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
    const auto  env = Host::environment();
    std::string devName;
    std::string osVer;
    using GetCfgFn = CloverBool(CloverNT_KERNEL_CALL*)(CloverHeadlessConfigSnapshot*);
    if (const auto fn = reinterpret_cast<GetCfgFn>(Host::resolveHostSymbol("CloverHostGetHeadlessConfig"))) {
        CloverHeadlessConfigSnapshot snap{};
        if (fn(&snap) != 0) {
            if (snap.hostName != nullptr && snap.hostName[0] != '\0') {
                devName = snap.hostName;
            }
            if (snap.osVersion != nullptr && snap.osVersion[0] != '\0') {
                osVer = snap.osVersion;
            }
        }
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    if (devName.empty()) {
        wchar_t wbuf[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD   wlen = MAX_COMPUTERNAME_LENGTH + 1;
        if (GetComputerNameW(wbuf, &wlen) != 0 && wlen > 0) {
            const int u8Len =
                    WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
            if (u8Len > 0) {
                devName.resize(static_cast<std::size_t>(u8Len));
                WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(wlen), devName.data(), u8Len, nullptr, nullptr);
            }
        }
    }
    if (osVer.empty()) {
        struct NtOsVersionInfoW {
            ULONG dwOSVersionInfoSize;
            ULONG dwMajorVersion;
            ULONG dwMinorVersion;
            ULONG dwBuildNumber;
            ULONG dwPlatformId;
            WCHAR szCSDVersion[128];
        };
        using RtlGetVersionFn = LONG(WINAPI*)(NtOsVersionInfoW*);
        if (const auto ntdll = GetModuleHandleW(L"ntdll.dll")) {
            if (const auto rtlGetVer = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))) {
                NtOsVersionInfoW osv{};
                osv.dwOSVersionInfoSize = sizeof(osv);
                if (rtlGetVer(&osv) == 0) {
                    osVer = std::format("Windows {}.{}.{}", osv.dwMajorVersion, osv.dwMinorVersion, osv.dwBuildNumber);
                }
            }
        }
    }
#else
    struct utsname uts{};
    const bool     hasUts = (uname(&uts) == 0);
    if (devName.empty()) {
        if (hasUts && uts.nodename[0] != '\0') {
            devName = uts.nodename;
        } else {
            char hbuf[256]{};
            if (gethostname(hbuf, sizeof(hbuf) - 1) == 0 && hbuf[0] != '\0') {
                devName = hbuf;
            }
        }
    }
    if (osVer.empty() && hasUts && uts.sysname[0] != '\0') {
        osVer = uts.release[0] != '\0' ? std::format("{} {}", uts.sysname, uts.release) : std::string{uts.sysname};
    }
#endif

    if (devName.empty()) {
        devName = "CloverNT";
    }
    if (osVer.empty()) {
        osVer = env.platform;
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
                if (val.IsEmpty() || (!val->IsNumber() && !val->IsBigInt())) {
                    return std::int32_t{-1};
                }
                return toInt32(ctx, val, -1);
            },
            false);
    if (res && *res >= 0) {
        co_return *res;
    }
    // 0=kConnecting, 1=kConnected, 2=kDisconnected, 3=kClosed
    co_return isOnline() ? 1 : 2;
}

auto NtEngineServiceBackend::computeFileMd5(std::string filePath) -> Async::Future<std::string> {
    if (!filePath.empty() && !filePath.starts_with("http://") && !filePath.starts_with("https://") &&
        !filePath.starts_with("base64://") && !filePath.starts_with("data:") && !filePath.starts_with("file://")) {
        const auto direct = utf8ToPath(filePath);
        if (std::error_code ec; std::filesystem::exists(direct, ec) && std::filesystem::is_regular_file(direct, ec)) {
            co_return md5FileHex(direct);
        }
    }
    auto resolved = resolveMediaResource(filePath, "bin");
    if (!resolved) {
        co_return unexpected(resolved.error());
    }
    co_return std::move(resolved->md5Hex);
}

auto NtEngineServiceBackend::computeFileSha1(std::string filePath) -> Async::Future<std::string> {
    if (!filePath.empty() && !filePath.starts_with("http://") && !filePath.starts_with("https://") &&
        !filePath.starts_with("base64://") && !filePath.starts_with("data:") && !filePath.starts_with("file://")) {
        const auto direct = utf8ToPath(filePath);
        if (std::error_code ec; std::filesystem::exists(direct, ec) && std::filesystem::is_regular_file(direct, ec)) {
            co_return sha1FileHex(direct);
        }
    }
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
