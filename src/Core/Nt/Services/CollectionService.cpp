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

    [[nodiscard]] auto ExtractFirstNonEmptyProp(v8::Isolate*                                  isolate,
                                                const v8::Local<v8::Context>                  ctx,
                                                const v8::Local<v8::Object>                   obj,
                                                const std::initializer_list<std::string_view> keys) -> std::string {
        for (const auto k: keys) {
            const auto v = GetProperty(ctx, obj, k);
            if (!v.IsEmpty() && v->IsString()) {
                if (auto s = ToUtf8(isolate, v); !s.empty()) {
                    return s;
                }
            }
        }
        return {};
    }

    [[nodiscard]] auto ExtractCollectionSummaryText(v8::Isolate*                 iso,
                                                    const v8::Local<v8::Context> ctx,
                                                    const v8::Local<v8::Object>  sm) -> std::string {
        if (const auto ts = GetProperty(ctx, sm, "textSummary"); ts->IsObject()) {
            if (auto s = ExtractFirstNonEmptyProp(iso, ctx, ts.As<v8::Object>(), {"brief"}); !s.empty()) {
                return s;
            }
        }
        if (const auto rms = GetProperty(ctx, sm, "richMediaSummary"); rms->IsObject()) {
            if (auto s = ExtractFirstNonEmptyProp(iso, ctx, rms.As<v8::Object>(), {"title", "brief", "subTitle"});
                !s.empty()) {
                return s;
            }
        }
        if (const auto ls = GetProperty(ctx, sm, "linkSummary"); ls->IsObject()) {
            if (auto s = ExtractFirstNonEmptyProp(iso, ctx, ls.As<v8::Object>(), {"title", "brief", "url"});
                !s.empty()) {
                return s;
            }
        }
        if (const auto fs = GetProperty(ctx, sm, "fileSummary"); fs->IsObject()) {
            if (const auto fi = GetProperty(ctx, fs.As<v8::Object>(), "fileInfo"); fi->IsObject()) {
                if (auto s = ExtractFirstNonEmptyProp(iso, ctx, fi.As<v8::Object>(), {"name"}); !s.empty()) {
                    return s;
                }
            }
        }
        if (const auto vs = GetProperty(ctx, sm, "videoSummary"); vs->IsObject()) {
            if (auto s = ExtractFirstNonEmptyProp(iso, ctx, vs.As<v8::Object>(), {"title"}); !s.empty()) {
                return s;
            }
        }
        if (const auto gs = GetProperty(ctx, sm, "gallerySummary"); gs->IsObject()) {
            if (auto s = ExtractFirstNonEmptyProp(iso, ctx, gs.As<v8::Object>(), {"notes"}); !s.empty()) {
                return s;
            }
        }
        if (const auto locs = GetProperty(ctx, sm, "locationSummary"); locs->IsObject()) {
            if (auto s = ExtractFirstNonEmptyProp(iso, ctx, locs.As<v8::Object>(), {"name", "address"}); !s.empty()) {
                return s;
            }
        }
        if (const auto as = GetProperty(ctx, sm, "audioSummary"); as->IsObject()) {
            if (auto s = ExtractFirstNonEmptyProp(iso, ctx, as.As<v8::Object>(), {"stt", "note"}); !s.empty()) {
                return s;
            }
        }
        return {};
    }

    [[nodiscard]] auto MakeCollectionSearchInfo(v8::Isolate*                 iso,
                                                const v8::Local<v8::Context> ctx,
                                                const std::int32_t           category,
                                                const std::int32_t           count) -> v8::Local<v8::Object> {
        const auto searchInfo = v8::Object::New(iso);
        SetPropertyBool(ctx, searchInfo, "forceFromDb", true);
        SetPropertyBool(ctx, searchInfo, "forceSync", false);
        SetPropertyStr(ctx, searchInfo, "timeStamp", "0");
        SetPropertyInt(ctx, searchInfo, "category", category);
        SetPropertyInt(ctx, searchInfo, "groupId", -1);
        SetPropertyInt(ctx, searchInfo, "count", std::max(count, 50));
        SetPropertyBool(ctx, searchInfo, "searchDown", true);
        SetPropertyInt(ctx, searchInfo, "source", 0);
        return searchInfo;
    }

    [[nodiscard]] auto ParseCollectionItems(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const v8::Local<v8::Value>   val) -> std::vector<CollectionItemSummary> {
        std::vector<CloverNT::Nt::CollectionItemSummary> out;
        if (!val->IsObject()) {
            return out;
        }
        const auto sub = GetProperty(ctx, val.As<v8::Object>(), "collectionSearchList");
        if (!sub->IsObject()) {
            return out;
        }
        const auto arrVal = GetProperty(ctx, sub.As<v8::Object>(), "collectionItemList");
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
            if (const auto au = GetProperty(ctx, io, "author"); au->IsObject()) {
                const auto ao = au.As<v8::Object>();
                authorUin     = ToInt64(ctx, GetProperty(ctx, ao, "numId"));
                authorName    = ToUtf8(iso, GetProperty(ctx, ao, "strId"));
                if (authorName.empty()) {
                    authorName = ToUtf8(iso, GetProperty(ctx, ao, "groupName"));
                }
            }
            std::string summary;
            if (const auto sm = GetProperty(ctx, io, "summary"); sm->IsObject()) {
                summary = ExtractCollectionSummaryText(iso, ctx, sm.As<v8::Object>());
            }
            out.push_back(CollectionItemSummary{
                    .cid        = ToUtf8(iso, GetProperty(ctx, io, "cid")),
                    .category   = ToInt32(ctx, GetProperty(ctx, io, "category")),
                    .status     = ToInt32(ctx, GetProperty(ctx, io, "status")),
                    .createTime = ToInt64(ctx, GetProperty(ctx, io, "createTime")),
                    .modifyTime = ToInt64(ctx, GetProperty(ctx, io, "modifyTime")),
                    .authorUin  = authorUin,
                    .authorName = std::move(authorName),
                    .summary    = std::move(summary),
            });
        }
        return out;
    }
} // namespace

auto CollectionService::getList(const std::int32_t category, const std::int32_t count) const
        -> Async::Future<std::vector<CollectionItemSummary>> {
    return CallKernel<std::vector<CollectionItemSummary>>(
            "CollectionService",
            "getCollectionItemList",
            [category,
             count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeCollectionSearchInfo(iso, ctx, category, count));
            },
            [count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                auto out = ParseCollectionItems(iso, ctx, val);
                if (count > 0 && out.size() > static_cast<std::size_t>(count)) {
                    out.resize(static_cast<std::size_t>(count));
                }
                return out;
            });
}

auto CollectionService::createTextCollection(std::string text) const -> Async::Future<std::string> {
    if (text.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "empty collection text"));
    }
    const auto self    = NtStore::instance().getSelfAccount();
    auto       waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<std::string>>(
            [text = std::move(text), self](v8::Isolate*                                      iso,
                                           const v8::Local<v8::Context>                      ctx,
                                           const Async::Promise<Async::Future<std::string>>& p) {
                const auto collSvc = ResolveKernelService(iso, ctx, "CollectionService");
                if (collSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "CollectionService unavailable"));
                    return;
                }
                auto [cidFut, cancelWait] = NtEventRouter::instance().awaitCollectionCreated(iso, ctx, 8000);

                const auto nowStr = std::to_string(NowEpochMillis());
                const auto author = v8::Object::New(iso);
                SetPropertyInt(ctx, author, "type", 1);
                SetPropertyStr(ctx, author, "numId", std::to_string(self.uin));
                SetPropertyStr(ctx, author, "strId", self.nickname);
                SetPropertyStr(ctx, author, "groupId", "0");
                SetPropertyStr(ctx, author, "groupName", "");
                SetPropertyStr(ctx, author, "uid", self.uid);

                const auto commInfo = v8::Object::New(iso);
                SetPropertyInt(ctx, commInfo, "bid", 1);
                SetPropertyInt(ctx, commInfo, "category", 2);
                SetProperty(ctx, commInfo, "author", author);
                SetPropertyStr(ctx, commInfo, "createTime", nowStr);
                SetPropertyStr(ctx, commInfo, "sequence", nowStr);
                SetPropertyStr(ctx, commInfo, "bizkey", "");
                SetProperty(ctx, commInfo, "bizDataList", v8::Array::New(iso, 0));
                SetPropertyStr(ctx, commInfo, "shareUrl", "");
                SetPropertyInt(ctx, commInfo, "appId", 0);
                SetPropertyInt(ctx, commInfo, "customGroupId", 0);
                SetPropertyStr(ctx, commInfo, "modifyTime", "0");
                SetPropertyStr(ctx, commInfo, "qzoneUgcKey", "");

                const auto richSummary = v8::Object::New(iso);
                SetPropertyStr(ctx, richSummary, "originalUri", "");
                SetPropertyStr(ctx, richSummary, "publisher", "");
                SetPropertyInt(ctx, richSummary, "richMediaVersion", 0);
                SetPropertyStr(ctx, richSummary, "subTitle", "");
                SetPropertyStr(ctx, richSummary, "title", "");
                SetPropertyStr(ctx, richSummary, "brief", text);
                SetProperty(ctx, richSummary, "picList", v8::Array::New(iso, 0));
                SetPropertyInt(ctx, richSummary, "contentType", 1);

                const auto richContent = v8::Object::New(iso);
                SetPropertyStr(ctx, richContent, "rawData", text);
                SetProperty(ctx, richContent, "bizDataList", v8::Array::New(iso, 0));
                SetProperty(ctx, richContent, "picList", v8::Array::New(iso, 0));
                SetProperty(ctx, richContent, "fileList", v8::Array::New(iso, 0));

                const auto req = v8::Object::New(iso);
                SetProperty(ctx, req, "commInfo", commInfo);
                SetProperty(ctx, req, "richMediaSummary", richSummary);
                SetProperty(ctx, req, "richMediaContent", richContent);
                SetPropertyBool(ctx, req, "need_share_url", false);

                v8::Local<v8::Value> args[1] = {req};
                auto                 callRes = CallMethod(ctx, collSvc, "createNewCollectionItem", args);
                if (!callRes) {
                    cancelWait(callRes.error());
                    p.reject(callRes.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *callRes,
                        [iso, cancelWait, p, cidFut = std::move(cidFut)](const v8::Local<v8::Context> c,
                                                                         const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "createNewCollectionItem"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            p.resolve(std::move(cidFut));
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

auto CollectionService::deleteCollections(std::vector<std::string> cidList) const -> Async::Future<> {
    if (cidList.empty()) {
        return Async::Future<>::resolved();
    }
    const auto total = cidList.size();
    return CallKernel<void>(
            "CollectionService",
            "deleteCollectionItemList",
            [cidList = std::move(cidList)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8StringArray(iso, ctx, cidList));
            },
            [total](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) -> Expected<void> {
                const auto rl = (!val.IsEmpty() && val->IsObject())
                                        ? GetProperty(ctx, val.As<v8::Object>(), "resultList")
                                        : v8::Local<v8::Value>{};
                if (rl.IsEmpty() || !rl->IsArray()) {
                    return {};
                }
                const auto arr = rl.As<v8::Array>();
                for (std::size_t i = 0; i < total; ++i) {
                    v8::Local<v8::Value> elem;
                    if (i >= arr->Length() || !arr->Get(ctx, static_cast<std::uint32_t>(i)).ToLocal(&elem)) {
                        return Unexpected(MakeError(
                                ErrorCategory::General,
                                CommonErrorCode::OperationFailed,
                                std::format("deleteCollectionItemList missing result at index {}/{}", i, total)));
                    }
                    if (const auto code = ToInt64(ctx, elem, -1); code != 0) {
                        return Unexpected(MakeError(
                                ErrorCategory::General,
                                CommonErrorCode::OperationFailed,
                                std::format("deleteCollectionItemList failed at index {}/{} (code={})", i, total, code),
                                code));
                    }
                }
                return {};
            });
}

auto CollectionService::searchCollections(std::string keyword) const
        -> Async::Future<std::vector<CollectionItemSummary>> {
    return CallKernel<std::vector<CollectionItemSummary>>(
            "CollectionService",
            "searchCollectionItemList",
            [keyword = std::move(keyword)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, keyword));
                args.emplace_back(MakeCollectionSearchInfo(iso, ctx, 0, 50));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return ParseCollectionItems(iso, ctx, val);
            });
}

} // namespace CloverNT::Nt
