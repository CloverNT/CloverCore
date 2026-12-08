#pragma once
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

namespace CloverNT::Core::NtEngine::FileMediaDetail {

[[nodiscard]] inline auto nextUploadTransferId() noexcept -> std::uint32_t {
    static std::atomic sSeq{700000u};
    return sSeq.fetch_add(1u, std::memory_order_relaxed);
}

[[nodiscard]] inline auto sanitizeFileName(std::string name, const std::string_view fallback) -> std::string {
    for (char& ch: name) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
            ch == '|' || static_cast<unsigned char>(ch) < 0x20u) {
            ch = '_';
        }
    }
    return name.empty() ? std::string{fallback} : name;
}

[[nodiscard]] inline auto extractUrlFileName(const std::string_view url, const std::string_view fallback)
        -> std::string {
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

[[nodiscard]] inline auto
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

[[nodiscard]] inline auto parsePositiveShortId(const std::string_view s) noexcept -> std::int32_t {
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

[[nodiscard]] inline bool copyFileUtf8(const std::string_view srcUtf8, const std::string_view dstUtf8) {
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

inline void populateLocalMediaSummary(Nt::MediaResourceInfo& info) {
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

[[nodiscard]] inline auto downloadMediaByTokenImpl(NtEngineServiceBackend& self,
                                                   std::string             token,
                                                   std::string             savePath,
                                                   const std::int32_t      preferredElementType)
        -> Async::Future<Nt::MediaResourceInfo> {
    Nt::MediaResourceInfo info{};
    info.fileId = token;

    if (token.empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty media token"));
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
                co_return unexpected(makeError(
                        ErrorCategory::General, CommonErrorCode::OperationFailed, "failed copying file to savePath"));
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
        const auto outPath = savePath.empty() ? Host::dataDirectory() / "downloads" / utf8ToPath(resolved->fileName)
                                              : utf8ToPath(savePath);
        std::error_code ec;
        std::filesystem::create_directories(outPath.parent_path(), ec);
        ec.clear();
        std::filesystem::copy_file(resolved->localPath, outPath, std::filesystem::copy_options::overwrite_existing, ec);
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

} // namespace CloverNT::Core::NtEngine::FileMediaDetail
