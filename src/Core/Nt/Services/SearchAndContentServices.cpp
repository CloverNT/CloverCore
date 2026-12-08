#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>

#include <array>
#include <atomic>
#include <format>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto nextServiceSeq() noexcept -> std::int32_t {
        static std::atomic sSeq{10000};
        return sSeq.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] auto extractFirstNonEmptyProp(v8::Isolate*                                  isolate,
                                                const v8::Local<v8::Context>                  ctx,
                                                const v8::Local<v8::Object>                   obj,
                                                const std::initializer_list<std::string_view> keys) -> std::string {
        for (const auto k: keys) {
            const auto v = getProp(ctx, obj, k);
            if (!v.IsEmpty() && v->IsString()) {
                if (auto s = toUtf8(isolate, v); !s.empty()) {
                    return s;
                }
            }
        }
        return {};
    }

    [[nodiscard]] auto extractCollectionSummaryText(v8::Isolate*                 iso,
                                                    const v8::Local<v8::Context> ctx,
                                                    const v8::Local<v8::Object>  sm) -> std::string {
        if (const auto ts = getProp(ctx, sm, "textSummary"); ts->IsObject()) {
            if (auto s = extractFirstNonEmptyProp(iso, ctx, ts.As<v8::Object>(), {"brief"}); !s.empty()) {
                return s;
            }
        }
        if (const auto rms = getProp(ctx, sm, "richMediaSummary"); rms->IsObject()) {
            if (auto s = extractFirstNonEmptyProp(iso, ctx, rms.As<v8::Object>(), {"title", "brief", "subTitle"});
                !s.empty()) {
                return s;
            }
        }
        if (const auto ls = getProp(ctx, sm, "linkSummary"); ls->IsObject()) {
            if (auto s = extractFirstNonEmptyProp(iso, ctx, ls.As<v8::Object>(), {"title", "brief", "url"});
                !s.empty()) {
                return s;
            }
        }
        if (const auto fs = getProp(ctx, sm, "fileSummary"); fs->IsObject()) {
            if (const auto fi = getProp(ctx, fs.As<v8::Object>(), "fileInfo"); fi->IsObject()) {
                if (auto s = extractFirstNonEmptyProp(iso, ctx, fi.As<v8::Object>(), {"name"}); !s.empty()) {
                    return s;
                }
            }
        }
        if (const auto vs = getProp(ctx, sm, "videoSummary"); vs->IsObject()) {
            if (auto s = extractFirstNonEmptyProp(iso, ctx, vs.As<v8::Object>(), {"title"}); !s.empty()) {
                return s;
            }
        }
        if (const auto gs = getProp(ctx, sm, "gallerySummary"); gs->IsObject()) {
            if (auto s = extractFirstNonEmptyProp(iso, ctx, gs.As<v8::Object>(), {"notes"}); !s.empty()) {
                return s;
            }
        }
        if (const auto locs = getProp(ctx, sm, "locationSummary"); locs->IsObject()) {
            if (auto s = extractFirstNonEmptyProp(iso, ctx, locs.As<v8::Object>(), {"name", "address"}); !s.empty()) {
                return s;
            }
        }
        if (const auto as = getProp(ctx, sm, "audioSummary"); as->IsObject()) {
            if (auto s = extractFirstNonEmptyProp(iso, ctx, as.As<v8::Object>(), {"stt", "note"}); !s.empty()) {
                return s;
            }
        }
        return {};
    }

    [[nodiscard]] auto makeCollectionSearchInfo(v8::Isolate*                 iso,
                                                const v8::Local<v8::Context> ctx,
                                                const std::int32_t           category,
                                                const std::int32_t           count) -> v8::Local<v8::Object> {
        const auto searchInfo = v8::Object::New(iso);
        setPropBool(ctx, searchInfo, "forceFromDb", true);
        setPropBool(ctx, searchInfo, "forceSync", false);
        setPropStr(ctx, searchInfo, "timeStamp", "0");
        setPropInt(ctx, searchInfo, "category", category);
        setPropInt(ctx, searchInfo, "groupId", -1);
        setPropInt(ctx, searchInfo, "count", std::max(count, 50));
        setPropBool(ctx, searchInfo, "searchDown", true);
        setPropInt(ctx, searchInfo, "source", 0);
        return searchInfo;
    }

    [[nodiscard]] auto parseCollectionItems(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const v8::Local<v8::Value> val) -> std::vector<Nt::CollectionItemSummary> {
        std::vector<Nt::CollectionItemSummary> out;
        if (!val->IsObject()) {
            return out;
        }
        const auto sub = getProp(ctx, val.As<v8::Object>(), "collectionSearchList");
        if (!sub->IsObject()) {
            return out;
        }
        const auto arrVal = getProp(ctx, sub.As<v8::Object>(), "collectionItemList");
        if (!arrVal->IsArray()) {
            return out;
        }
        const auto arr = arrVal.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                continue;
            }
            const auto   io = item.As<v8::Object>();
            std::string  authorName;
            std::int64_t authorUin = 0;
            if (const auto au = getProp(ctx, io, "author"); au->IsObject()) {
                const auto ao = au.As<v8::Object>();
                authorUin     = toInt64(ctx, getProp(ctx, ao, "numId"));
                authorName    = toUtf8(iso, getProp(ctx, ao, "strId"));
                if (authorName.empty()) {
                    authorName = toUtf8(iso, getProp(ctx, ao, "groupName"));
                }
            }
            std::string summary;
            if (const auto sm = getProp(ctx, io, "summary"); sm->IsObject()) {
                summary = extractCollectionSummaryText(iso, ctx, sm.As<v8::Object>());
            }
            out.push_back(Nt::CollectionItemSummary{
                    .cid        = toUtf8(iso, getProp(ctx, io, "cid")),
                    .category   = toInt32(ctx, getProp(ctx, io, "category")),
                    .status     = toInt32(ctx, getProp(ctx, io, "status")),
                    .createTime = toInt64(ctx, getProp(ctx, io, "createTime")),
                    .modifyTime = toInt64(ctx, getProp(ctx, io, "modifyTime")),
                    .authorUin  = authorUin,
                    .authorName = std::move(authorName),
                    .summary    = std::move(summary),
            });
        }
        return out;
    }

    [[nodiscard]] auto parseFlashFileSetObj(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const v8::Local<v8::Object>  fo) -> Nt::FlashTransferFileSet {
        std::string shareLink;
        if (const auto si = getProp(ctx, fo, "shareInfo"); si->IsObject()) {
            shareLink = toUtf8(iso, getProp(ctx, si.As<v8::Object>(), "shareLink"));
        }
        return Nt::FlashTransferFileSet{
                .fileSetId      = toUtf8(iso, getProp(ctx, fo, "fileSetId")),
                .name           = toUtf8(iso, getProp(ctx, fo, "name")),
                .totalFileCount = toInt64(ctx, getProp(ctx, fo, "totalFileCount")),
                .totalFileSize  = toInt64(ctx, getProp(ctx, fo, "totalFileSize")),
                .createTime     = toInt64(ctx, getProp(ctx, fo, "createTime")),
                .expireTime     = toInt64(ctx, getProp(ctx, fo, "expireTime")),
                .shareLink      = std::move(shareLink),
                .status         = toInt32(ctx, getProp(ctx, fo, "status")),
        };
    }

    [[nodiscard]] auto makeAlbumReqTimeLine(v8::Isolate* iso, const v8::Local<v8::Context> ctx)
            -> v8::Local<v8::Object> {
        const auto reqTime = v8::Object::New(iso);
        setPropStr(ctx, reqTime, "request_invoke_time", "0");
        setPropStr(ctx, reqTime, "request_send_time", "0");
        setPropStr(ctx, reqTime, "response_recv_time", "0");
        setPropStr(ctx, reqTime, "response_callback_time", "0");
        return reqTime;
    }

} // namespace

auto NtEngineServiceBackend::searchStranger(std::string keyword) -> Async::Future<std::vector<Nt::SearchUserResult>> {
    if (keyword.empty()) {
        co_return std::vector<Nt::SearchUserResult>{};
    }
    const auto contextId = std::to_string(nextServiceSeq());
    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::vector<Nt::SearchUserResult>>>(
            [keyword = std::move(keyword),
             contextId](v8::Isolate*                                                            iso,
                        const v8::Local<v8::Context>                                            ctx,
                        const Async::Promise<Async::Future<std::vector<Nt::SearchUserResult>>>& p) {
                const auto searchSvc = resolveKernelService(iso, ctx, "SearchService");
                if (searchSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "SearchService unavailable"));
                    return;
                }
                auto resFut = NtEventRouter::instance().awaitStrangerSearch(iso, ctx, contextId, 8000);

                const auto searchInfo = v8::Object::New(iso);
                setPropStr(ctx, searchInfo, "countryCode", "");
                setPropStr(ctx, searchInfo, "keyWords", keyword);
                setPropInt(ctx, searchInfo, "gender", 0);
                setPropInt(ctx, searchInfo, "ageMin", 0);
                setPropInt(ctx, searchInfo, "ageMax", 0);
                setPropBool(ctx, searchInfo, "checkNick", true);

                const auto searchParams = v8::Object::New(iso);
                setPropInt(ctx, searchParams, "business", 0);
                setPropInt(ctx, searchParams, "pageSize", 20);
                setProp(ctx, searchParams, "businessMask", v8::Array::New(iso, 0));
                setProp(ctx, searchParams, "cookie", makeV8Uint8Array(iso, {}));

                v8::Local<v8::Value> args[3] = {v8Str(iso, contextId), searchInfo, searchParams};
                auto                 callRes = callMethod(ctx, searchSvc, "searchStranger", args);
                if (!callRes) {
                    NtEventRouter::instance().cancelStrangerSearch(contextId, callRes.error());
                    p.reject(callRes.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, contextId, p, resFut = std::move(resFut)](const v8::Local<v8::Context> c,
                                                                        const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "searchStranger"); !ok) {
                                NtEventRouter::instance().cancelStrangerSearch(contextId, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(resFut));
                        },
                        [contextId, p](const std::string& err) mutable {
                            const auto e = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err);
                            NtEventRouter::instance().cancelStrangerSearch(contextId, e);
                            p.reject(e);
                        });
            });
    if (!waitFut) {
        co_return unexpected(waitFut.error());
    }
    co_return co_await std::move(*waitFut);
}

auto NtEngineServiceBackend::searchGroup(std::string keyword) -> Async::Future<std::vector<Nt::SearchGroupResult>> {
    if (keyword.empty()) {
        co_return std::vector<Nt::SearchGroupResult>{};
    }
    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::vector<Nt::SearchGroupResult>>>(
            [keyword = std::move(keyword)](v8::Isolate*                                                             iso,
                                           const v8::Local<v8::Context>                                             ctx,
                                           const Async::Promise<Async::Future<std::vector<Nt::SearchGroupResult>>>& p) {
                const auto searchSvc = resolveKernelService(iso, ctx, "SearchService");
                if (searchSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "SearchService unavailable"));
                    return;
                }
                auto resFut = NtEventRouter::instance().awaitGroupSearch(iso, ctx, 8000);

                const auto searchInfo = v8::Object::New(iso);
                setPropStr(ctx, searchInfo, "keyWords", keyword);
                setPropInt(ctx, searchInfo, "version", 0);
                setPropStr(ctx, searchInfo, "penetrate", "");
                setPropInt(ctx, searchInfo, "groupNum", 20);
                setPropBool(ctx, searchInfo, "exactSearch", false);

                v8::Local<v8::Value> args[1] = {searchInfo};
                auto                 callRes = callMethod(ctx, searchSvc, "searchGroup", args);
                if (!callRes) {
                    NtEventRouter::instance().cancelGroupSearch(callRes.error());
                    p.reject(callRes.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, p, resFut = std::move(resFut)](const v8::Local<v8::Context> c,
                                                             const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "searchGroup"); !ok) {
                                NtEventRouter::instance().cancelGroupSearch(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(resFut));
                        },
                        [p](const std::string& err) mutable {
                            const auto e = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err);
                            NtEventRouter::instance().cancelGroupSearch(e);
                            p.reject(e);
                        });
            });
    if (!waitFut) {
        co_return unexpected(waitFut.error());
    }
    co_return co_await std::move(*waitFut);
}

auto NtEngineServiceBackend::searchLocalInfo(std::string keyword, const std::int32_t searchType)
        -> Async::Future<std::string> {
    if (keyword.empty()) {
        co_return std::string{"{}"};
    }
    auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::string>>(
            [keyword = std::move(keyword), searchType](v8::Isolate*                                      iso,
                                                       const v8::Local<v8::Context>                      ctx,
                                                       const Async::Promise<Async::Future<std::string>>& p) {
                const auto searchSvc = resolveKernelService(iso, ctx, "SearchService");
                if (searchSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "SearchService unavailable"));
                    return;
                }
                auto resFut = NtEventRouter::instance().awaitLocalInfoSearch(iso, ctx, 8000);

                const std::int32_t effectiveType =
                        searchType > 0 ? searchType : 4; // 4 = kSearchLocalBusinessTypeDesktopAll
                v8::Local<v8::Value> args[2] = {v8Str(iso, keyword), v8::Integer::New(iso, effectiveType)};
                auto                 callRes = callMethod(ctx, searchSvc, "searchLocalInfo", args);
                if (!callRes) {
                    NtEventRouter::instance().cancelLocalInfoSearch(callRes.error());
                    p.reject(callRes.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, p, resFut = std::move(resFut)](const v8::Local<v8::Context> c,
                                                             const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "searchLocalInfo"); !ok) {
                                NtEventRouter::instance().cancelLocalInfoSearch(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(resFut));
                        },
                        [p](const std::string& err) mutable {
                            const auto e = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err);
                            NtEventRouter::instance().cancelLocalInfoSearch(e);
                            p.reject(e);
                        });
            });
    if (!waitFut) {
        co_return unexpected(waitFut.error());
    }
    co_return co_await std::move(*waitFut);
}

auto NtEngineServiceBackend::clearSearchHistory() -> Async::Future<void> {
    return callKernelVoid("SearchService",
                          "clearSearchHistory",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto NtEngineServiceBackend::getCollectionList(const std::int32_t category, const std::int32_t count)
        -> Async::Future<std::vector<Nt::CollectionItemSummary>> {
    return callKernel<std::vector<Nt::CollectionItemSummary>>(
            "CollectionService",
            "getCollectionItemList",
            [category,
             count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeCollectionSearchInfo(iso, ctx, category, count));
            },
            [count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                auto out = parseCollectionItems(iso, ctx, val);
                if (count > 0 && out.size() > static_cast<std::size_t>(count)) {
                    out.resize(static_cast<std::size_t>(count));
                }
                return out;
            });
}

auto NtEngineServiceBackend::createTextCollection(std::string text) -> Async::Future<std::string> {
    if (text.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty collection text"));
    }
    const auto self    = NtStore::instance().getSelfAccount();
    auto       waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::string>>(
            [text = std::move(text), self](v8::Isolate*                                      iso,
                                           const v8::Local<v8::Context>                      ctx,
                                           const Async::Promise<Async::Future<std::string>>& p) {
                const auto collSvc = resolveKernelService(iso, ctx, "CollectionService");
                if (collSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "CollectionService unavailable"));
                    return;
                }
                auto cidFut = NtEventRouter::instance().awaitCollectionCreated(iso, ctx, 8000);

                const auto nowStr = std::to_string(nowEpochMillis());
                const auto author = v8::Object::New(iso);
                setPropInt(ctx, author, "type", 1);
                setPropStr(ctx, author, "numId", std::to_string(self.uin));
                setPropStr(ctx, author, "strId", self.nickname);
                setPropStr(ctx, author, "groupId", "0");
                setPropStr(ctx, author, "groupName", "");
                setPropStr(ctx, author, "uid", self.uid);

                const auto commInfo = v8::Object::New(iso);
                setPropInt(ctx, commInfo, "bid", 1);
                setPropInt(ctx, commInfo, "category", 2);
                setProp(ctx, commInfo, "author", author);
                setPropStr(ctx, commInfo, "createTime", nowStr);
                setPropStr(ctx, commInfo, "sequence", nowStr);
                setPropStr(ctx, commInfo, "bizkey", "");
                setProp(ctx, commInfo, "bizDataList", v8::Array::New(iso, 0));
                setPropStr(ctx, commInfo, "shareUrl", "");
                setPropInt(ctx, commInfo, "appId", 0);
                setPropInt(ctx, commInfo, "customGroupId", 0);
                setPropStr(ctx, commInfo, "modifyTime", "0");
                setPropStr(ctx, commInfo, "qzoneUgcKey", "");

                const auto richSummary = v8::Object::New(iso);
                setPropStr(ctx, richSummary, "originalUri", "");
                setPropStr(ctx, richSummary, "publisher", "");
                setPropInt(ctx, richSummary, "richMediaVersion", 0);
                setPropStr(ctx, richSummary, "subTitle", "");
                setPropStr(ctx, richSummary, "title", "");
                setPropStr(ctx, richSummary, "brief", text);
                setProp(ctx, richSummary, "picList", v8::Array::New(iso, 0));
                setPropInt(ctx, richSummary, "contentType", 1);

                const auto richContent = v8::Object::New(iso);
                setPropStr(ctx, richContent, "rawData", text);
                setProp(ctx, richContent, "bizDataList", v8::Array::New(iso, 0));
                setProp(ctx, richContent, "picList", v8::Array::New(iso, 0));
                setProp(ctx, richContent, "fileList", v8::Array::New(iso, 0));

                const auto req = v8::Object::New(iso);
                setProp(ctx, req, "commInfo", commInfo);
                setProp(ctx, req, "richMediaSummary", richSummary);
                setProp(ctx, req, "richMediaContent", richContent);
                setPropBool(ctx, req, "need_share_url", false);

                v8::Local<v8::Value> args[1] = {req};
                auto                 callRes = callMethod(ctx, collSvc, "createNewCollectionItem", args);
                if (!callRes) {
                    NtEventRouter::instance().cancelCollectionCreated(callRes.error());
                    p.reject(callRes.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, p, cidFut = std::move(cidFut)](const v8::Local<v8::Context> c,
                                                             const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "createNewCollectionItem"); !ok) {
                                NtEventRouter::instance().cancelCollectionCreated(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(cidFut));
                        },
                        [p](const std::string& err) mutable {
                            const auto e = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err);
                            NtEventRouter::instance().cancelCollectionCreated(e);
                            p.reject(e);
                        });
            });
    if (!waitFut) {
        co_return unexpected(waitFut.error());
    }
    co_return co_await std::move(*waitFut);
}

auto NtEngineServiceBackend::deleteCollections(std::vector<std::string> cidList) -> Async::Future<void> {
    if (cidList.empty()) {
        return Async::Future<void>::resolved();
    }
    return callKernelVoid("CollectionService",
                          "deleteCollectionItemList",
                          [cidList = std::move(cidList)](v8::Isolate*                       iso,
                                                         const v8::Local<v8::Context>       ctx,
                                                         std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8StringArray(iso, ctx, cidList));
                          });
}

auto NtEngineServiceBackend::searchCollections(std::string keyword)
        -> Async::Future<std::vector<Nt::CollectionItemSummary>> {
    return callKernel<std::vector<Nt::CollectionItemSummary>>(
            "CollectionService",
            "searchCollectionItemList",
            [keyword = std::move(keyword)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, keyword));
                args.emplace_back(makeCollectionSearchInfo(iso, ctx, 0, 50));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseCollectionItems(iso, ctx, val);
            });
}

auto NtEngineServiceBackend::getGroupAlbums(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupAlbumInfo>> {
    const auto seq = nextServiceSeq();
    return callKernel<std::vector<Nt::GroupAlbumInfo>>(
            "AlbumService",
            "getAlbumList",
            [groupId,
             seq](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "qun_id", std::to_string(groupId));
                setPropStr(ctx, req, "attach_info", "");
                setPropInt(ctx, req, "seq", seq);
                setProp(ctx, req, "request_time_line", makeAlbumReqTimeLine(iso, ctx));
                setPropBool(ctx, req, "enable_cache", false);
                setPropBool(ctx, req, "can_read_cache", false);
                args.emplace_back(req);
            },
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::GroupAlbumInfo> out;
                if (!val->IsObject()) {
                    return out;
                }
                const auto rsp = getProp(ctx, val.As<v8::Object>(), "response");
                if (!rsp->IsObject()) {
                    return out;
                }
                if (const auto arrVal = getProp(ctx, rsp.As<v8::Object>(), "album_list"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                            continue;
                        }
                        const auto  ao = item.As<v8::Object>();
                        std::string coverUrl;
                        if (const auto cov = getProp(ctx, ao, "cover"); cov->IsObject()) {
                            const auto covObj = cov.As<v8::Object>();
                            if (const auto img = getProp(ctx, covObj, "image"); img->IsObject()) {
                                if (const auto dUrl = getProp(ctx, img.As<v8::Object>(), "default_url");
                                    dUrl->IsObject()) {
                                    coverUrl = toUtf8(iso, getProp(ctx, dUrl.As<v8::Object>(), "url"));
                                }
                            }
                            if (coverUrl.empty()) {
                                if (const auto vid = getProp(ctx, covObj, "video"); vid->IsObject()) {
                                    if (const auto vCov = getProp(ctx, vid.As<v8::Object>(), "cover");
                                        vCov->IsObject()) {
                                        if (const auto dUrl = getProp(ctx, vCov.As<v8::Object>(), "default_url");
                                            dUrl->IsObject()) {
                                            coverUrl = toUtf8(iso, getProp(ctx, dUrl.As<v8::Object>(), "url"));
                                        }
                                    }
                                }
                            }
                        }
                        out.push_back(Nt::GroupAlbumInfo{
                                .albumId         = toUtf8(iso, getProp(ctx, ao, "album_id")),
                                .groupId         = groupId,
                                .name            = toUtf8(iso, getProp(ctx, ao, "name")),
                                .desc            = toUtf8(iso, getProp(ctx, ao, "desc")),
                                .createTime      = toInt64(ctx, getProp(ctx, ao, "create_time")),
                                .updateTime      = toInt64(ctx, getProp(ctx, ao, "modify_time")),
                                .totalMediaCount = toInt32(ctx, getProp(ctx, ao, "upload_number")),
                                .coverUrl        = std::move(coverUrl),
                        });
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::createGroupAlbum(const std::int64_t groupId, std::string name, std::string desc)
        -> Async::Future<std::string> {
    const auto seq = nextServiceSeq();
    return callKernel<std::string>(
            "AlbumService",
            "addAlbum",
            [groupId, seq, name = std::move(name), desc = std::move(desc)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto albumInfo = v8::Object::New(iso);
                setPropStr(ctx, albumInfo, "album_id", "");
                setPropStr(ctx, albumInfo, "owner", std::to_string(groupId));
                setPropStr(ctx, albumInfo, "name", name);
                setPropStr(ctx, albumInfo, "desc", desc);
                setPropStr(ctx, albumInfo, "create_time", "0");
                setPropStr(ctx, albumInfo, "modify_time", "0");
                setPropStr(ctx, albumInfo, "last_upload_time", "0");
                setPropInt(ctx, albumInfo, "upload_number", 0);
                setPropInt(ctx, albumInfo, "bitmap", 0);
                setPropInt(ctx, albumInfo, "top_flag", 0);
                setPropInt(ctx, albumInfo, "busi_type", 0);
                setPropInt(ctx, albumInfo, "sort_type", 0);
                setPropBool(ctx, albumInfo, "allow_share", true);
                setPropBool(ctx, albumInfo, "is_subscribe", false);
                setProp(ctx, albumInfo, "cover", v8::Object::New(iso));
                setProp(ctx, albumInfo, "creator", v8::Object::New(iso));
                setProp(ctx, albumInfo, "like_info", v8::Object::New(iso));
                setProp(ctx, albumInfo, "comment_info", v8::Object::New(iso));
                const auto perm = v8::Object::New(iso);
                setPropInt(ctx, perm, "permission_type", 1);
                setProp(ctx, albumInfo, "permission", perm);
                args.emplace_back(v8::Integer::New(iso, seq));
                args.emplace_back(albumInfo);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> Expected<std::string> {
                if (val->IsObject()) {
                    if (const auto ai = getProp(ctx, val.As<v8::Object>(), "album_info"); ai->IsObject()) {
                        if (auto id = toUtf8(iso, getProp(ctx, ai.As<v8::Object>(), "album_id")); !id.empty()) {
                            return id;
                        }
                    }
                }
                return unexpected(
                        makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "addAlbum returned no id"));
            });
}

auto NtEngineServiceBackend::deleteGroupAlbum(const std::int64_t groupId, std::string albumId) -> Async::Future<void> {
    const auto seq = nextServiceSeq();
    return callKernelVoid("AlbumService",
                          "deleteAlbum",
                          [seq, groupId, albumId = std::move(albumId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Integer::New(iso, seq));
                              args.emplace_back(v8Str(iso, std::to_string(groupId)));
                              args.emplace_back(v8Str(iso, albumId));
                          });
}

auto NtEngineServiceBackend::getGroupAlbumMedias(const std::int64_t groupId, std::string albumId)
        -> Async::Future<std::vector<Nt::GroupAlbumMediaInfo>> {
    const auto seq = nextServiceSeq();
    return callKernel<std::vector<Nt::GroupAlbumMediaInfo>>(
            "AlbumService",
            "getMediaList",
            [seq, groupId, albumId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "seq", seq);
                setPropStr(ctx, req, "qun_id", std::to_string(groupId));
                setPropStr(ctx, req, "album_id", albumId);
                setPropStr(ctx, req, "lloc", "");
                setPropStr(ctx, req, "batch_id", "");
                setPropStr(ctx, req, "attach_info", "");
                setPropInt(ctx, req, "download_status", 0);
                setPropBool(ctx, req, "need_downloaded_mask", false);
                setProp(ctx, req, "request_time_line", makeAlbumReqTimeLine(iso, ctx));
                args.emplace_back(req);
            },
            [albumId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::GroupAlbumMediaInfo> out;
                if (!val->IsObject()) {
                    return out;
                }
                const auto rsp = getProp(ctx, val.As<v8::Object>(), "response");
                if (!rsp->IsObject()) {
                    return out;
                }
                if (const auto arrVal = getProp(ctx, rsp.As<v8::Object>(), "media_list"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                            continue;
                        }
                        const auto   mo        = item.As<v8::Object>();
                        const auto   mediaType = toInt32(ctx, getProp(ctx, mo, "type"));
                        std::string  lloc;
                        std::string  url;
                        std::int32_t w = 0;
                        std::int32_t h = 0;

                        if (mediaType == 1) {
                            if (const auto vid = getProp(ctx, mo, "video"); vid->IsObject()) {
                                const auto vo = vid.As<v8::Object>();
                                url           = toUtf8(iso, getProp(ctx, vo, "url"));
                                w             = toInt32(ctx, getProp(ctx, vo, "width"));
                                h             = toInt32(ctx, getProp(ctx, vo, "height"));
                                if (const auto cov = getProp(ctx, vo, "cover"); cov->IsObject()) {
                                    const auto co = cov.As<v8::Object>();
                                    lloc          = toUtf8(iso, getProp(ctx, co, "lloc"));
                                    if (const auto dUrl = getProp(ctx, co, "default_url"); dUrl->IsObject()) {
                                        const auto uo = dUrl.As<v8::Object>();
                                        if (url.empty()) {
                                            url = toUtf8(iso, getProp(ctx, uo, "url"));
                                        }
                                        if (w <= 0) {
                                            w = toInt32(ctx, getProp(ctx, uo, "width"));
                                        }
                                        if (h <= 0) {
                                            h = toInt32(ctx, getProp(ctx, uo, "height"));
                                        }
                                    }
                                }
                                if (lloc.empty()) {
                                    lloc = toUtf8(iso, getProp(ctx, vo, "id"));
                                }
                            }
                        }
                        if (lloc.empty() && url.empty()) {
                            if (const auto img = getProp(ctx, mo, "image"); img->IsObject()) {
                                const auto io = img.As<v8::Object>();
                                lloc          = toUtf8(iso, getProp(ctx, io, "lloc"));
                                if (const auto dUrl = getProp(ctx, io, "default_url"); dUrl->IsObject()) {
                                    const auto uo = dUrl.As<v8::Object>();
                                    url           = toUtf8(iso, getProp(ctx, uo, "url"));
                                    w             = toInt32(ctx, getProp(ctx, uo, "width"));
                                    h             = toInt32(ctx, getProp(ctx, uo, "height"));
                                }
                            }
                        }

                        std::int64_t uploaderUin = 0;
                        if (const auto uu = getProp(ctx, mo, "upload_user"); uu->IsObject()) {
                            uploaderUin = toInt64(ctx, getProp(ctx, uu.As<v8::Object>(), "uin"));
                        }

                        out.push_back(Nt::GroupAlbumMediaInfo{
                                .lloc        = std::move(lloc),
                                .albumId     = albumId,
                                .batchId     = toUtf8(iso, getProp(ctx, mo, "batch_id")),
                                .mediaType   = mediaType,
                                .url         = std::move(url),
                                .width       = w,
                                .height      = h,
                                .uploadTime  = toInt64(ctx, getProp(ctx, mo, "upload_time")),
                                .uploaderUin = uploaderUin,
                        });
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::quoteMessageToGroupAlbum(const std::int64_t groupId,
                                                      std::string        albumId,
                                                      std::string        msgId) -> Async::Future<void> {
    if (groupId <= 0 || albumId.empty() || msgId.empty()) {
        throw std::runtime_error("Invalid arguments for quoteMessageToGroupAlbum");
    }
    const auto peer  = Nt::Peer::groupPeer(std::to_string(groupId));
    auto       elems = NtStore::instance().lookupMediaElementsByMsgId(msgId);
    if (elems.empty()) {
        (void) co_await getMessage(peer, msgId);
        elems = NtStore::instance().lookupMediaElementsByMsgId(msgId);
    }

    std::vector<StoredMediaElement> mediaUnits;
    for (auto& el: elems) {
        if ((el.elementType == 2 || el.elementType == 5) && (!el.fileUuid.empty() || !el.md5.empty())) {
            mediaUnits.push_back(std::move(el));
        }
    }
    if (mediaUnits.empty()) {
        throw std::runtime_error("No image or video elements found in message for quoteMessageToGroupAlbum");
    }

    std::int64_t senderUin = 0;
    if (const auto msgRef = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
        senderUin = msgRef->senderUin;
    }
    if (senderUin <= 0) {
        senderUin = NtStore::instance().getSelfAccount().uin;
    }

    const auto seq = nextServiceSeq();
    if (auto r = co_await callKernelVoid(
                "AlbumService",
                "quoteToQunAlbum",
                [seq, groupId, albumId = std::move(albumId), mediaUnits = std::move(mediaUnits), senderUin](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto unitsArr = v8::Array::New(iso, static_cast<int>(mediaUnits.size()));
                    for (std::uint32_t i = 0; i < mediaUnits.size(); ++i) {
                        const auto& mu = mediaUnits[i];
                        const auto  u  = v8::Object::New(iso);
                        setPropStr(ctx, u, "media_id", !mu.fileUuid.empty() ? mu.fileUuid : mu.md5);
                        setPropStr(ctx, u, "media_md5", mu.md5);
                        setPropStr(ctx, u, "media_size", std::to_string(mu.fileSize));
                        setPropInt(ctx, u, "media_type", mu.elementType == 5 ? 1 : 0);
                        setPropStr(ctx, u, "uin", std::to_string(senderUin));
                        setPropStr(ctx, u, "ditto_uin", "");
                        setPropStr(ctx, u, "sha1", mu.extraKey);
                        setPropStr(ctx, u, "media_name", mu.fileName);
                        setPropInt(ctx, u, "store_id", 1);
                        setPropInt(ctx, u, "width", mu.width);
                        setPropInt(ctx, u, "height", mu.height);
                        setPropInt(ctx, u, "duration", mu.duration);
                        (void) unitsArr->Set(ctx, i, u);
                    }

                    const auto req = v8::Object::New(iso);
                    setPropInt(ctx, req, "seq", seq);
                    setProp(ctx, req, "request_time_line", makeAlbumReqTimeLine(iso, ctx));
                    setPropStr(ctx, req, "qun_id", std::to_string(groupId));
                    setPropStr(ctx, req, "album_id", albumId);
                    setPropStr(ctx, req, "batch_id", "0");
                    setProp(ctx, req, "units", unitsArr);
                    setPropInt(ctx, req, "from", 1);
                    args.emplace_back(req);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::getFileAssistantItems(const std::int32_t count)
        -> Async::Future<std::vector<Nt::FileAssistantItem>> {
    return callKernel<std::vector<Nt::FileAssistantItem>>(
            "FileAssistantService",
            "genericQueryFileAssistant",
            [count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto params = v8::Object::New(iso);
                setProp(ctx, params, "elemId", v8::Array::New(iso, 0));
                setProp(ctx, params, "uuid", v8::Array::New(iso, 0));
                setProp(ctx, params, "weiyunUuid", v8::Array::New(iso, 0));
                setProp(ctx, params, "source", v8::Array::New(iso, 0));
                setProp(ctx, params, "zipRelativeId", v8::Array::New(iso, 0));
                setProp(ctx, params, "jobId", v8::Array::New(iso, 0));
                setProp(ctx, params, "peerUin", v8::Array::New(iso, 0));
                setProp(ctx, params, "fileTime", v8::Array::New(iso, 0));
                setProp(ctx, params, "msgSeq", v8::Array::New(iso, 0));
                setPropStr(ctx, params, "maxTime", "0");
                const auto rangeArr = v8::Array::New(iso, 2);
                (void) rangeArr->Set(ctx, 0, v8::Integer::New(iso, 0));
                (void) rangeArr->Set(ctx, 1, v8::Integer::New(iso, count > 0 ? count : 50));
                setProp(ctx, params, "range", rangeArr);
                setPropBool(ctx, params, "orderByTimeASC", false);
                setPropBool(ctx, params, "orderByFileAssistantIdASC", false);
                args.emplace_back(params);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::FileAssistantItem> out;
                if (!val->IsObject()) {
                    return out;
                }
                if (const auto arrVal = getProp(ctx, val.As<v8::Object>(), "modelList"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                            continue;
                        }
                        const auto fo = item.As<v8::Object>();
                        out.push_back(Nt::FileAssistantItem{
                                .id          = toUtf8(iso, getProp(ctx, fo, "id")),
                                .fileName    = toUtf8(iso, getProp(ctx, fo, "fileName")),
                                .filePath    = toUtf8(iso, getProp(ctx, fo, "filePath")),
                                .fileSize    = toInt64(ctx, getProp(ctx, fo, "fileSize")),
                                .fileStatus  = toInt32(ctx, getProp(ctx, fo, "fileStatus")),
                                .progress    = toInt32(ctx, getProp(ctx, fo, "progress")),
                                .sessionTime = toInt64(ctx, getProp(ctx, fo, "fileTime")),
                                .thumbPath   = toUtf8(iso, getProp(ctx, fo, "thumbPath")),
                        });
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::downloadFileAssistantItems(std::vector<std::string> fileIds) -> Async::Future<void> {
    return callKernelVoid("FileAssistantService",
                          "downloadFile",
                          [fileIds = std::move(fileIds)](v8::Isolate*                       iso,
                                                         const v8::Local<v8::Context>       ctx,
                                                         std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8StringArray(iso, ctx, fileIds));
                          });
}

auto NtEngineServiceBackend::deleteFileAssistantItems(std::vector<std::string> fileIds) -> Async::Future<void> {
    return callKernelVoid("FileAssistantService",
                          "deleteFile",
                          [fileIds = std::move(fileIds)](v8::Isolate*                       iso,
                                                         const v8::Local<v8::Context>       ctx,
                                                         std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(makeV8StringArray(iso, ctx, fileIds));
                          });
}

auto NtEngineServiceBackend::cancelFileAssistantAction(std::string fileId) -> Async::Future<void> {
    return callKernelVoid("FileAssistantService",
                          "cancelFileAction",
                          [fileId = std::move(fileId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, fileId));
                          });
}

auto NtEngineServiceBackend::saveFileAssistantItemAs(std::string fileId, std::string targetDir) -> Async::Future<void> {
    return callKernelVoid(
            "FileAssistantService",
            "saveAs",
            [fileId = std::move(fileId), targetDir = std::move(targetDir)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array ids = {fileId};
                args.emplace_back(makeV8StringArray(iso, ctx, ids));
                args.emplace_back(v8Str(iso, targetDir));
            });
}

auto NtEngineServiceBackend::getFlashTransferList(const std::int32_t sceneType)
        -> Async::Future<std::vector<Nt::FlashTransferFileSet>> {
    const auto seq = nextServiceSeq();
    return callKernel<std::vector<Nt::FlashTransferFileSet>>(
            "FlashTransferService",
            "getFileSetList",
            [seq,
             sceneType](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "seq", seq);
                setPropInt(ctx, req, "listType", sceneType);
                setProp(ctx, req, "paginationInfo", makeV8Uint8Array(iso, {}));
                setPropInt(ctx, req, "limit", 50);
                setPropBool(ctx, req, "isUseCache", false);
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::FlashTransferFileSet> out;
                if (!val->IsObject()) {
                    return out;
                }
                auto root = val.As<v8::Object>();
                if (const auto rsp = getProp(ctx, root, "rsp"); rsp->IsObject()) {
                    root = rsp.As<v8::Object>();
                }
                if (const auto arrVal = getProp(ctx, root, "fileSetList"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (arr->Get(ctx, i).ToLocal(&item) && item->IsObject()) {
                            out.push_back(parseFlashFileSetObj(iso, ctx, item.As<v8::Object>()));
                        }
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::getFlashTransferInfo(std::string fileSetId)
        -> Async::Future<std::optional<Nt::FlashTransferFileSet>> {
    if (fileSetId.empty()) {
        co_return std::nullopt;
    }
    co_return co_await callKernel<std::optional<Nt::FlashTransferFileSet>>(
            "FlashTransferService",
            "getFileSet",
            [fileSetId = std::move(fileSetId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "seq", nextServiceSeq());
                setPropStr(ctx, req, "fileSetId", fileSetId);
                setPropBool(ctx, req, "isUseCache", false);
                setPropBool(ctx, req, "isNoReqSvr", false);
                setPropInt(ctx, req, "sceneType", 1);
                setPropBool(ctx, req, "forceNoReqSvrWhenLocalNoFound", false);
                args.emplace_back(req);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> std::optional<Nt::FlashTransferFileSet> {
                if (!val->IsObject()) {
                    return std::nullopt;
                }
                if (const auto fs = getProp(ctx, val.As<v8::Object>(), "fileSet"); fs->IsObject()) {
                    if (auto parsed = parseFlashFileSetObj(iso, ctx, fs.As<v8::Object>()); !parsed.fileSetId.empty()) {
                        return parsed;
                    }
                }
                return std::nullopt;
            });
}

auto NtEngineServiceBackend::getFlashTransferShareLink(std::string fileSetId) -> Async::Future<std::string> {
    return callKernel<std::string>(
            "FlashTransferService",
            "getShareLinkReq",
            [fileSetId = std::move(fileSetId)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, fileSetId));
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> Expected<std::string> {
                if (val->IsObject()) {
                    if (auto link = toUtf8(iso, getProp(ctx, val.As<v8::Object>(), "shareLink")); !link.empty()) {
                        return link;
                    }
                }
                return unexpected(
                        makeError(ErrorCategory::General, CommonErrorCode::NotFound, "flash transfer shareLink empty"));
            });
}

auto NtEngineServiceBackend::startFlashTransferDownload(std::string fileSetId, const std::int32_t sceneType)
        -> Async::Future<void> {
    return callKernelVoid("FlashTransferService",
                          "startFileSetDownload",
                          [fileSetId = std::move(fileSetId), sceneType](v8::Isolate*                       iso,
                                                                        const v8::Local<v8::Context>       ctx,
                                                                        std::vector<v8::Local<v8::Value>>& args) {
                              const auto option = v8::Object::New(iso);
                              setPropBool(ctx, option, "isIncludeCompressInnerFiles", false);
                              args.emplace_back(v8Str(iso, fileSetId));
                              args.emplace_back(v8::Integer::New(iso, sceneType));
                              args.emplace_back(option);
                          });
}

} // namespace CloverNT::Core::NtEngine
