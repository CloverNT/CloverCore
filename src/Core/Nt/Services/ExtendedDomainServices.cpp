#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>

#include <array>
#include <atomic>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto nextServiceSeq() noexcept -> std::int32_t {
        static std::atomic sSeq{10000};
        return sSeq.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] auto parseCollectionItems(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const v8::Local<v8::Value> val) -> std::vector<Nt::CollectionItemSummary> {
        std::vector<Nt::CollectionItemSummary> out;
        if (!val->IsObject()) {
            return out;
        }
        auto root = val.As<v8::Object>();
        if (const auto sub = getProp(ctx, root, "collectionSearchList"); sub->IsObject()) {
            root = sub.As<v8::Object>();
        }
        auto arrVal = getProp(ctx, root, "collectionItemList");
        if (!arrVal->IsArray()) {
            arrVal = getProp(ctx, root, "items");
        }
        if (arrVal->IsArray()) {
            const auto arr = arrVal.As<v8::Array>();
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> item;
                if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                    continue;
                const auto   io = item.As<v8::Object>();
                std::string  authorName;
                std::int64_t authorUin = 0;
                if (const auto au = getProp(ctx, io, "author"); au->IsObject()) {
                    const auto ao = au.As<v8::Object>();
                    authorUin     = toInt64(ctx, getProp(ctx, ao, "numId"), toInt64(ctx, getProp(ctx, ao, "uin")));
                    authorName    = toUtf8(iso, getProp(ctx, ao, "strId"));
                    if (authorName.empty())
                        authorName = toUtf8(iso, getProp(ctx, ao, "groupName"));
                }
                std::string summary;
                if (const auto sm = getProp(ctx, io, "summary"); sm->IsObject()) {
                    summary = toUtf8(iso, getProp(ctx, sm.As<v8::Object>(), "textSummary"));
                    if (summary.empty()) {
                        summary = toUtf8(iso, getProp(ctx, sm.As<v8::Object>(), "title"));
                    }
                }
                out.push_back(Nt::CollectionItemSummary{
                        .cid        = toUtf8(iso, getProp(ctx, io, "cid")),
                        .category   = toInt32(ctx, getProp(ctx, io, "type")),
                        .status     = toInt32(ctx, getProp(ctx, io, "status")),
                        .createTime = toInt64(ctx, getProp(ctx, io, "createTime")),
                        .modifyTime = toInt64(ctx, getProp(ctx, io, "modifyTime")),
                        .authorUin  = authorUin,
                        .authorName = std::move(authorName),
                        .summary    = std::move(summary),
                });
            }
        }
        return out;
    }

    [[nodiscard]] auto parseFlashFileSetObj(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const v8::Local<v8::Object>  fo) -> Nt::FlashTransferFileSet {
        return Nt::FlashTransferFileSet{
                .fileSetId      = toUtf8(iso, getProp(ctx, fo, "fileSetId")),
                .name           = toUtf8(iso, getProp(ctx, fo, "name")),
                .totalFileCount = toInt64(ctx, getProp(ctx, fo, "totalFileCount")),
                .totalFileSize  = toInt64(ctx, getProp(ctx, fo, "totalFileSize")),
                .createTime     = toInt64(ctx, getProp(ctx, fo, "createTime")),
                .expireTime     = toInt64(ctx, getProp(ctx, fo, "expireTime")),
                .shareLink      = toUtf8(iso, getProp(ctx, fo, "shareLink")),
                .status         = toInt32(ctx, getProp(ctx, fo, "status")),
        };
    }

    [[nodiscard]] auto parseGuildObj(v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> go)
            -> Nt::GuildSummaryInfo {
        return Nt::GuildSummaryInfo{
                .guildId     = toUtf8(iso, getProp(ctx, go, "guildId")),
                .guildName   = toUtf8(iso, getProp(ctx, go, "guildName")),
                .guildNumber = toUtf8(iso, getProp(ctx, go, "guildNumber")),
                .avatarUrl   = toUtf8(iso, getProp(ctx, go, "avatarUrl")),
                .memberCount = toInt64(ctx, getProp(ctx, go, "userNum"), toInt64(ctx, getProp(ctx, go, "memberCount"))),
                .joinTime    = toInt64(ctx, getProp(ctx, go, "joinTime")),
        };
    }

    [[nodiscard]] auto parseGuildChannelObj(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const std::string&           fallbackGuildId,
                                            const v8::Local<v8::Object>  co) -> Nt::GuildChannelInfo {
        auto gId = toUtf8(iso, getProp(ctx, co, "guildId"));
        if (gId.empty())
            gId = fallbackGuildId;
        return Nt::GuildChannelInfo{
                .guildId      = std::move(gId),
                .channelId    = toUtf8(iso, getProp(ctx, co, "channelId")),
                .channelName  = toUtf8(iso, getProp(ctx, co, "channelName")),
                .channelType  = toInt32(ctx, getProp(ctx, co, "type"), toInt32(ctx, getProp(ctx, co, "channelType"))),
                .categoryId   = toUtf8(iso, getProp(ctx, co, "categoryId")),
                .categoryName = toUtf8(iso, getProp(ctx, co, "categoryName")),
        };
    }

} // namespace

auto NtEngineServiceBackend::searchStranger(std::string keyword) -> Async::Future<std::vector<Nt::SearchUserResult>> {
    if (keyword.empty()) {
        co_return std::vector<Nt::SearchUserResult>{};
    }
    const auto res = co_await callKernel<std::vector<Nt::SearchUserResult>>(
            "SearchService",
            "searchStranger",
            [keyword](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto searchInfo = v8::Object::New(iso);
                setPropStr(ctx, searchInfo, "keyWords", keyword);
                setPropBool(ctx, searchInfo, "forceUpdate", true);
                setPropStr(ctx, searchInfo, "countryCode", "");
                const auto searchParams = v8::Object::New(iso);
                setPropInt(ctx, searchParams, "businessMask", 0);
                setProp(ctx, searchParams, "cookie", makeV8Uint8Array(iso, {}));
                setPropInt(ctx, searchParams, "pageSize", 20);
                args.emplace_back(makeV8Uint8Array(iso, {}));
                args.emplace_back(searchInfo);
                args.emplace_back(searchParams);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::SearchUserResult> out;
                if (!val->IsObject())
                    return out;
                auto arrVal = getProp(ctx, val.As<v8::Object>(), "accountInfoList");
                if (!arrVal->IsArray()) {
                    if (const auto resObj = getProp(ctx, val.As<v8::Object>(), "strangerResult"); resObj->IsObject()) {
                        arrVal = getProp(ctx, resObj.As<v8::Object>(), "list");
                    }
                }
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                            continue;
                        const auto io  = item.As<v8::Object>();
                        const auto uin = toInt64(ctx, getProp(ctx, io, "uin"));
                        const auto uid = toUtf8(iso, getProp(ctx, io, "uid"));
                        if (uin > 0 && !uid.empty()) {
                            NtStore::instance().recordUidUin(uid, uin);
                        }
                        out.push_back(Nt::SearchUserResult{
                                .uid       = uid,
                                .uin       = uin,
                                .nickname  = toUtf8(iso, getProp(ctx, io, "nick")),
                                .remark    = toUtf8(iso, getProp(ctx, io, "remark")),
                                .avatarUrl = uin > 0 ? Nt::client().avatar().getUserAvatarUrl(uin, 640) : std::string{},
                                .qid       = toUtf8(iso, getProp(ctx, io, "qid")),
                                .sex       = toInt32(ctx, getProp(ctx, io, "sex")),
                                .age       = toInt32(ctx, getProp(ctx, io, "age")),
                        });
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::SearchUserResult>{});
}

auto NtEngineServiceBackend::searchGroup(std::string keyword) -> Async::Future<std::vector<Nt::SearchGroupResult>> {
    if (keyword.empty()) {
        co_return std::vector<Nt::SearchGroupResult>{};
    }
    const auto res = co_await callKernel<std::vector<Nt::SearchGroupResult>>(
            "SearchService",
            "searchGroup",
            [keyword](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto searchInfo = v8::Object::New(iso);
                setPropStr(ctx, searchInfo, "keyWords", keyword);
                setPropInt(ctx, searchInfo, "version", 0);
                setPropInt(ctx, searchInfo, "penetrate", 0);
                setPropInt(ctx, searchInfo, "exactSearch", 0);
                setPropInt(ctx, searchInfo, "pageNum", 20);
                args.emplace_back(searchInfo);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::SearchGroupResult> out;
                if (!val->IsObject())
                    return out;
                auto arrVal = getProp(ctx, val.As<v8::Object>(), "groupInfos");
                if (!arrVal->IsArray()) {
                    arrVal = getProp(ctx, val.As<v8::Object>(), "penetrate");
                }
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                            continue;
                        const auto io  = item.As<v8::Object>();
                        const auto gid = toInt64(ctx, getProp(ctx, io, "groupCode"));
                        out.push_back(Nt::SearchGroupResult{
                                .groupId        = gid,
                                .groupName      = toUtf8(iso, getProp(ctx, io, "groupName")),
                                .memberCount    = toInt32(ctx, getProp(ctx, io, "memberCnt")),
                                .maxMemberCount = toInt32(ctx, getProp(ctx, io, "maxMemberCnt")),
                                .avatarUrl =
                                        gid > 0 ? Nt::client().avatar().getGroupAvatarUrl(gid, 640) : std::string{},
                                .intro = toUtf8(iso, getProp(ctx, io, "memo")),
                        });
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::SearchGroupResult>{});
}

auto NtEngineServiceBackend::searchLocalInfo(std::string keyword, const std::int32_t searchType)
        -> Async::Future<std::string> {
    const auto res = co_await callKernel<std::string>(
            "SearchService",
            "searchLocalInfo",
            [keyword = std::move(keyword),
             searchType](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, keyword));
                args.emplace_back(v8::Integer::New(iso, searchType));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return v8ToJson(iso, ctx, val).dump();
            },
            false);
    co_return res.value_or("{}");
}

auto NtEngineServiceBackend::clearSearchHistory() -> Async::Future<void> {
    return callKernelVoid("SearchService",
                          "clearSearchHistory",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto NtEngineServiceBackend::getCollectionList(const std::int32_t category, const std::int32_t count)
        -> Async::Future<std::vector<Nt::CollectionItemSummary>> {
    const auto res = co_await callKernel<std::vector<Nt::CollectionItemSummary>>(
            "CollectionService",
            "getCollectionItemList",
            [category,
             count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto searchInfo = v8::Object::New(iso);
                setPropInt(ctx, searchInfo, "category", category);
                setPropInt(ctx, searchInfo, "groupId", -1);
                setPropStr(ctx, searchInfo, "bottomTimeStamp", "0");
                setPropBool(ctx, searchInfo, "forceSync", false);
                setPropBool(ctx, searchInfo, "downOrder", true);
                setPropInt(ctx, searchInfo, "pageSize", count > 0 ? count : 20);
                args.emplace_back(searchInfo);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseCollectionItems(iso, ctx, val);
            },
            false);
    co_return res.value_or(std::vector<Nt::CollectionItemSummary>{});
}

auto NtEngineServiceBackend::createTextCollection(std::string text) -> Async::Future<std::string> {
    const auto self = NtStore::instance().getSelfAccount();
    const auto res  = co_await callKernel<std::string>(
            "CollectionService",
            "createNewCollectionItem",
            [text = std::move(text),
             self](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto author = v8::Object::New(iso);
                setPropInt(ctx, author, "type", 1);
                setPropStr(ctx, author, "numId", std::to_string(self.uin));
                setPropStr(ctx, author, "strId", self.nickname);
                setPropStr(ctx, author, "uid", self.uid);

                const auto summary = v8::Object::New(iso);
                setPropStr(ctx, summary, "textSummary", text);

                const auto item = v8::Object::New(iso);
                setPropInt(ctx, item, "type", 1);
                setProp(ctx, item, "author", author);
                setProp(ctx, item, "summary", summary);

                const auto content = v8::Object::New(iso);
                setPropStr(ctx, content, "rawData", text);

                const auto req = v8::Object::New(iso);
                setProp(ctx, req, "item", item);
                setProp(ctx, req, "content", content);
                setPropBool(ctx, req, "need_share_url", false);
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    if (const auto item = getProp(ctx, val.As<v8::Object>(), "item"); item->IsObject()) {
                        return toUtf8(iso, getProp(ctx, item.As<v8::Object>(), "cid"));
                    }
                    return toUtf8(iso, getProp(ctx, val.As<v8::Object>(), "cid"));
                }
                return std::string{};
            });
    co_return res.value_or(std::string{});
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
    const auto res = co_await callKernel<std::vector<Nt::CollectionItemSummary>>(
            "CollectionService",
            "searchCollectionItemList",
            [keyword = std::move(keyword)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto searchInfo = v8::Object::New(iso);
                setPropInt(ctx, searchInfo, "category", 0);
                setPropInt(ctx, searchInfo, "groupId", -1);
                setPropStr(ctx, searchInfo, "bottomTimeStamp", "0");
                setPropBool(ctx, searchInfo, "forceSync", false);
                setPropBool(ctx, searchInfo, "downOrder", true);
                setPropInt(ctx, searchInfo, "pageSize", 50);
                args.emplace_back(v8Str(iso, keyword));
                args.emplace_back(searchInfo);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return parseCollectionItems(iso, ctx, val);
            },
            false);
    co_return res.value_or(std::vector<Nt::CollectionItemSummary>{});
}

auto NtEngineServiceBackend::getGroupAlbums(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupAlbumInfo>> {
    const auto seq = nextServiceSeq();
    const auto res = co_await callKernel<std::vector<Nt::GroupAlbumInfo>>(
            "AlbumService",
            "getAlbumList",
            [groupId,
             seq](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto reqTime = v8::Object::New(iso);
                setPropStr(ctx, reqTime, "request_invoke_time", "0");
                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "qun_id", std::to_string(groupId));
                setPropStr(ctx, req, "attach_info", "");
                setPropInt(ctx, req, "seq", seq);
                setProp(ctx, req, "request_time_line", reqTime);
                args.emplace_back(req);
            },
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::GroupAlbumInfo> out;
                if (!val->IsObject())
                    return out;
                auto root = val.As<v8::Object>();
                if (const auto rsp = getProp(ctx, root, "response"); rsp->IsObject()) {
                    root = rsp.As<v8::Object>();
                }
                const auto arrVal = getProp(ctx, root, "albums");
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                            continue;
                        const auto  ao = item.As<v8::Object>();
                        std::string coverUrl;
                        if (const auto cov = getProp(ctx, ao, "cover"); cov->IsObject()) {
                            if (const auto dUrl = getProp(ctx, cov.As<v8::Object>(), "default_url"); dUrl->IsObject()) {
                                coverUrl = toUtf8(iso, getProp(ctx, dUrl.As<v8::Object>(), "url"));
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
            },
            false);
    co_return res.value_or(std::vector<Nt::GroupAlbumInfo>{});
}

auto NtEngineServiceBackend::createGroupAlbum(const std::int64_t groupId, std::string name, std::string desc)
        -> Async::Future<std::string> {
    const auto seq = nextServiceSeq();
    const auto res = co_await callKernel<std::string>(
            "AlbumService",
            "addAlbum",
            [groupId, seq, name = std::move(name), desc = std::move(desc)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto albumInfo = v8::Object::New(iso);
                setPropStr(ctx, albumInfo, "owner", std::to_string(groupId));
                setPropStr(ctx, albumInfo, "name", name);
                setPropStr(ctx, albumInfo, "desc", desc);
                setPropStr(ctx, albumInfo, "create_time", "0");
                setProp(ctx, albumInfo, "like_info", v8::Object::New(iso));
                setProp(ctx, albumInfo, "comment_info", v8::Object::New(iso));
                args.emplace_back(v8::Integer::New(iso, seq));
                args.emplace_back(albumInfo);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    if (const auto ai = getProp(ctx, val.As<v8::Object>(), "album_info"); ai->IsObject()) {
                        return toUtf8(iso, getProp(ctx, ai.As<v8::Object>(), "album_id"));
                    }
                }
                return std::string{};
            });
    co_return res.value_or(std::string{});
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
    const auto res = co_await callKernel<std::vector<Nt::GroupAlbumMediaInfo>>(
            "AlbumService",
            "getMediaList",
            [seq, groupId, albumId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto reqTime = v8::Object::New(iso);
                setPropStr(ctx, reqTime, "request_invoke_time", "0");
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "seq", seq);
                setPropStr(ctx, req, "qun_id", std::to_string(groupId));
                setPropStr(ctx, req, "album_id", albumId);
                setPropStr(ctx, req, "lloc", "");
                setPropStr(ctx, req, "attach_info", "");
                setProp(ctx, req, "request_time_line", reqTime);
                args.emplace_back(req);
            },
            [albumId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::GroupAlbumMediaInfo> out;
                if (!val->IsObject())
                    return out;
                auto root = val.As<v8::Object>();
                if (const auto rsp = getProp(ctx, root, "response"); rsp->IsObject()) {
                    root = rsp.As<v8::Object>();
                }
                const auto arrVal = getProp(ctx, root, "media_list");
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                            continue;
                        const auto   mo = item.As<v8::Object>();
                        std::string  lloc;
                        std::string  url;
                        std::int32_t w = 0;
                        std::int32_t h = 0;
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
                        out.push_back(Nt::GroupAlbumMediaInfo{
                                .lloc        = std::move(lloc),
                                .albumId     = albumId,
                                .batchId     = toUtf8(iso, getProp(ctx, mo, "batch_id")),
                                .mediaType   = toInt32(ctx, getProp(ctx, mo, "type")),
                                .url         = std::move(url),
                                .width       = w,
                                .height      = h,
                                .uploadTime  = toInt64(ctx, getProp(ctx, mo, "upload_time")),
                                .uploaderUin = toInt64(ctx, getProp(ctx, mo, "uploader")),
                        });
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::GroupAlbumMediaInfo>{});
}

auto NtEngineServiceBackend::quoteMessageToGroupAlbum(const std::int64_t groupId,
                                                      std::string        albumId,
                                                      std::string        msgId) -> Async::Future<void> {
    const auto seq = nextServiceSeq();
    return callKernelVoid(
            "AlbumService",
            "quoteToQunAlbum",
            [seq, groupId, albumId = std::move(albumId), msgId = std::move(msgId)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "seq", seq);
                setPropStr(ctx, req, "qun_id", std::to_string(groupId));
                setPropStr(ctx, req, "dst_album_id", albumId);
                setPropStr(ctx, req, "msg_id", msgId);
                args.emplace_back(req);
            });
}

auto NtEngineServiceBackend::getFileAssistantItems(const std::int32_t count)
        -> Async::Future<std::vector<Nt::FileAssistantItem>> {
    const auto res = co_await callKernel<std::vector<Nt::FileAssistantItem>>(
            "FileAssistantService",
            "getFileAssistantList",
            [count](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto params = v8::Object::New(iso);
                setPropInt(ctx, params, "order", 0);
                setPropInt(ctx, params, "count", count > 0 ? count : 50);
                args.emplace_back(params);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::FileAssistantItem> out;
                if (!val->IsObject())
                    return out;
                auto arrVal = getProp(ctx, val.As<v8::Object>(), "fileList");
                if (!arrVal->IsArray()) {
                    arrVal = getProp(ctx, val.As<v8::Object>(), "items");
                }
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                            continue;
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
            },
            false);
    co_return res.value_or(std::vector<Nt::FileAssistantItem>{});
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
    const auto res = co_await callKernel<std::vector<Nt::FlashTransferFileSet>>(
            "FlashTransferService",
            "getFileSetList",
            [sceneType](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "listType", sceneType);
                setProp(ctx, req, "paginationInfo", makeV8Uint8Array(iso, {}));
                setPropInt(ctx, req, "limit", 50);
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::FlashTransferFileSet> out;
                if (!val->IsObject())
                    return out;
                auto root = val.As<v8::Object>();
                if (const auto rsp = getProp(ctx, root, "rsp"); rsp->IsObject()) {
                    root = rsp.As<v8::Object>();
                }
                const auto arrVal = getProp(ctx, root, "fileSetList");
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (arr->Get(ctx, i).ToLocal(&item) && item->IsObject()) {
                            out.push_back(parseFlashFileSetObj(iso, ctx, item.As<v8::Object>()));
                        }
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::FlashTransferFileSet>{});
}

auto NtEngineServiceBackend::getFlashTransferInfo(std::string fileSetId)
        -> Async::Future<std::optional<Nt::FlashTransferFileSet>> {
    const auto res = co_await callKernel<std::optional<Nt::FlashTransferFileSet>>(
            "FlashTransferService",
            "getFileSet",
            [fileSetId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "seq", nextServiceSeq());
                setPropStr(ctx, req, "fileSetId", fileSetId);
                setPropBool(ctx, req, "isUseCache", false);
                setPropInt(ctx, req, "reqSceneType", 1);
                args.emplace_back(req);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> std::optional<Nt::FlashTransferFileSet> {
                if (!val->IsObject())
                    return std::nullopt;
                auto root = val.As<v8::Object>();
                if (const auto rsp = getProp(ctx, root, "rsp"); rsp->IsObject()) {
                    root = rsp.As<v8::Object>();
                }
                if (const auto fs = getProp(ctx, root, "fileSet"); fs->IsObject()) {
                    return parseFlashFileSetObj(iso, ctx, fs.As<v8::Object>());
                }
                return std::nullopt;
            },
            false);
    co_return res ? *res : std::optional<Nt::FlashTransferFileSet>{};
}

auto NtEngineServiceBackend::getFlashTransferShareLink(std::string fileSetId) -> Async::Future<std::string> {
    const auto res = co_await callKernel<std::string>(
            "FlashTransferService",
            "getShareLinkReq",
            [fileSetId = std::move(fileSetId)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, fileSetId));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    if (auto link = toUtf8(iso, getProp(ctx, val.As<v8::Object>(), "shareLink")); !link.empty())
                        return link;
                }
                return toUtf8(iso, val);
            },
            false);
    co_return res.value_or(std::string{});
}

auto NtEngineServiceBackend::startFlashTransferDownload(std::string fileSetId, const std::int32_t sceneType)
        -> Async::Future<void> {
    return callKernelVoid(
            "FlashTransferService",
            "startFileSetDownload",
            [fileSetId = std::move(fileSetId),
             sceneType](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto option = v8::Object::New(iso);
                setPropBool(ctx, option, "isIncludeCompressInnerFiles", true);
                args.emplace_back(v8Str(iso, fileSetId));
                args.emplace_back(v8::Integer::New(iso, sceneType));
                args.emplace_back(option);
            },
            false);
}

auto NtEngineServiceBackend::getAutoLoginSwitch() -> Async::Future<bool> {
    const auto res = co_await callKernel<bool>(
            "SettingService",
            "getAutoLoginSwitch",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    return toBool(iso, getProp(ctx, val.As<v8::Object>(), "state"), false);
                }
                return toBool(iso, val, false);
            },
            false);
    co_return res.value_or(false);
}

auto NtEngineServiceBackend::setAutoLoginSwitch(const bool enable) -> Async::Future<void> {
    return callKernelVoid("SettingService",
                          "setAutoLoginSwitch",
                          [enable](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Boolean::New(iso, enable));
                          });
}

auto NtEngineServiceBackend::loadUnitedConfig(std::string group) -> Async::Future<std::string> {
    const auto res = co_await callKernel<std::string>(
            "UnitedConfigService",
            "loadUnitedConfig",
            [group = std::move(group)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, group));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return v8ToJson(iso, ctx, val).dump();
            },
            false);
    co_return res.value_or("{}");
}

auto NtEngineServiceBackend::isUnitedConfigSwitchOn(std::string group) -> Async::Future<bool> {
    const auto res = co_await callKernel<bool>(
            "UnitedConfigService",
            "isUnitedConfigSwitchOn",
            [group = std::move(group)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, group));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    return toBool(iso, getProp(ctx, val.As<v8::Object>(), "isSwitchOn"), false);
                }
                return toBool(iso, val, false);
            },
            false);
    co_return res.value_or(false);
}

auto NtEngineServiceBackend::scanStorageCache() -> Async::Future<std::int64_t> {
    const auto res = co_await callKernel<std::int64_t>(
            "StorageCleanService",
            "scanCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    const auto sizesVal = getProp(ctx, val.As<v8::Object>(), "size");
                    if (sizesVal->IsArray()) {
                        const auto   arr   = sizesVal.As<v8::Array>();
                        std::int64_t total = 0;
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> v;
                            if (arr->Get(ctx, i).ToLocal(&v)) {
                                total += toInt64(ctx, v, 0);
                            }
                        }
                        return total;
                    }
                }
                return toInt64(ctx, val, 0);
            },
            false);
    co_return res.value_or(0);
}

auto NtEngineServiceBackend::clearChatCache(std::vector<Nt::Peer> peers) -> Async::Future<void> {
    if (peers.empty()) {
        return callKernelVoid("StorageCleanService",
                              "clearAllChatCacheInfo",
                              [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
    }
    return callKernelVoid("StorageCleanService",
                          "clearChatCacheInfo",
                          [peers = std::move(peers)](v8::Isolate*                       iso,
                                                     const v8::Local<v8::Context>       ctx,
                                                     std::vector<v8::Local<v8::Value>>& args) {
                              const auto chats = v8::Array::New(iso, static_cast<int>(peers.size()));
                              for (std::uint32_t i = 0; i < peers.size(); ++i) {
                                  const auto cObj = v8::Object::New(iso);
                                  setPropInt(ctx, cObj, "chatType", peers[i].chatType);
                                  setPropStr(ctx, cObj, "uid", peers[i].peerUid);
                                  (void) chats->Set(ctx, i, cObj);
                              }
                              args.emplace_back(chats);
                              args.emplace_back(v8::Array::New(iso, 0));
                          });
}

auto NtEngineServiceBackend::getAllRobots() -> Async::Future<std::vector<Nt::RobotFriendInfo>> {
    const auto res = co_await NtSessionBridge::instance().runAsync<std::vector<Nt::RobotFriendInfo>>(
            [](v8::Isolate*                                            iso,
               const v8::Local<v8::Context>                            ctx,
               const Async::Promise<std::vector<Nt::RobotFriendInfo>>& p) {
                const auto robotSvc = resolveKernelService(iso, ctx, "RobotService");
                if (robotSvc.IsEmpty()) {
                    p.resolve({});
                    return;
                }
                auto parseList = [iso, ctx](v8::Local<v8::Value> v) {
                    std::vector<Nt::RobotFriendInfo> out;
                    auto                             arrVal = v;
                    if (v->IsObject() && !v->IsArray()) {
                        arrVal = getProp(ctx, v.As<v8::Object>(), "robotList");
                        if (!arrVal->IsArray()) {
                            arrVal = getProp(ctx, v.As<v8::Object>(), "robots");
                        }
                    }
                    if (arrVal->IsArray()) {
                        const auto arr = arrVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> item;
                            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                                continue;
                            const auto ro = item.As<v8::Object>();
                            out.push_back(Nt::RobotFriendInfo{
                                    .uid = toUtf8(iso, getProp(ctx, ro, "uid")),
                                    .uin = toInt64(
                                            ctx, getProp(ctx, ro, "robotUin"), toInt64(ctx, getProp(ctx, ro, "uin"))),
                                    .name      = toUtf8(iso, getProp(ctx, ro, "name")),
                                    .desc      = toUtf8(iso, getProp(ctx, ro, "desc")),
                                    .avatarUrl = toUtf8(iso, getProp(ctx, ro, "robotAvatar")),
                            });
                        }
                    }
                    return out;
                };

                if (auto cached = callMethod(ctx, robotSvc, "getAllRobotFriendsFromCache");
                    cached && !cached->IsEmpty()) {
                    auto list = parseList(*cached);
                    if (!list.empty()) {
                        p.resolve(std::move(list));
                        return;
                    }
                }
                v8::Local<v8::Value> fArgs[2] = {v8::Boolean::New(iso, true), v8::Integer::New(iso, 0)};
                const auto           fRes     = callMethod(ctx, robotSvc, "fetchAllRobots", fArgs);
                if (!fRes) {
                    p.resolve({});
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *fRes,
                        [iso, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                            std::vector<Nt::RobotFriendInfo> out;
                            if (v->IsObject()) {
                                if (const auto arrVal = getProp(c, v.As<v8::Object>(), "robotList");
                                    arrVal->IsArray()) {
                                    const auto arr = arrVal.As<v8::Array>();
                                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                        v8::Local<v8::Value> item;
                                        if (!arr->Get(c, i).ToLocal(&item) || !item->IsObject())
                                            continue;
                                        const auto ro = item.As<v8::Object>();
                                        out.push_back(Nt::RobotFriendInfo{
                                                .uid       = toUtf8(iso, getProp(c, ro, "uid")),
                                                .uin       = toInt64(c, getProp(c, ro, "robotUin")),
                                                .name      = toUtf8(iso, getProp(c, ro, "name")),
                                                .desc      = toUtf8(iso, getProp(c, ro, "desc")),
                                                .avatarUrl = toUtf8(iso, getProp(c, ro, "robotAvatar")),
                                        });
                                    }
                                }
                            }
                            p.resolve(std::move(out));
                        },
                        [p](const std::string&) mutable { p.resolve({}); });
            });
    co_return res.value_or(std::vector<Nt::RobotFriendInfo>{});
}

auto NtEngineServiceBackend::getRobotFunctions(Nt::Peer peer, const std::int64_t robotUin)
        -> Async::Future<std::string> {
    const auto res = co_await callKernel<std::string>(
            "RobotService",
            "getRobotFunctions",
            [peer = std::move(peer),
             robotUin](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropStr(ctx, req, "robotUin", std::to_string(robotUin));
                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return v8ToJson(iso, ctx, val).dump();
            },
            false);
    co_return res.value_or("{}");
}

auto NtEngineServiceBackend::resetRobotConversation(const std::int64_t robotUin) -> Async::Future<void> {
    std::string uid;
    if (auto resolved = co_await resolveUid(robotUin); resolved && !resolved->empty()) {
        uid = std::move(*resolved);
    }
    if (auto r = co_await callKernelVoid("RobotService",
                                         "resetConversation",
                                         [robotUin, uid = std::move(uid)](v8::Isolate*                       iso,
                                                                          const v8::Local<v8::Context>       ctx,
                                                                          std::vector<v8::Local<v8::Value>>& args) {
                                             const auto req = v8::Object::New(iso);
                                             setPropStr(ctx, req, "uid", uid);
                                             setPropStr(ctx, req, "robotUin", std::to_string(robotUin));
                                             args.emplace_back(req);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::getGuildSelfProfile() -> Async::Future<Nt::GuildSelfProfile> {
    const auto self   = NtStore::instance().getSelfAccount();
    auto       tinyId = NtStore::instance().getGuildSelfTinyId();

    const auto res = co_await NtSessionBridge::instance().runAsync<Nt::GuildSelfProfile>(
            [self, tinyId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Nt::GuildSelfProfile>& p) {
                Nt::GuildSelfProfile prof{
                        .tinyId    = tinyId,
                        .nickname  = self.nickname,
                        .avatarUrl = self.avatarUrl,
                };
                const auto guildSvc = resolveKernelService(iso, ctx, "GuildService");
                if (!guildSvc.IsEmpty()) {
                    if (!prof.tinyId.empty() && prof.tinyId != "0") {
                        v8::Local<v8::Value> nArgs[1] = {v8Str(iso, prof.tinyId)};
                        if (auto nVal = callMethod(ctx, guildSvc, "getGuildUserNickname", nArgs);
                            nVal && (*nVal)->IsString()) {
                            const auto nick = toUtf8(iso, *nVal);
                            if (!nick.empty())
                                prof.nickname = nick;
                        }
                        v8::Local<v8::Value> aArgs[3] = {
                                v8Str(iso, "0"),
                                v8Str(iso, prof.tinyId),
                                v8::Integer::New(iso, 0),
                        };
                        if (auto aVal = callMethod(ctx, guildSvc, "getGuildUserAvatarUrl", aArgs);
                            aVal && (*aVal)->IsString()) {
                            const auto av = toUtf8(iso, *aVal);
                            if (!av.empty())
                                prof.avatarUrl = av;
                        }
                    } else {
                        (void) callMethod(ctx, guildSvc, "fetchQQNickAndAvatar");
                    }
                }
                p.resolve(std::move(prof));
            });
    co_return res.value_or(Nt::GuildSelfProfile{
            .tinyId    = tinyId,
            .nickname  = self.nickname,
            .avatarUrl = self.avatarUrl,
    });
}

auto NtEngineServiceBackend::getGuildList(const bool forceRefresh) -> Async::Future<std::vector<Nt::GuildSummaryInfo>> {
    if (forceRefresh) {
        (void) co_await callKernelVoid(
                "GuildService",
                "refreshGuildList",
                [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, true));
                },
                false);
    }
    const auto res = co_await callKernel<std::vector<Nt::GuildSummaryInfo>>(
            "GuildService",
            "getGuildListFromCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::GuildSummaryInfo> out;
                auto                              arrVal = val;
                if (val->IsObject() && !val->IsArray()) {
                    arrVal = getProp(ctx, val.As<v8::Object>(), "guildList");
                    if (!arrVal->IsArray()) {
                        forEachV8MapOrObject(iso,
                                             ctx,
                                             getProp(ctx, val.As<v8::Object>(), "guildMap"),
                                             [&](const std::string&, v8::Local<v8::Value> gv) {
                                                 if (gv->IsObject()) {
                                                     out.push_back(parseGuildObj(iso, ctx, gv.As<v8::Object>()));
                                                 }
                                             });
                        if (!out.empty())
                            return out;
                    }
                }
                if (arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> gv;
                        if (arr->Get(ctx, i).ToLocal(&gv) && gv->IsObject()) {
                            out.push_back(parseGuildObj(iso, ctx, gv.As<v8::Object>()));
                        }
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::GuildSummaryInfo>{});
}

auto NtEngineServiceBackend::getGuildChannelList(std::string guildId, const bool forceRefresh)
        -> Async::Future<std::vector<Nt::GuildChannelInfo>> {
    if (forceRefresh && !guildId.empty()) {
        (void) co_await callKernelVoid(
                "GuildService",
                "fetchChannelList",
                [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array ids = {guildId};
                    args.emplace_back(makeV8StringArray(iso, ctx, ids));
                },
                false);
    }
    const auto res = co_await callKernel<std::vector<Nt::GuildChannelInfo>>(
            "GuildService",
            "getGuildAndChannelListFromCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::GuildChannelInfo> out;
                if (!val->IsObject())
                    return out;
                const auto chMap = getProp(ctx, val.As<v8::Object>(), "channelMap");
                if (const auto listForGuild = lookupV8MapOrObject(iso, ctx, chMap, guildId); !listForGuild.IsEmpty()) {
                    if (listForGuild->IsArray()) {
                        const auto arr = listForGuild.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> cv;
                            if (arr->Get(ctx, i).ToLocal(&cv) && cv->IsObject()) {
                                out.push_back(parseGuildChannelObj(iso, ctx, guildId, cv.As<v8::Object>()));
                            }
                        }
                    } else {
                        forEachV8MapOrObject(iso, ctx, listForGuild, [&](const std::string&, v8::Local<v8::Value> cv) {
                            if (cv->IsObject()) {
                                out.push_back(parseGuildChannelObj(iso, ctx, guildId, cv.As<v8::Object>()));
                            }
                        });
                    }
                }
                return out;
            },
            false);
    co_return res.value_or(std::vector<Nt::GuildChannelInfo>{});
}

} // namespace CloverNT::Core::NtEngine
