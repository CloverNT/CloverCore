#pragma once

#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>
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

namespace CloverNT::Core::Nt::FileMediaDetail {

[[nodiscard]] inline auto NextUploadTransferId() noexcept -> std::uint32_t {
    static std::atomic sSeq{700000u};
    return sSeq.fetch_add(1u, std::memory_order_relaxed);
}

[[nodiscard]] inline auto SanitizeFileName(std::string name, const std::string_view fallback) -> std::string {
    for (char& ch: name) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
            ch == '|' || static_cast<unsigned char>(ch) < 0x20u) {
            ch = '_';
        }
    }
    return name.empty() ? std::string{fallback} : name;
}

[[nodiscard]] inline auto ExtractUrlFileName(const std::string_view url, const std::string_view fallback)
        -> std::string {
    auto clean = url;
    if (const auto qPos = clean.find_first_of("?#"); qPos != std::string_view::npos) {
        clean = clean.substr(0, qPos);
    }
    if (const auto slash = clean.rfind('/'); slash != std::string_view::npos && slash + 1 < clean.size()) {
        auto leaf = std::string{clean.substr(slash + 1)};
        if (!leaf.empty() && leaf != "." && leaf != "..") {
            return SanitizeFileName(std::move(leaf), fallback);
        }
    }
    return std::string{fallback};
}

[[nodiscard]] inline auto
ToIdString(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) -> std::string {
    if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
        return {};
    }
    if (val->IsString()) {
        return ToUtf8(isolate, val);
    }
    if (val->IsBigInt() || val->IsNumber()) {
        return std::to_string(ToInt64(ctx, val));
    }
    return {};
}

[[nodiscard]] inline auto ParsePositiveShortId(const std::string_view s) noexcept -> std::int32_t {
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

[[nodiscard]] inline bool CopyFileUtf8(const std::string_view srcUtf8, const std::string_view dstUtf8) {
    if (srcUtf8.empty() || dstUtf8.empty()) {
        return false;
    }
    const auto      srcPath = Utf8ToPath(srcUtf8);
    const auto      dstPath = Utf8ToPath(dstUtf8);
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

inline void PopulateLocalMediaSummary(CloverNT::Nt::MediaResourceInfo& info) {
    if (info.path.empty()) {
        return;
    }
    const auto p = Utf8ToPath(info.path);
    if (std::error_code ec; std::filesystem::exists(p, ec)) {
        if (info.fileName.empty()) {
            info.fileName = PathToUtf8(p.filename());
        }
        if (info.url.empty()) {
            info.url = MakeFileUri(p);
        }
        if (info.size <= 0 || info.md5.empty()) {
            if (const auto summary = HashFileStream(p)) {
                if (info.size <= 0) {
                    info.size = summary->fileSize;
                }
                if (info.md5.empty()) {
                    info.md5 = summary->md5Hex;
                }
            }
        }
        if (info.width <= 0 && info.height <= 0) {
            if (const auto img = InspectImageFile(p); img.valid) {
                info.width  = img.width;
                info.height = img.height;
            }
        }
    }
}

[[nodiscard]] inline auto
DownloadMediaByTokenImpl(std::string token, std::string savePath, const std::int32_t preferredElementType)
        -> Async::Future<CloverNT::Nt::MediaResourceInfo> {
    CloverNT::Nt::MediaResourceInfo info{};
    info.fileId = token;

    if (token.empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty media token"));
    }

    if (token.starts_with("file://")) {
        auto resolved = co_await ResolveMediaResourceAsync(token, "bin");
        if (!resolved) {
            co_return Unexpected(resolved.error());
        }
        info.path     = PathToUtf8(resolved->localPath);
        info.fileName = resolved->fileName;
        info.md5      = resolved->md5Hex;
        info.size     = resolved->fileSize;
        if (!savePath.empty() && info.path != savePath) {
            if (!CopyFileUtf8(info.path, savePath)) {
                co_return Unexpected(MakeError(
                        ErrorCategory::General, CommonErrorCode::OperationFailed, "failed copying file to savePath"));
            }
            info.path = savePath;
        }
        PopulateLocalMediaSummary(info);
        co_return info;
    }

    if (!token.starts_with("http://") && !token.starts_with("https://") && !token.starts_with("base64://") &&
        !token.starts_with("data:")) {
        const auto directPath = Utf8ToPath(token);
        if (std::error_code ec;
            std::filesystem::exists(directPath, ec) && std::filesystem::is_regular_file(directPath, ec)) {
            info.path = PathToUtf8(directPath);
            if (!savePath.empty() && info.path != savePath) {
                if (!CopyFileUtf8(info.path, savePath)) {
                    co_return Unexpected(MakeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "failed copying local file to savePath"));
                }
                info.path = savePath;
            }
            PopulateLocalMediaSummary(info);
            co_return info;
        }
    }

    auto indexed = NtStore::instance().lookupMediaElement(token, preferredElementType);
    if (!indexed) {
        std::optional<StoredMessageRef> msgRef = NtStore::instance().lookupMessageByRawMsgId(token);
        if (!msgRef) {
            if (const auto shortId = ParsePositiveShortId(token); shortId > 0) {
                msgRef = NtStore::instance().lookupMessageById(shortId);
            }
        }
        if (msgRef) {
            (void) co_await CloverNT::Nt::Client().message().getMessage(
                    CloverNT::Nt::Peer{.chatType = msgRef->chatType, .peerUid = msgRef->peerUid}, msgRef->msgId);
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
            !indexed->sourcePath.empty() && std::filesystem::exists(Utf8ToPath(indexed->sourcePath), ec)) {
            info.path = indexed->sourcePath;
            if (!savePath.empty() && info.path != savePath) {
                if (!CopyFileUtf8(info.path, savePath)) {
                    co_return Unexpected(MakeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "failed copying cached media to savePath"));
                }
                info.path = savePath;
            }
            PopulateLocalMediaSummary(info);
            co_return info;
        }

        if (indexed->elementType == 11 && !indexed->fileUuid.empty()) {
            if (auto mf = co_await CloverNT::Nt::Client().emoji().fetchMarketFaceInfo(
                        indexed->fileUuid, indexed->extraKey, indexed->subElementType);
                mf && !mf->path.empty()) {
                if (std::error_code ec; std::filesystem::exists(Utf8ToPath(mf->path), ec)) {
                    info.path = mf->path;
                    info.url  = mf->url;
                    if (!savePath.empty() && info.path != savePath) {
                        if (!CopyFileUtf8(info.path, savePath)) {
                            co_return Unexpected(MakeError(ErrorCategory::General,
                                                           CommonErrorCode::OperationFailed,
                                                           "failed copying market face to savePath"));
                        }
                        info.path = savePath;
                    }
                    PopulateLocalMediaSummary(info);
                    co_return info;
                }
            }
        }

        if (!indexed->msgId.empty() && !indexed->elementId.empty()) {
            auto dl = co_await CloverNT::Nt::Client().richMedia().downloadMessageMedia(
                    CloverNT::Nt::Peer{.chatType = indexed->chatType, .peerUid = indexed->peerUid},
                    indexed->msgId,
                    indexed->elementId,
                    1,
                    0,
                    savePath);
            if (!dl) {
                co_return Unexpected(dl.error());
            }
            info.path = std::move(*dl);
            PopulateLocalMediaSummary(info);
            co_return info;
        }
    }

    if (token.starts_with("http://") || token.starts_with("https://")) {
        auto dl = co_await CloverNT::Nt::Client().file().downloadUrl(token, savePath);
        if (!dl) {
            co_return Unexpected(dl.error());
        }
        info.path = std::move(*dl);
        info.url  = token;
        PopulateLocalMediaSummary(info);
        co_return info;
    }

    if (token.starts_with("base64://") || token.starts_with("data:")) {
        auto resolved = co_await ResolveMediaResourceAsync(token, "bin");
        if (!resolved) {
            co_return Unexpected(resolved.error());
        }
        const auto outPath = savePath.empty() ? Host::GetDataDirectory() / "downloads" / Utf8ToPath(resolved->fileName)
                                              : Utf8ToPath(savePath);
        std::error_code ec;
        std::filesystem::create_directories(outPath.parent_path(), ec);
        ec.clear();
        std::filesystem::copy_file(resolved->localPath, outPath, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            co_return Unexpected(MakeError(
                    ErrorCategory::General, CommonErrorCode::OperationFailed, "failed writing decoded media file"));
        }
        info.path     = PathToUtf8(outPath);
        info.fileName = resolved->fileName;
        info.md5      = resolved->md5Hex;
        info.size     = resolved->fileSize;
        info.url      = MakeFileUri(outPath);
        PopulateLocalMediaSummary(info);
        co_return info;
    }

    co_return Unexpected(
            MakeError(ErrorCategory::General, CommonErrorCode::NotFound, "media resource not found: " + token));
}

} // namespace CloverNT::Core::Nt::FileMediaDetail
