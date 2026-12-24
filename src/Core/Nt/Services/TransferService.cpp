#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Nt/Services.hpp>

#include <array>
#include <atomic>
#include <format>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] auto ParseFlashFileSetObj(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const v8::Local<v8::Object>  fo) -> FlashTransferFileSet {
        std::string shareLink;
        if (const auto si = GetProperty(ctx, fo, "shareInfo"); si->IsObject()) {
            shareLink = ToUtf8(iso, GetProperty(ctx, si.As<v8::Object>(), "shareLink"));
        }
        return FlashTransferFileSet{
                .fileSetId      = ToUtf8(iso, GetProperty(ctx, fo, "fileSetId")),
                .name           = ToUtf8(iso, GetProperty(ctx, fo, "name")),
                .totalFileCount = ToInt64(ctx, GetProperty(ctx, fo, "totalFileCount")),
                .totalFileSize  = ToInt64(ctx, GetProperty(ctx, fo, "totalFileSize")),
                .createTime     = ToInt64(ctx, GetProperty(ctx, fo, "createTime")),
                .expireTime     = ToInt64(ctx, GetProperty(ctx, fo, "expireTime")),
                .shareLink      = std::move(shareLink),
                .status         = ToInt32(ctx, GetProperty(ctx, fo, "status")),
        };
    }
} // namespace

auto FileAssistantService::getFiles(const std::int32_t count) const -> Async::Future<std::vector<FileAssistantItem>> {
    return CallKernel<std::vector<FileAssistantItem>>(
            "FileAssistantService",
            "genericQueryFileAssistant",
            [count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto params = v8::Object::New(iso);
                SetProperty(ctx, params, "elemId", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "uuid", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "weiyunUuid", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "source", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "zipRelativeId", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "jobId", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "peerUin", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "fileTime", v8::Array::New(iso, 0));
                SetProperty(ctx, params, "msgSeq", v8::Array::New(iso, 0));
                SetPropertyStr(ctx, params, "maxTime", "0");
                const auto rangeArr = v8::Array::New(iso, 2);
                (void) rangeArr->Set(ctx, 0, v8::Integer::New(iso, 0));
                (void) rangeArr->Set(ctx, 1, v8::Integer::New(iso, count > 0 ? count : 50));
                SetProperty(ctx, params, "range", rangeArr);
                SetPropertyBool(ctx, params, "orderByTimeASC", false);
                SetPropertyBool(ctx, params, "orderByFileAssistantIdASC", false);
                args.emplace_back(params);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<FileAssistantItem> out;
                if (!val->IsObject()) {
                    return out;
                }
                if (const auto arrVal = GetProperty(ctx, val.As<v8::Object>(), "modelList"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                            continue;
                        }
                        const auto fo = item.As<v8::Object>();
                        out.push_back(FileAssistantItem{
                                .id          = ToUtf8(iso, GetProperty(ctx, fo, "id")),
                                .fileName    = ToUtf8(iso, GetProperty(ctx, fo, "fileName")),
                                .filePath    = ToUtf8(iso, GetProperty(ctx, fo, "filePath")),
                                .fileSize    = ToInt64(ctx, GetProperty(ctx, fo, "fileSize")),
                                .fileStatus  = ToInt32(ctx, GetProperty(ctx, fo, "fileStatus")),
                                .progress    = ToInt32(ctx, GetProperty(ctx, fo, "progress")),
                                .sessionTime = ToInt64(ctx, GetProperty(ctx, fo, "fileTime")),
                                .thumbPath   = ToUtf8(iso, GetProperty(ctx, fo, "thumbPath")),
                        });
                    }
                }
                return out;
            });
}

auto FileAssistantService::downloadFiles(std::vector<std::string> fileIds) const -> Async::Future<> {
    return CallKernelVoid("FileAssistantService",
                          "downloadFile",
                          [fileIds = std::move(fileIds)](v8::Isolate*                       iso,
                                                         const v8::Local<v8::Context>       ctx,
                                                         std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(MakeV8StringArray(iso, ctx, fileIds));
                          });
}

auto FileAssistantService::deleteFiles(std::vector<std::string> fileIds) const -> Async::Future<> {
    return CallKernelVoid("FileAssistantService",
                          "deleteFile",
                          [fileIds = std::move(fileIds)](v8::Isolate*                       iso,
                                                         const v8::Local<v8::Context>       ctx,
                                                         std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(MakeV8StringArray(iso, ctx, fileIds));
                          });
}

auto FileAssistantService::cancelFileAction(std::string fileId) const -> Async::Future<> {
    return CallKernelVoid("FileAssistantService",
                          "cancelFileAction",
                          [fileId = std::move(fileId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, fileId));
                          });
}

auto FileAssistantService::saveFileAs(std::string fileId, std::string targetDir) const -> Async::Future<> {
    return CallKernelVoid(
            "FileAssistantService",
            "saveAs",
            [fileId = std::move(fileId), targetDir = std::move(targetDir)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array ids = {fileId};
                args.emplace_back(MakeV8StringArray(iso, ctx, ids));
                args.emplace_back(V8Str(iso, targetDir));
            });
}

auto FlashTransferService::getFileSetList(const std::int32_t sceneType) const
        -> Async::Future<std::vector<FlashTransferFileSet>> {
    const auto seq = NextServiceSeq();
    return CallKernel<std::vector<FlashTransferFileSet>>(
            "FlashTransferService",
            "getFileSetList",
            [seq,
             sceneType](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                SetPropertyInt(ctx, req, "seq", seq);
                SetPropertyInt(ctx, req, "listType", sceneType);
                SetProperty(ctx, req, "paginationInfo", MakeV8Uint8Array(iso, {}));
                SetPropertyInt(ctx, req, "limit", 50);
                SetPropertyBool(ctx, req, "isUseCache", false);
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<FlashTransferFileSet> out;
                if (!val->IsObject()) {
                    return out;
                }
                auto root = val.As<v8::Object>();
                if (const auto rsp = GetProperty(ctx, root, "rsp"); rsp->IsObject()) {
                    root = rsp.As<v8::Object>();
                }
                if (const auto arrVal = GetProperty(ctx, root, "fileSetList"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (arr->Get(ctx, i).ToLocal(&item) && item->IsObject()) {
                            out.push_back(ParseFlashFileSetObj(iso, ctx, item.As<v8::Object>()));
                        }
                    }
                }
                return out;
            },
            NtCallOptions{.policy = NtPolicy::extraCodePaths<"rsp.result">});
}

auto FlashTransferService::getFileSetInfo(std::string fileSetId) const
        -> Async::Future<std::optional<FlashTransferFileSet>> {
    if (fileSetId.empty()) {
        co_return std::nullopt;
    }
    co_return co_await CallKernel<std::optional<FlashTransferFileSet>>(
            "FlashTransferService",
            "getFileSet",
            [fileSetId = std::move(fileSetId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                SetPropertyInt(ctx, req, "seq", NextServiceSeq());
                SetPropertyStr(ctx, req, "fileSetId", fileSetId);
                SetPropertyBool(ctx, req, "isUseCache", false);
                SetPropertyBool(ctx, req, "isNoReqSvr", false);
                SetPropertyInt(ctx, req, "sceneType", 1);
                SetPropertyBool(ctx, req, "forceNoReqSvrWhenLocalNoFound", false);
                args.emplace_back(req);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> std::optional<FlashTransferFileSet> {
                if (!val->IsObject()) {
                    return std::nullopt;
                }
                if (const auto fs = GetProperty(ctx, val.As<v8::Object>(), "fileSet"); fs->IsObject()) {
                    if (auto parsed = ParseFlashFileSetObj(iso, ctx, fs.As<v8::Object>()); !parsed.fileSetId.empty()) {
                        return parsed;
                    }
                }
                return std::nullopt;
            });
}

auto FlashTransferService::getShareLink(std::string fileSetId) const -> Async::Future<std::string> {
    return CallKernel<std::string>(
            "FlashTransferService",
            "getShareLinkReq",
            [fileSetId = std::move(fileSetId)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, fileSetId));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> Expected<std::string> {
                if (val->IsObject()) {
                    if (auto link = ToUtf8(iso, GetProperty(ctx, val.As<v8::Object>(), "shareLink")); !link.empty()) {
                        return link;
                    }
                }
                return Unexpected(
                        MakeError(ErrorCategory::General, CommonErrorCode::NotFound, "flash transfer shareLink empty"));
            });
}

auto FlashTransferService::startDownload(std::string fileSetId, const std::int32_t sceneType) const -> Async::Future<> {
    return CallKernelVoid("FlashTransferService",
                          "startFileSetDownload",
                          [fileSetId = std::move(fileSetId), sceneType](v8::Isolate*                       iso,
                                                                        const v8::Local<v8::Context>       ctx,
                                                                        std::vector<v8::Local<v8::Value>>& args) {
                              const auto option = v8::Object::New(iso);
                              SetPropertyBool(ctx, option, "isIncludeCompressInnerFiles", false);
                              args.emplace_back(V8Str(iso, fileSetId));
                              args.emplace_back(v8::Integer::New(iso, sceneType));
                              args.emplace_back(option);
                          });
}

} // namespace CloverNT::Nt
