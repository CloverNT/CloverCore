#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] bool FileExistsUtf8(const std::string_view utf8Path) {
        if (utf8Path.empty()) {
            return false;
        }
        std::error_code ec;
        const auto      fsPath = Utf8ToPath(utf8Path);
        return std::filesystem::exists(fsPath, ec) && std::filesystem::file_size(fsPath, ec) > 0;
    }

    [[nodiscard]] constexpr auto MapAvatarSizeEnum(const std::int32_t size) noexcept -> int {
        return size == 1 || size > 140 ? 1 : 0;
    }

    [[nodiscard]] auto GetUserAvatarPathImpl(const std::int64_t userUin,
                                             const std::int32_t size,
                                             const bool         forceDownload) -> Async::Future<std::string> {
        if (userUin <= 0) {
            co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
        }
        auto              uidRes = co_await Client().user().resolveUid(userUin);
        const std::string uid    = uidRes ? std::move(*uidRes) : std::string{};

        co_return co_await NtSessionBridge::instance().runAsync<std::string>([userUin, uid, size, forceDownload](
                                                                                     v8::Isolate*                 iso,
                                                                                     const v8::Local<v8::Context> ctx,
                                                                                     const Async::Promise<std::string>&
                                                                                             p) {
            const auto avSvc = ResolveKernelService(iso, ctx, "AvatarService");
            if (avSvc.IsEmpty()) {
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "AvatarService unavailable"));
                return;
            }
            const int  szEnum = MapAvatarSizeEnum(size);
            const auto uinStr = std::to_string(userUin);

            auto queryAvatarPath = [&](const v8::Local<v8::Context> c, const v8::Local<v8::Object> svc) -> std::string {
                if (!uid.empty()) {
                    v8::Local<v8::Value> gArgs[2] = {V8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                    if (const auto r = CallMethod(c, svc, "getAvatarPath", gArgs); r && (*r)->IsString()) {
                        if (auto s = ToUtf8(iso, *r); !s.empty()) {
                            return s;
                        }
                    }
                }
                v8::Local<v8::Value> uArgs[2] = {V8Str(iso, uinStr), v8::Integer::New(iso, szEnum)};
                if (const auto r = CallMethod(c, svc, "getAvatarPathByUin", uArgs); r && (*r)->IsString()) {
                    return ToUtf8(iso, *r);
                }
                return {};
            };

            auto curPath = queryAvatarPath(ctx, avSvc);
            if (!forceDownload && FileExistsUtf8(curPath)) {
                p.resolve(std::move(curPath));
                return;
            }

            v8::Local<v8::Value> fArgs[2] = {
                    V8Str(iso, !uid.empty() ? uid : uinStr),
                    v8::Integer::New(iso, szEnum),
            };
            const auto* const dlMethod = !uid.empty() ? "forceDownloadAvatar" : "forceDownloadAvatarByUin";
            const auto        dlRes    = CallMethod(ctx, avSvc, dlMethod, fArgs);
            if (!dlRes) {
                if (!curPath.empty() && FileExistsUtf8(curPath)) {
                    p.resolve(std::move(curPath));
                } else {
                    p.reject(dlRes.error());
                }
                return;
            }
            AttachV8PromiseContinuation(
                    iso,
                    ctx,
                    *dlRes,
                    [iso, uid, uinStr, szEnum, dlMethod, curPath = std::move(curPath), p](
                            const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                        if (const auto resCode =
                                    v->IsObject() ? ToInt32(c, GetProperty(c, v.As<v8::Object>(), "result"), 0) : 0;
                            resCode != 2008000) {
                            if (auto ok = CheckNtCallResult(iso, c, v, dlMethod); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                        }
                        if (const auto svc = ResolveKernelService(iso, c, "AvatarService"); !svc.IsEmpty()) {
                            if (!uid.empty()) {
                                v8::Local<v8::Value> gArgs[2] = {V8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                                if (const auto r = CallMethod(c, svc, "getAvatarPath", gArgs); r && (*r)->IsString()) {
                                    if (auto s = ToUtf8(iso, *r); !s.empty()) {
                                        curPath = std::move(s);
                                    }
                                }
                            }
                            if (curPath.empty()) {
                                v8::Local<v8::Value> uArgs[2] = {V8Str(iso, uinStr), v8::Integer::New(iso, szEnum)};
                                if (const auto r = CallMethod(c, svc, "getAvatarPathByUin", uArgs);
                                    r && (*r)->IsString()) {
                                    curPath = ToUtf8(iso, *r);
                                }
                            }
                        }
                        p.resolve(std::move(curPath));
                    },
                    [p](const std::string& err) mutable {
                        p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    });
        });
    }

    [[nodiscard]] auto GetGroupAvatarPathImpl(const std::int64_t groupId,
                                              const std::int32_t size,
                                              const bool         forceDownload) -> Async::Future<std::string> {
        if (groupId <= 0) {
            return Async::Future<std::string>::rejected(
                    MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
        }
        return NtSessionBridge::instance().runAsync<std::string>([groupId, size, forceDownload](
                                                                         v8::Isolate*                       iso,
                                                                         const v8::Local<v8::Context>       ctx,
                                                                         const Async::Promise<std::string>& p) {
            const auto avSvc = ResolveKernelService(iso, ctx, "AvatarService");
            if (avSvc.IsEmpty()) {
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "AvatarService unavailable"));
                return;
            }
            const auto grpCode = std::to_string(groupId);
            const int  szEnum  = MapAvatarSizeEnum(size);

            v8::Local<v8::Value> gArgs[2] = {V8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
            std::string          curPath;
            if (const auto r = CallMethod(ctx, avSvc, "getGroupAvatarPath", gArgs); r && (*r)->IsString()) {
                curPath = ToUtf8(iso, *r);
            }
            if (!forceDownload && FileExistsUtf8(curPath)) {
                p.resolve(std::move(curPath));
                return;
            }

            v8::Local<v8::Value> fArgs[2] = {V8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
            const auto           dlRes    = CallMethod(ctx, avSvc, "forceDownloadGroupAvatar", fArgs);
            if (!dlRes) {
                if (!curPath.empty() && FileExistsUtf8(curPath)) {
                    p.resolve(std::move(curPath));
                } else {
                    p.reject(dlRes.error());
                }
                return;
            }
            AttachV8PromiseContinuation(
                    iso,
                    ctx,
                    *dlRes,
                    [iso, grpCode, szEnum, curPath = std::move(curPath), p](const v8::Local<v8::Context> c,
                                                                            const v8::Local<v8::Value>   v) mutable {
                        if (const auto resCode =
                                    v->IsObject() ? ToInt32(c, GetProperty(c, v.As<v8::Object>(), "result"), 0) : 0;
                            resCode != 2008000) {
                            if (auto ok = CheckNtCallResult(iso, c, v, "forceDownloadGroupAvatar"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                        }
                        if (const auto svc = ResolveKernelService(iso, c, "AvatarService"); !svc.IsEmpty()) {
                            v8::Local<v8::Value> qArgs[2] = {V8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
                            if (const auto r = CallMethod(c, svc, "getGroupAvatarPath", qArgs); r && (*r)->IsString()) {
                                if (auto s = ToUtf8(iso, *r); !s.empty()) {
                                    curPath = std::move(s);
                                }
                            }
                        }
                        p.resolve(std::move(curPath));
                    },
                    [p](const std::string& err) mutable {
                        p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    });
        });
    }

} // namespace

auto AvatarService::getUserAvatarPath(const std::int64_t userUin, const std::int32_t size) const
        -> Async::Future<std::string> {
    return GetUserAvatarPathImpl(userUin, size, false);
}

auto AvatarService::forceDownloadUserAvatar(const std::int64_t userUin, const std::int32_t size) const
        -> Async::Future<std::string> {
    return GetUserAvatarPathImpl(userUin, size, true);
}

auto AvatarService::getGroupAvatarPath(const std::int64_t groupId, const std::int32_t size) const
        -> Async::Future<std::string> {
    return GetGroupAvatarPathImpl(groupId, size, false);
}

auto AvatarService::forceDownloadGroupAvatar(const std::int64_t groupId, const std::int32_t size) const
        -> Async::Future<std::string> {
    return GetGroupAvatarPathImpl(groupId, size, true);
}

auto AvatarService::getUserAvatarUrl(const std::int64_t userUin, const std::int32_t size) const -> std::string {
    return FormatUserAvatarUrl(userUin, size);
}

auto AvatarService::getGroupAvatarUrl(const std::int64_t groupId, const std::int32_t size) const -> std::string {
    return FormatGroupAvatarUrl(groupId, size);
}

} // namespace CloverNT::Nt
