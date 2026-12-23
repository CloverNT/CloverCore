#include <CloverNT/Nt/Services.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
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

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] auto MakeAlbumReqTimeLine(v8::Isolate* iso, const v8::Local<v8::Context> ctx)
            -> v8::Local<v8::Object> {
        const auto reqTime = v8::Object::New(iso);
        SetPropertyStr(ctx, reqTime, "request_invoke_time", "0");
        SetPropertyStr(ctx, reqTime, "request_send_time", "0");
        SetPropertyStr(ctx, reqTime, "response_recv_time", "0");
        SetPropertyStr(ctx, reqTime, "response_callback_time", "0");
        return reqTime;
    }

} // namespace

auto AlbumService::getGroupAlbums(const std::int64_t groupId) const -> Async::Future<std::vector<GroupAlbumInfo>> {
    const auto seq = NextServiceSeq();
    return CallKernel<std::vector<GroupAlbumInfo>>(
            "AlbumService",
            "getAlbumList",
            [groupId,
             seq](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                SetPropertyStr(ctx, req, "qun_id", std::to_string(groupId));
                SetPropertyStr(ctx, req, "attach_info", "");
                SetPropertyInt(ctx, req, "seq", seq);
                SetProperty(ctx, req, "request_time_line", MakeAlbumReqTimeLine(iso, ctx));
                SetPropertyBool(ctx, req, "enable_cache", false);
                SetPropertyBool(ctx, req, "can_read_cache", false);
                args.emplace_back(req);
            },
            [groupId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<GroupAlbumInfo> out;
                if (!val->IsObject()) {
                    return out;
                }
                const auto rsp = GetProperty(ctx, val.As<v8::Object>(), "response");
                if (!rsp->IsObject()) {
                    return out;
                }
                if (const auto arrVal = GetProperty(ctx, rsp.As<v8::Object>(), "album_list"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                            continue;
                        }
                        const auto  ao = item.As<v8::Object>();
                        std::string coverUrl;
                        if (const auto cov = GetProperty(ctx, ao, "cover"); cov->IsObject()) {
                            const auto covObj = cov.As<v8::Object>();
                            if (const auto img = GetProperty(ctx, covObj, "image"); img->IsObject()) {
                                if (const auto dUrl = GetProperty(ctx, img.As<v8::Object>(), "default_url");
                                    dUrl->IsObject()) {
                                    coverUrl = ToUtf8(iso, GetProperty(ctx, dUrl.As<v8::Object>(), "url"));
                                }
                            }
                            if (coverUrl.empty()) {
                                if (const auto vid = GetProperty(ctx, covObj, "video"); vid->IsObject()) {
                                    if (const auto vCov = GetProperty(ctx, vid.As<v8::Object>(), "cover");
                                        vCov->IsObject()) {
                                        if (const auto dUrl = GetProperty(ctx, vCov.As<v8::Object>(), "default_url");
                                            dUrl->IsObject()) {
                                            coverUrl = ToUtf8(iso, GetProperty(ctx, dUrl.As<v8::Object>(), "url"));
                                        }
                                    }
                                }
                            }
                        }
                        out.push_back(GroupAlbumInfo{
                                .albumId         = ToUtf8(iso, GetProperty(ctx, ao, "album_id")),
                                .groupId         = groupId,
                                .name            = ToUtf8(iso, GetProperty(ctx, ao, "name")),
                                .desc            = ToUtf8(iso, GetProperty(ctx, ao, "desc")),
                                .createTime      = ToInt64(ctx, GetProperty(ctx, ao, "create_time")),
                                .updateTime      = ToInt64(ctx, GetProperty(ctx, ao, "modify_time")),
                                .totalMediaCount = ToInt32(ctx, GetProperty(ctx, ao, "upload_number")),
                                .coverUrl        = std::move(coverUrl),
                        });
                    }
                }
                return out;
            });
}

auto AlbumService::createGroupAlbum(const std::int64_t groupId, std::string name, std::string desc) const
        -> Async::Future<std::string> {
    const auto seq = NextServiceSeq();
    return CallKernel<std::string>(
            "AlbumService",
            "addAlbum",
            [groupId, seq, name = std::move(name), desc = std::move(desc)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto albumInfo = v8::Object::New(iso);
                SetPropertyStr(ctx, albumInfo, "album_id", "");
                SetPropertyStr(ctx, albumInfo, "owner", std::to_string(groupId));
                SetPropertyStr(ctx, albumInfo, "name", name);
                SetPropertyStr(ctx, albumInfo, "desc", desc);
                SetPropertyStr(ctx, albumInfo, "create_time", "0");
                SetPropertyStr(ctx, albumInfo, "modify_time", "0");
                SetPropertyStr(ctx, albumInfo, "last_upload_time", "0");
                SetPropertyInt(ctx, albumInfo, "upload_number", 0);
                SetPropertyInt(ctx, albumInfo, "bitmap", 0);
                SetPropertyInt(ctx, albumInfo, "top_flag", 0);
                SetPropertyInt(ctx, albumInfo, "busi_type", 0);
                SetPropertyInt(ctx, albumInfo, "sort_type", 0);
                SetPropertyBool(ctx, albumInfo, "allow_share", true);
                SetPropertyBool(ctx, albumInfo, "is_subscribe", false);
                SetProperty(ctx, albumInfo, "cover", v8::Object::New(iso));
                SetProperty(ctx, albumInfo, "creator", v8::Object::New(iso));
                SetProperty(ctx, albumInfo, "like_info", v8::Object::New(iso));
                SetProperty(ctx, albumInfo, "comment_info", v8::Object::New(iso));
                const auto perm = v8::Object::New(iso);
                SetPropertyInt(ctx, perm, "permission_type", 1);
                SetProperty(ctx, albumInfo, "permission", perm);
                args.emplace_back(v8::Integer::New(iso, seq));
                args.emplace_back(albumInfo);
            },
            [](v8::Isolate*                 iso,
               const v8::Local<v8::Context> ctx,
               const v8::Local<v8::Value>   val) -> Expected<std::string> {
                if (val->IsObject()) {
                    if (const auto ai = GetProperty(ctx, val.As<v8::Object>(), "album_info"); ai->IsObject()) {
                        if (auto id = ToUtf8(iso, GetProperty(ctx, ai.As<v8::Object>(), "album_id")); !id.empty()) {
                            return id;
                        }
                    }
                }
                return Unexpected(
                        MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "addAlbum returned no id"));
            });
}

auto AlbumService::deleteGroupAlbum(const std::int64_t groupId, std::string albumId) const -> Async::Future<void> {
    const auto seq = NextServiceSeq();
    return CallKernelVoid("AlbumService",
                          "deleteAlbum",
                          [seq, groupId, albumId = std::move(albumId)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Integer::New(iso, seq));
                              args.emplace_back(V8Str(iso, std::to_string(groupId)));
                              args.emplace_back(V8Str(iso, albumId));
                          });
}

auto AlbumService::getGroupAlbumMedias(const std::int64_t groupId, std::string albumId) const
        -> Async::Future<std::vector<GroupAlbumMediaInfo>> {
    const auto seq = NextServiceSeq();
    return CallKernel<std::vector<GroupAlbumMediaInfo>>(
            "AlbumService",
            "getMediaList",
            [seq, groupId, albumId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                SetPropertyInt(ctx, req, "seq", seq);
                SetPropertyStr(ctx, req, "qun_id", std::to_string(groupId));
                SetPropertyStr(ctx, req, "album_id", albumId);
                SetPropertyStr(ctx, req, "lloc", "");
                SetPropertyStr(ctx, req, "batch_id", "");
                SetPropertyStr(ctx, req, "attach_info", "");
                SetPropertyInt(ctx, req, "download_status", 0);
                SetPropertyBool(ctx, req, "need_downloaded_mask", false);
                SetProperty(ctx, req, "request_time_line", MakeAlbumReqTimeLine(iso, ctx));
                args.emplace_back(req);
            },
            [albumId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<GroupAlbumMediaInfo> out;
                if (!val->IsObject()) {
                    return out;
                }
                const auto rsp = GetProperty(ctx, val.As<v8::Object>(), "response");
                if (!rsp->IsObject()) {
                    return out;
                }
                if (const auto arrVal = GetProperty(ctx, rsp.As<v8::Object>(), "media_list"); arrVal->IsArray()) {
                    const auto arr = arrVal.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> item;
                        if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                            continue;
                        }
                        const auto   mo        = item.As<v8::Object>();
                        const auto   mediaType = ToInt32(ctx, GetProperty(ctx, mo, "type"));
                        std::string  lloc;
                        std::string  url;
                        std::int32_t w = 0;
                        std::int32_t h = 0;

                        if (mediaType == 1) {
                            if (const auto vid = GetProperty(ctx, mo, "video"); vid->IsObject()) {
                                const auto vo = vid.As<v8::Object>();
                                url           = ToUtf8(iso, GetProperty(ctx, vo, "url"));
                                w             = ToInt32(ctx, GetProperty(ctx, vo, "width"));
                                h             = ToInt32(ctx, GetProperty(ctx, vo, "height"));
                                if (const auto cov = GetProperty(ctx, vo, "cover"); cov->IsObject()) {
                                    const auto co = cov.As<v8::Object>();
                                    lloc          = ToUtf8(iso, GetProperty(ctx, co, "lloc"));
                                    if (const auto dUrl = GetProperty(ctx, co, "default_url"); dUrl->IsObject()) {
                                        const auto uo = dUrl.As<v8::Object>();
                                        if (url.empty()) {
                                            url = ToUtf8(iso, GetProperty(ctx, uo, "url"));
                                        }
                                        if (w <= 0) {
                                            w = ToInt32(ctx, GetProperty(ctx, uo, "width"));
                                        }
                                        if (h <= 0) {
                                            h = ToInt32(ctx, GetProperty(ctx, uo, "height"));
                                        }
                                    }
                                }
                                if (lloc.empty()) {
                                    lloc = ToUtf8(iso, GetProperty(ctx, vo, "id"));
                                }
                            }
                        }
                        if (lloc.empty() && url.empty()) {
                            if (const auto img = GetProperty(ctx, mo, "image"); img->IsObject()) {
                                const auto io = img.As<v8::Object>();
                                lloc          = ToUtf8(iso, GetProperty(ctx, io, "lloc"));
                                if (const auto dUrl = GetProperty(ctx, io, "default_url"); dUrl->IsObject()) {
                                    const auto uo = dUrl.As<v8::Object>();
                                    url           = ToUtf8(iso, GetProperty(ctx, uo, "url"));
                                    w             = ToInt32(ctx, GetProperty(ctx, uo, "width"));
                                    h             = ToInt32(ctx, GetProperty(ctx, uo, "height"));
                                }
                            }
                        }

                        std::int64_t uploaderUin = 0;
                        if (const auto uu = GetProperty(ctx, mo, "upload_user"); uu->IsObject()) {
                            uploaderUin = ToInt64(ctx, GetProperty(ctx, uu.As<v8::Object>(), "uin"));
                        }

                        out.push_back(GroupAlbumMediaInfo{
                                .lloc        = std::move(lloc),
                                .albumId     = albumId,
                                .batchId     = ToUtf8(iso, GetProperty(ctx, mo, "batch_id")),
                                .mediaType   = mediaType,
                                .url         = std::move(url),
                                .width       = w,
                                .height      = h,
                                .uploadTime  = ToInt64(ctx, GetProperty(ctx, mo, "upload_time")),
                                .uploaderUin = uploaderUin,
                        });
                    }
                }
                return out;
            });
}

auto AlbumService::quoteMessageToGroupAlbum(const std::int64_t groupId, std::string albumId, std::string msgId) const
        -> Async::Future<> {
    if (groupId <= 0 || albumId.empty() || msgId.empty()) {
        throw std::runtime_error("Invalid arguments for quoteMessageToGroupAlbum");
    }
    const auto   peer      = Peer::groupPeer(std::to_string(groupId));
    std::int64_t senderUin = 0;
    auto         elems     = NtStore::instance().lookupMediaElementsByMsgId(msgId);
    if (elems.empty()) {
        if (auto fetched = co_await Client().message().getMessage(peer, msgId); fetched && *fetched) {
            senderUin = (*fetched)->senderUin;
        }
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

    if (senderUin <= 0) {
        if (const auto msgRef = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
            senderUin = msgRef->senderUin;
        } else if (auto fetched = co_await Client().message().getMessage(peer, msgId); fetched && *fetched) {
            senderUin = (*fetched)->senderUin;
        }
    }
    if (senderUin <= 0) {
        senderUin = NtStore::instance().getSelfAccount().uin;
    }

    const auto seq = NextServiceSeq();
    if (auto r = co_await CallKernelVoid(
                "AlbumService",
                "quoteToQunAlbum",
                [seq, groupId, albumId = std::move(albumId), mediaUnits = std::move(mediaUnits), senderUin](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto unitsArr = v8::Array::New(iso, static_cast<int>(mediaUnits.size()));
                    for (std::uint32_t i = 0; i < mediaUnits.size(); ++i) {
                        const auto& mu = mediaUnits[i];
                        const auto  u  = v8::Object::New(iso);
                        SetPropertyStr(ctx, u, "media_id", !mu.fileUuid.empty() ? mu.fileUuid : mu.md5);
                        SetPropertyStr(ctx, u, "media_md5", mu.md5);
                        SetPropertyStr(ctx, u, "media_size", std::to_string(mu.fileSize));
                        SetPropertyInt(ctx, u, "media_type", mu.elementType == 5 ? 1 : 0);
                        SetPropertyStr(ctx, u, "uin", std::to_string(senderUin));
                        SetPropertyStr(ctx, u, "ditto_uin", "");
                        SetPropertyStr(ctx, u, "sha1", mu.extraKey);
                        SetPropertyStr(ctx, u, "media_name", mu.fileName);
                        SetPropertyInt(ctx, u, "store_id", 1);
                        SetPropertyInt(ctx, u, "width", mu.width);
                        SetPropertyInt(ctx, u, "height", mu.height);
                        SetPropertyInt(ctx, u, "duration", mu.duration);
                        (void) unitsArr->Set(ctx, i, u);
                    }

                    const auto req = v8::Object::New(iso);
                    SetPropertyInt(ctx, req, "seq", seq);
                    SetProperty(ctx, req, "request_time_line", MakeAlbumReqTimeLine(iso, ctx));
                    SetPropertyStr(ctx, req, "qun_id", std::to_string(groupId));
                    SetPropertyStr(ctx, req, "album_id", albumId);
                    SetPropertyStr(ctx, req, "batch_id", "0");
                    SetProperty(ctx, req, "units", unitsArr);
                    SetPropertyInt(ctx, req, "from", 1);
                    args.emplace_back(req);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
    co_return {};
}

} // namespace CloverNT::Nt
