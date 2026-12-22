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

    [[nodiscard]] auto ParseGuildObj(v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> go)
            -> GuildSummaryInfo {
        auto         guildId = ToUtf8(iso, GetProperty(ctx, go, "guild_id"));
        std::string  guildName;
        std::string  guildNumber;
        std::int64_t memberCount = 0;
        if (const auto gi = GetProperty(ctx, go, "guild_info"); gi->IsObject()) {
            const auto giObj = gi.As<v8::Object>();
            guildName        = ToUtf8(iso, GetProperty(ctx, giObj, "guild_name"));
            guildNumber      = ToUtf8(iso, GetProperty(ctx, giObj, "guild_number"));
            memberCount      = ToInt64(ctx, GetProperty(ctx, giObj, "member_num"));
        }
        std::int64_t joinTime = 0;
        if (const auto cu = GetProperty(ctx, go, "cmd_uin_info"); cu->IsObject()) {
            joinTime = ToInt64(ctx, GetProperty(ctx, cu.As<v8::Object>(), "join_time"));
        }
        std::string avatarUrl =
                !guildId.empty() ? std::format("https://groupprohead.gtimg.cn/{}/100", guildId) : std::string{};
        return GuildSummaryInfo{
                .guildId     = std::move(guildId),
                .guildName   = std::move(guildName),
                .guildNumber = std::move(guildNumber),
                .avatarUrl   = std::move(avatarUrl),
                .memberCount = memberCount,
                .joinTime    = joinTime,
        };
    }

    [[nodiscard]] auto ParseGuildChannelObj(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const std::string&           fallbackGuildId,
                                            const v8::Local<v8::Object>  co) -> GuildChannelInfo {
        auto gId = ToUtf8(iso, GetProperty(ctx, co, "guild_id"));
        if (gId.empty()) {
            gId = fallbackGuildId;
        }
        std::string categoryId;
        std::string categoryName;
        if (const auto cat = GetProperty(ctx, co, "category_info"); cat->IsObject()) {
            const auto catObj = cat.As<v8::Object>();
            categoryId        = ToUtf8(iso, GetProperty(ctx, catObj, "category_id"));
            categoryName      = ToUtf8(iso, GetProperty(ctx, catObj, "category_name"));
        }
        return GuildChannelInfo{
                .guildId      = std::move(gId),
                .channelId    = ToUtf8(iso, GetProperty(ctx, co, "channel_id")),
                .channelName  = ToUtf8(iso, GetProperty(ctx, co, "channel_name")),
                .channelType  = ToInt32(ctx, GetProperty(ctx, co, "channel_type")),
                .categoryId   = std::move(categoryId),
                .categoryName = std::move(categoryName),
        };
    }

    [[nodiscard]] auto ExtractChannelsFromGuildInitList(v8::Isolate*                 iso,
                                                        const v8::Local<v8::Context> ctx,
                                                        const v8::Local<v8::Value>   initListVal,
                                                        const std::string& guildId) -> std::vector<GuildChannelInfo> {
        std::vector<GuildChannelInfo> out;
        if (!initListVal->IsArray()) {
            return out;
        }
        const auto initArr = initListVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < initArr->Length(); ++i) {
            v8::Local<v8::Value> iv;
            if (!initArr->Get(ctx, i).ToLocal(&iv) || !iv->IsObject()) {
                continue;
            }
            const auto io      = iv.As<v8::Object>();
            auto       initGid = ToUtf8(iso, GetProperty(ctx, io, "guild_id"));
            if (initGid.empty()) {
                initGid = ToUtf8(iso, GetProperty(ctx, io, "guildId"));
            }
            if (!guildId.empty() && !initGid.empty() && initGid != guildId) {
                continue;
            }
            const auto chMap = GetProperty(ctx, io, "channel_map");
            const auto chAlt = !chMap.IsEmpty() && !chMap->IsUndefined() ? chMap : GetProperty(ctx, io, "channelMap");
            ForEachV8MapOrObject(iso, ctx, chAlt, [&](const std::string&, const v8::Local<v8::Value> cv) {
                if (cv->IsObject()) {
                    out.push_back(ParseGuildChannelObj(iso, ctx, guildId, cv.As<v8::Object>()));
                }
            });
        }
        return out;
    }
} // namespace

auto GuildService::getSelfProfile() const -> Async::Future<GuildSelfProfile> {
    const auto self   = NtStore::instance().getSelfAccount();
    const auto tinyId = NtStore::instance().getGuildSelfTinyId();

    co_return co_await NtSessionBridge::instance().runAsync<GuildSelfProfile>(
            [self,
             tinyId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<GuildSelfProfile>& p) {
                GuildSelfProfile prof{
                        .tinyId    = tinyId,
                        .nickname  = self.nickname,
                        .avatarUrl = self.avatarUrl,
                };
                const auto guildSvc = ResolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.resolve(std::move(prof));
                    return;
                }

                if (!prof.tinyId.empty() && prof.tinyId != "0") {
                    v8::Local<v8::Value> nArgs[1] = {V8Str(iso, prof.tinyId)};
                    if (const auto nVal = CallMethod(ctx, guildSvc, "getGuildUserNickname", nArgs);
                        nVal && (*nVal)->IsString()) {
                        if (auto nick = ToUtf8(iso, *nVal); !nick.empty()) {
                            prof.nickname = std::move(nick);
                        }
                    }
                }

                const auto fetchRes = CallMethod(ctx, guildSvc, "fetchQQNickAndAvatar");
                if (!fetchRes) {
                    p.resolve(std::move(prof));
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *fetchRes,
                        [iso, prof = std::move(prof), p](const v8::Local<v8::Context> c,
                                                         const v8::Local<v8::Value>   v) mutable {
                            if (const auto curTiny = NtStore::instance().getGuildSelfTinyId();
                                !curTiny.empty() && curTiny != "0") {
                                prof.tinyId = curTiny;
                            }
                            if (v->IsObject()) {
                                const auto vo = v.As<v8::Object>();
                                if (auto basicName = ToUtf8(iso, GetProperty(c, vo, "basicName")); !basicName.empty()) {
                                    prof.nickname = std::move(basicName);
                                }
                                if (const auto avatarMeta = ToUtf8(iso, GetProperty(c, vo, "avatarMeta"));
                                    !avatarMeta.empty()) {
                                    v8::Local<v8::Value> aArgs[2] = {V8Str(iso, avatarMeta), v8::Integer::New(iso, 0)};
                                    std::string          fullUrl;
                                    if (const auto exports = NtSessionBridge::instance().wrapperExports(iso);
                                        !exports.IsEmpty()) {
                                        if (const auto ctor = GetProperty(c, exports, "NodeIKernelGuildService");
                                            ctor->IsObject()) {
                                            if (const auto u =
                                                        CallMethod(c, ctor.As<v8::Object>(), "getFullAvatarUrl", aArgs);
                                                u && (*u)->IsString()) {
                                                fullUrl = ToUtf8(iso, *u);
                                            }
                                        }
                                    }
                                    if (fullUrl.empty()) {
                                        if (const auto gSvc = ResolveKernelService(iso, c, "GuildService");
                                            !gSvc.IsEmpty()) {
                                            if (const auto u = CallMethod(c, gSvc, "getFullAvatarUrl", aArgs);
                                                u && (*u)->IsString()) {
                                                fullUrl = ToUtf8(iso, *u);
                                            }
                                        }
                                    }
                                    if (!fullUrl.empty()) {
                                        prof.avatarUrl = std::move(fullUrl);
                                    }
                                }
                            }
                            p.resolve(std::move(prof));
                        },
                        [prof, p](const std::string&) mutable { p.resolve(std::move(prof)); });
            });
}

auto GuildService::getGuildList(const bool forceRefresh) const -> Async::Future<std::vector<GuildSummaryInfo>> {
    if (forceRefresh) {
        (void) co_await CallKernel<int>(
                "GuildService",
                "loadGuildAndChannels",
                [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, true));
                },
                [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                false);
    }
    co_return co_await CallKernel<std::vector<GuildSummaryInfo>>(
            "GuildService",
            "getGuildListFromCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<GuildSummaryInfo> out;
                if (val->IsArray()) {
                    const auto arr = val.As<v8::Array>();
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> gv;
                        if (arr->Get(ctx, i).ToLocal(&gv) && gv->IsObject()) {
                            out.push_back(ParseGuildObj(iso, ctx, gv.As<v8::Object>()));
                        }
                    }
                }
                return out;
            },
            false);
}

auto GuildService::getChannelList(std::string guildId, const bool forceRefresh) const
        -> Async::Future<std::vector<GuildChannelInfo>> {
    if (guildId.empty()) {
        co_return std::vector<GuildChannelInfo>{};
    }
    if (forceRefresh) {
        co_return co_await CallKernel<std::vector<GuildChannelInfo>>(
                "GuildService",
                "fetchChannelList",
                [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array ids = {guildId};
                    args.emplace_back(MakeV8StringArray(iso, ctx, ids));
                },
                [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    if (!val->IsObject()) {
                        return std::vector<GuildChannelInfo>{};
                    }
                    return ExtractChannelsFromGuildInitList(
                            iso, ctx, GetProperty(ctx, val.As<v8::Object>(), "guildInitList"), guildId);
                });
    }

    auto cachedDirect = co_await NtSessionBridge::instance().runAsync<std::vector<GuildChannelInfo>>(
            [guildId](v8::Isolate*                                         iso,
                      const v8::Local<v8::Context>                         ctx,
                      const Async::Promise<std::vector<GuildChannelInfo>>& p) {
                const auto guildSvc = ResolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GuildService unavailable"));
                    return;
                }
                v8::Local<v8::Value> args[1] = {V8Str(iso, guildId)};
                if (const auto res = CallMethod(ctx, guildSvc, "getGuildChannelInfos", args);
                    res && !res->IsEmpty() && (*res)->IsArray()) {
                    const auto                    arr = res->As<v8::Array>();
                    std::vector<GuildChannelInfo> out;
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> cv;
                        if (arr->Get(ctx, i).ToLocal(&cv) && cv->IsObject()) {
                            out.push_back(ParseGuildChannelObj(iso, ctx, guildId, cv.As<v8::Object>()));
                        }
                    }
                    if (!out.empty()) {
                        p.resolve(std::move(out));
                        return;
                    }
                }
                p.resolve({});
            });
    if (!cachedDirect) {
        co_return Unexpected(cachedDirect.error());
    }
    if (!cachedDirect->empty()) {
        co_return std::move(*cachedDirect);
    }

    co_return co_await CallKernel<std::vector<GuildChannelInfo>>(
            "GuildService",
            "getGuildAndChannelListFromCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (!val->IsObject()) {
                    return std::vector<GuildChannelInfo>{};
                }
                return ExtractChannelsFromGuildInitList(
                        iso, ctx, GetProperty(ctx, val.As<v8::Object>(), "guildInitList"), guildId);
            },
            false);
}

auto GuildService::getUserAvatarPendantUrl(std::string tinyId) const -> Async::Future<std::string> {
    if (tinyId.empty()) {
        co_return std::string{};
    }
    auto res = co_await NtSessionBridge::instance().runAsync<std::string>(
            [tinyId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto guildSvc = ResolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.resolve({});
                    return;
                }
                v8::Local<v8::Value> args[1] = {V8Str(iso, tinyId)};
                if (const auto callRes = CallMethod(ctx, guildSvc, "getUserAvatarPendantUrl", args);
                    callRes && !callRes->IsEmpty()) {
                    if ((*callRes)->IsString()) {
                        p.resolve(Protocol::BuildGuildFullAvatarPendantUrl(ToUtf8(iso, *callRes)));
                        return;
                    }
                    if ((*callRes)->IsPromise()) {
                        AttachV8PromiseContinuation(
                                iso,
                                ctx,
                                *callRes,
                                [iso, p](const v8::Local<v8::Context>, const v8::Local<v8::Value> v) mutable {
                                    p.resolve(v->IsString() ? Protocol::BuildGuildFullAvatarPendantUrl(ToUtf8(iso, v))
                                                            : std::string{});
                                },
                                [p](const std::string&) mutable { p.resolve({}); });
                        return;
                    }
                }
                p.resolve({});
            });
    if (!res) {
        co_return Unexpected(res.error());
    }
    co_return *res;
}

auto GuildService::getBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds) const
        -> Async::Future<std::map<std::string, std::string>> {
    std::erase_if(tinyIds, [](const std::string& s) { return s.empty(); });
    if (tinyIds.empty()) {
        co_return std::map<std::string, std::string>{};
    }
    co_return co_await NtSessionBridge::instance().runAsync<std::map<std::string, std::string>>(
            [tinyIds = std::move(tinyIds)](v8::Isolate*                                              iso,
                                           const v8::Local<v8::Context>                              ctx,
                                           const Async::Promise<std::map<std::string, std::string>>& p) {
                std::map<std::string, std::string> out;
                const auto                         guildSvc = ResolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.resolve(std::move(out));
                    return;
                }
                v8::Local<v8::Value> args[1]  = {MakeV8StringArray(iso, ctx, tinyIds)};
                const auto           parseMap = [&](const v8::Local<v8::Context> c, const v8::Local<v8::Value> val) {
                    std::map<std::string, std::string> m;
                    auto                               src = val;
                    if (val->IsObject() && !val->IsMap()) {
                        if (const auto inner = GetProperty(c, val.As<v8::Object>(), "avatarPendants");
                            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
                            src = inner;
                        }
                    }
                    ForEachV8MapOrObject(iso, c, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
                        if (!k.empty() && v->IsString()) {
                            m[k] = Protocol::BuildGuildFullAvatarPendantUrl(ToUtf8(iso, v));
                        }
                    });
                    return m;
                };
                if (const auto callRes = CallMethod(ctx, guildSvc, "getUserAvatarPendantUrls", args);
                    callRes && !callRes->IsEmpty()) {
                    if ((*callRes)->IsPromise()) {
                        AttachV8PromiseContinuation(
                                iso,
                                ctx,
                                *callRes,
                                [parseMap, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                    p.resolve(parseMap(c, v));
                                },
                                [p](const std::string&) mutable { p.resolve({}); });
                        return;
                    }
                    out = parseMap(ctx, *callRes);
                    if (!out.empty()) {
                        p.resolve(std::move(out));
                        return;
                    }
                }
                for (const auto& tid: tinyIds) {
                    v8::Local<v8::Value> sArgs[1] = {V8Str(iso, tid)};
                    if (const auto r = CallMethod(ctx, guildSvc, "getUserAvatarPendantUrl", sArgs);
                        r && (*r)->IsString()) {
                        if (auto url = Protocol::BuildGuildFullAvatarPendantUrl(ToUtf8(iso, *r)); !url.empty()) {
                            out[tid] = std::move(url);
                        }
                    }
                }
                p.resolve(std::move(out));
            });
}

auto GuildService::getFullAvatarPendantUrl(std::string avatarPendant) const -> Async::Future<std::string> {
    if (avatarPendant.empty()) {
        co_return std::string{};
    }
    auto res = co_await NtSessionBridge::instance().runAsync<std::string>(
            [avatarPendant](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                v8::Local<v8::Value> args[1] = {V8Str(iso, avatarPendant)};
                if (const auto exports = NtSessionBridge::instance().wrapperExports(iso); !exports.IsEmpty()) {
                    if (const auto ctor = GetProperty(ctx, exports, "NodeIKernelGuildService"); ctor->IsObject()) {
                        if (const auto u = CallMethod(ctx, ctor.As<v8::Object>(), "getFullAvatarPendantUrl", args);
                            u && (*u)->IsString()) {
                            if (auto s = ToUtf8(iso, *u); !s.empty()) {
                                p.resolve(std::move(s));
                                return;
                            }
                        }
                    }
                }
                if (const auto guildSvc = ResolveKernelService(iso, ctx, "GuildService"); !guildSvc.IsEmpty()) {
                    if (const auto u = CallMethod(ctx, guildSvc, "getFullAvatarPendantUrl", args);
                        u && (*u)->IsString()) {
                        if (auto s = ToUtf8(iso, *u); !s.empty()) {
                            p.resolve(std::move(s));
                            return;
                        }
                    }
                }
                p.resolve(Protocol::BuildGuildFullAvatarPendantUrl(avatarPendant));
            });
    if (res && !res->empty()) {
        co_return *res;
    }
    co_return Protocol::BuildGuildFullAvatarPendantUrl(avatarPendant);
}

} // namespace CloverNT::Nt
