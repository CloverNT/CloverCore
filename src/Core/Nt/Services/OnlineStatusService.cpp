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

auto OnlineStatusService::setStatus(OnlineStatusInfo status) const -> Async::Future<> {
    const bool hasCustom = !status.customText.empty();
    if (hasCustom) {
        if (status.status == 0) {
            status.status = 10;
        }
        if (status.extStatus == 0) {
            status.extStatus = 2000;
        }
    }
    const auto appliedStatus = status.status;
    auto       res           = co_await CallKernelVoid(
            "MsgService",
            "setStatus",
            [status = std::move(status),
             hasCustom](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                SetPropertyInt(ctx, req, "status", status.status);
                SetPropertyInt(ctx, req, "extStatus", status.extStatus);
                SetPropertyInt(ctx, req, "batteryStatus", status.batteryStatus);
                if (hasCustom) {
                    const auto cust = v8::Object::New(iso);
                    SetPropertyStr(ctx, cust, "faceId", std::to_string(status.customFaceId));
                    SetPropertyStr(ctx, cust, "faceType", "1");
                    SetPropertyStr(ctx, cust, "wording", status.customText);
                    SetProperty(ctx, req, "customStatus", cust);
                }
                args.emplace_back(req);
            });
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().setSelfStatus(appliedStatus);
    co_return {};
}

auto OnlineStatusService::getSelfStatus() const -> Async::Future<UserStatusDetail> {
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0 && self.uid.empty()) {
        if (auto selfRes = co_await Client().auth().getSelfInfo(); selfRes) {
            self = *selfRes;
        }
    }
    co_return co_await NtSessionBridge::instance().runAsync<UserStatusDetail>(
            [self](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<UserStatusDetail>& p) {
                NtEventRouter::instance().ensureServiceListenersAttached(iso, ctx);
                const auto profSvc = ResolveKernelService(iso, ctx, "ProfileService");
                if (profSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "ProfileService unavailable"));
                    return;
                }
                auto [waitFut, cancelWait] = NtEventRouter::instance().awaitSelfStatus(iso, ctx, 2000);
                auto res                   = CallMethod(ctx, profSvc, "getSelfStatus");
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [self, waitFut = std::move(waitFut), p](const v8::Local<v8::Context>,
                                                                const v8::Local<v8::Value>) mutable {
                            waitFut.then([self, p](Expected<UserStatusDetail> evRes) mutable {
                                if (evRes) {
                                    auto st = std::move(*evRes);
                                    if (st.uin <= 0) {
                                        st.uin = self.uin;
                                    }
                                    if (st.uid.empty()) {
                                        st.uid = self.uid;
                                    }
                                    if (st.status > 0) {
                                        NtStore::instance().setSelfStatus(st.status);
                                    }
                                    p.resolve(std::move(st));
                                    return;
                                }
                                if (self.uid.empty()) {
                                    p.reject(evRes.error());
                                    return;
                                }
                                if (!NtSessionBridge::instance().executeOnJsThread(
                                            [self, err = evRes.error(), p](v8::Isolate*                 jsIso,
                                                                           const v8::Local<v8::Context> jsCtx) mutable {
                                                if (const auto ps =
                                                            ResolveKernelService(jsIso, jsCtx, "ProfileService");
                                                    !ps.IsEmpty()) {
                                                    const std::array     uids     = {self.uid};
                                                    v8::Local<v8::Value> sArgs[2] = {
                                                            V8Str(jsIso, "CloverCore"),
                                                            MakeV8StringArray(jsIso, jsCtx, uids),
                                                    };
                                                    if (const auto syncMap =
                                                                CallMethod(jsCtx, ps, "getStatusInfo", sArgs);
                                                        syncMap) {
                                                        if (const auto got = LookupV8MapOrObject(
                                                                    jsIso, jsCtx, *syncMap, self.uid);
                                                            !got.IsEmpty() && got->IsObject()) {
                                                            auto st = ParseUserStatusV8(
                                                                    jsIso, jsCtx, got.As<v8::Object>());
                                                            if (st.uin <= 0) {
                                                                st.uin = self.uin;
                                                            }
                                                            if (st.uid.empty()) {
                                                                st.uid = self.uid;
                                                            }
                                                            if (st.status > 0) {
                                                                NtStore::instance().setSelfStatus(st.status);
                                                            }
                                                            p.resolve(std::move(st));
                                                            return;
                                                        }
                                                    }
                                                }
                                                p.reject(err);
                                            })) {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [cancelWait, p](const std::string& errStr) mutable {
                            const auto err =
                                    MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            cancelWait(err);
                            p.reject(err);
                        });
            });
}

auto OnlineStatusService::getUserStatus(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<UserStatusDetail> {
    if (userUin <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    const auto self = NtStore::instance().getSelfAccount();
    if (self.uin > 0 && self.uin == userUin) {
        co_return co_await getSelfStatus();
    }
    auto uidRes = co_await Client().user().resolveUid(userUin);
    if (!uidRes) {
        co_return Unexpected(uidRes.error());
    }
    if (uidRes->empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::NotFound, "Unable to resolve UID for userUin"));
    }
    if (!self.uid.empty() && *uidRes == self.uid) {
        co_return co_await getSelfStatus();
    }
    co_return co_await NtSessionBridge::instance().runAsync<UserStatusDetail>(
            [userUin, uid = std::move(*uidRes), forceRefresh](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<UserStatusDetail>& p) {
                NtEventRouter::instance().ensureServiceListenersAttached(iso, ctx);
                const auto profSvc = ResolveKernelService(iso, ctx, "ProfileService");
                if (profSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "ProfileService unavailable"));
                    return;
                }
                if (!forceRefresh) {
                    const std::array     uids     = {uid};
                    v8::Local<v8::Value> sArgs[2] = {V8Str(iso, "CloverCore"), MakeV8StringArray(iso, ctx, uids)};
                    if (const auto syncMap = CallMethod(ctx, profSvc, "getStatusInfo", sArgs); syncMap) {
                        if (const auto got = LookupV8MapOrObject(iso, ctx, *syncMap, uid);
                            !got.IsEmpty() && got->IsObject()) {
                            auto parsed = ParseUserStatusV8(iso, ctx, got.As<v8::Object>());
                            if (parsed.uin <= 0) {
                                parsed.uin = userUin;
                            }
                            if (parsed.uid.empty()) {
                                parsed.uid = uid;
                            }
                            p.resolve(std::move(parsed));
                            return;
                        }
                    }
                }
                auto [waitFut, cancelWait]   = NtEventRouter::instance().awaitUserStatus(iso, ctx, uid, 2500);
                v8::Local<v8::Value> args[2] = {V8Str(iso, uid), v8::Boolean::New(iso, forceRefresh)};
                const auto           res     = CallMethod(ctx, profSvc, "getStatus", args);
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, uid, userUin, cancelWait, waitFut = std::move(waitFut), p](
                                const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (const auto ok = CheckNtCallResult(iso, c, v, "getStatus"); !ok) {
                                if (ok.error().nativeCode == 160121004) {
                                    cancelWait(ok.error());
                                    p.resolve(UserStatusDetail{
                                            .uid       = uid,
                                            .uin       = userUin,
                                            .status    = 0,
                                            .extStatus = 0,
                                    });
                                    return;
                                }
                                if (ok.error().nativeCode != 3) {
                                    cancelWait(ok.error());
                                    p.reject(ok.error());
                                    return;
                                }
                            }
                            waitFut.then([uid, userUin, p](Expected<UserStatusDetail> evRes) mutable {
                                if (evRes) {
                                    auto st = std::move(*evRes);
                                    if (st.uin <= 0) {
                                        st.uin = userUin;
                                    }
                                    if (st.uid.empty()) {
                                        st.uid = uid;
                                    }
                                    p.resolve(std::move(st));
                                    return;
                                }
                                if (!NtSessionBridge::instance().executeOnJsThread(
                                            [uid, userUin, err = evRes.error(), p](
                                                    v8::Isolate* jsIso, const v8::Local<v8::Context> jsCtx) mutable {
                                                if (const auto ps =
                                                            ResolveKernelService(jsIso, jsCtx, "ProfileService");
                                                    !ps.IsEmpty()) {
                                                    const std::array     uids     = {uid};
                                                    v8::Local<v8::Value> sArgs[2] = {
                                                            V8Str(jsIso, "CloverCore"),
                                                            MakeV8StringArray(jsIso, jsCtx, uids),
                                                    };
                                                    if (const auto syncMap =
                                                                CallMethod(jsCtx, ps, "getStatusInfo", sArgs);
                                                        syncMap) {
                                                        if (const auto got =
                                                                    LookupV8MapOrObject(jsIso, jsCtx, *syncMap, uid);
                                                            !got.IsEmpty() && got->IsObject()) {
                                                            auto st = ParseUserStatusV8(
                                                                    jsIso, jsCtx, got.As<v8::Object>());
                                                            if (st.uin <= 0) {
                                                                st.uin = userUin;
                                                            }
                                                            if (st.uid.empty()) {
                                                                st.uid = uid;
                                                            }
                                                            p.resolve(std::move(st));
                                                            return;
                                                        }
                                                    }
                                                }
                                                p.reject(err);
                                            })) {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [cancelWait, p](const std::string& errStr) mutable {
                            const auto err =
                                    MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            cancelWait(err);
                            p.reject(err);
                        });
            });
}

auto OnlineStatusService::getOnlineFriendStatuses() const -> Async::Future<std::vector<UserStatusDetail>> {
    return CallKernel<std::vector<UserStatusDetail>>(
            "OnlineStatusService",
            "getOnlineFrdStatusInfos",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<UserStatusDetail> out;
                if (v->IsObject()) {
                    if (const auto list = GetProperty(c, v.As<v8::Object>(), "statusInfos"); list->IsArray()) {
                        const auto arr = list.As<v8::Array>();
                        out.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (arr->Get(c, i).ToLocal(&elem) && elem->IsObject()) {
                                out.push_back(ParseUserStatusV8(iso, c, elem.As<v8::Object>()));
                            }
                        }
                    }
                }
                return out;
            });
}

auto OnlineStatusService::setLikeStatus(const std::int64_t userUin,
                                        const std::int32_t businessType,
                                        const bool         like) const -> Async::Future<> {
    if (userUin <= 0) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    return CallKernelVoid("OnlineStatusService",
                          "setLikeStatus",
                          [userUin, businessType, like](v8::Isolate*                       iso,
                                                        const v8::Local<v8::Context>       ctx,
                                                        std::vector<v8::Local<v8::Value>>& args) {
                              const auto req   = v8::Object::New(iso);
                              const auto items = v8::Array::New(iso, like ? 1 : 0);
                              if (like) {
                                  const auto item = v8::Object::New(iso);
                                  SetPropertyInt(ctx, item, "likeType", 1);
                                  (void) items->Set(ctx, 0, item);
                              }
                              SetPropertyInt(ctx, req, "businessType", businessType > 0 ? businessType : 1);
                              SetPropertyStr(ctx, req, "uin", std::to_string(userUin));
                              SetProperty(ctx, req, "likeItems", items);
                              SetPropertyStr(ctx, req, "isCancel", like ? "0" : "1");
                              args.emplace_back(req);
                          });
}

} // namespace CloverNT::Nt
