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

auto SearchService::searchStranger(std::string keyword) const -> Async::Future<std::vector<SearchUserResult>> {
    if (keyword.empty()) {
        co_return std::vector<SearchUserResult>{};
    }
    const auto contextId = std::to_string(NextServiceSeq());
    auto       waitFut   = co_await NtSessionBridge::instance().runAsync<Async::Future<std::vector<SearchUserResult>>>(
            [keyword = std::move(keyword),
             contextId](v8::Isolate*                                                        iso,
                        const v8::Local<v8::Context>                                        ctx,
                        const Async::Promise<Async::Future<std::vector<SearchUserResult>>>& p) {
                const auto searchSvc = ResolveKernelService(iso, ctx, "SearchService");
                if (searchSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "SearchService unavailable"));
                    return;
                }
                auto [resFut, cancelWait] = NtEventRouter::instance().awaitStrangerSearch(iso, ctx, contextId, 8000);

                const auto searchInfo = v8::Object::New(iso);
                SetPropertyStr(ctx, searchInfo, "countryCode", "");
                SetPropertyStr(ctx, searchInfo, "keyWords", keyword);
                SetPropertyInt(ctx, searchInfo, "gender", 0);
                SetPropertyInt(ctx, searchInfo, "ageMin", 0);
                SetPropertyInt(ctx, searchInfo, "ageMax", 0);
                SetPropertyBool(ctx, searchInfo, "checkNick", true);

                const auto searchParams = v8::Object::New(iso);
                SetPropertyInt(ctx, searchParams, "business", 0);
                SetPropertyInt(ctx, searchParams, "pageSize", 20);
                SetProperty(ctx, searchParams, "businessMask", v8::Array::New(iso, 0));
                SetProperty(ctx, searchParams, "cookie", MakeV8Uint8Array(iso, {}));

                v8::Local<v8::Value> args[3] = {V8Str(iso, contextId), searchInfo, searchParams};
                auto                 callRes = CallMethod(ctx, searchSvc, "searchStranger", args);
                if (!callRes) {
                    cancelWait(callRes.error());
                    p.reject(callRes.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, cancelWait, p, resFut = std::move(resFut)](const v8::Local<v8::Context> c,
                                                                         const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "searchStranger"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(resFut));
                        },
                        [cancelWait, p](const std::string& err) mutable {
                            const auto e = MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err);
                            cancelWait(e);
                            p.reject(e);
                        });
            });
    if (!waitFut) {
        co_return Unexpected(waitFut.error());
    }
    co_return co_await std::move(*waitFut);
}

auto SearchService::searchGroup(std::string keyword) const -> Async::Future<std::vector<SearchGroupResult>> {
    if (keyword.empty()) {
        co_return std::vector<SearchGroupResult>{};
    }
    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::vector<SearchGroupResult>>>(
            [keyword = std::move(keyword)](v8::Isolate*                                                         iso,
                                           const v8::Local<v8::Context>                                         ctx,
                                           const Async::Promise<Async::Future<std::vector<SearchGroupResult>>>& p) {
                const auto searchSvc = ResolveKernelService(iso, ctx, "SearchService");
                if (searchSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "SearchService unavailable"));
                    return;
                }
                auto [resFut, cancelWait] = NtEventRouter::instance().awaitGroupSearch(iso, ctx, keyword, 8000);

                const auto searchInfo = v8::Object::New(iso);
                SetPropertyStr(ctx, searchInfo, "keyWords", keyword);
                SetPropertyInt(ctx, searchInfo, "version", 0);
                SetPropertyStr(ctx, searchInfo, "penetrate", "");
                SetPropertyInt(ctx, searchInfo, "groupNum", 20);
                SetPropertyBool(ctx, searchInfo, "exactSearch", false);

                v8::Local<v8::Value> args[1] = {searchInfo};
                auto                 callRes = CallMethod(ctx, searchSvc, "searchGroup", args);
                if (!callRes) {
                    cancelWait(callRes.error());
                    p.reject(callRes.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, cancelWait, p, resFut = std::move(resFut)](const v8::Local<v8::Context> c,
                                                                         const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "searchGroup"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(resFut));
                        },
                        [cancelWait, p](const std::string& err) mutable {
                            const auto e = MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err);
                            cancelWait(e);
                            p.reject(e);
                        });
            });
    if (!waitFut) {
        co_return Unexpected(waitFut.error());
    }
    co_return co_await std::move(*waitFut);
}

auto SearchService::searchLocalInfo(std::string keyword, const std::int32_t searchType) const
        -> Async::Future<std::string> {
    if (keyword.empty()) {
        co_return std::string{"{}"};
    }
    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::string>>(
            [keyword = std::move(keyword), searchType](v8::Isolate*                                      iso,
                                                       const v8::Local<v8::Context>                      ctx,
                                                       const Async::Promise<Async::Future<std::string>>& p) {
                const auto searchSvc = ResolveKernelService(iso, ctx, "SearchService");
                if (searchSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "SearchService unavailable"));
                    return;
                }
                NtEventRouter::instance().ensureServiceListenersAttached(iso, ctx);

                const std::int32_t effectiveType =
                        searchType > 0 ? searchType : 4; // 4 = kSearchLocalBusinessTypeDesktopAll
                v8::Local<v8::Value> args[2] = {V8Str(iso, keyword), v8::Integer::New(iso, effectiveType)};
                auto                 callRes = CallMethod(ctx, searchSvc, "searchLocalInfo", args);
                if (!callRes) {
                    p.reject(callRes.error());
                    return;
                }
                if ((*callRes)->IsNumber() || (*callRes)->IsBigInt()) {
                    const auto searchId = static_cast<std::uint32_t>(ToInt64(ctx, *callRes, 0));
                    if (searchId == 0) {
                        p.reject(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "searchLocalInfo returned invalid searchId"));
                        return;
                    }
                    p.resolve(NtEventRouter::instance()
                                      .awaitLocalInfoSearch(iso, ctx, searchId, effectiveType, 8000)
                                      .future);
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, effectiveType, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (v->IsNumber() || v->IsBigInt()) {
                                const auto searchId = static_cast<std::uint32_t>(ToInt64(c, v, 0));
                                if (searchId == 0) {
                                    p.reject(MakeError(ErrorCategory::General,
                                                       CommonErrorCode::OperationFailed,
                                                       "searchLocalInfo returned invalid searchId"));
                                    return;
                                }
                                p.resolve(NtEventRouter::instance()
                                                  .awaitLocalInfoSearch(iso, c, searchId, effectiveType, 8000)
                                                  .future);
                                return;
                            }
                            if (auto ok = CheckNtCallResult(iso, c, v, "searchLocalInfo"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            p.reject(MakeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               "searchLocalInfo did not return a searchId"));
                        },
                        [p](const std::string& err) mutable {
                            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!waitFut) {
        co_return Unexpected(waitFut.error());
    }
    co_return co_await std::move(*waitFut);
}

auto SearchService::clearSearchHistory() const -> Async::Future<> {
    return CallKernelVoid("SearchService",
                          "clearSearchHistory",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

} // namespace CloverNT::Nt
