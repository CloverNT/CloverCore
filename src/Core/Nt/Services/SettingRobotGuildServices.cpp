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

    [[nodiscard]] auto parseGuildObj(v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> go)
            -> Nt::GuildSummaryInfo {
        auto         guildId = toUtf8(iso, getProp(ctx, go, "guild_id"));
        std::string  guildName;
        std::string  guildNumber;
        std::int64_t memberCount = 0;
        if (const auto gi = getProp(ctx, go, "guild_info"); gi->IsObject()) {
            const auto giObj = gi.As<v8::Object>();
            guildName        = toUtf8(iso, getProp(ctx, giObj, "guild_name"));
            guildNumber      = toUtf8(iso, getProp(ctx, giObj, "guild_number"));
            memberCount      = toInt64(ctx, getProp(ctx, giObj, "member_num"));
        }
        std::int64_t joinTime = 0;
        if (const auto cu = getProp(ctx, go, "cmd_uin_info"); cu->IsObject()) {
            joinTime = toInt64(ctx, getProp(ctx, cu.As<v8::Object>(), "join_time"));
        }
        std::string avatarUrl =
                !guildId.empty() ? std::format("https://groupprohead.gtimg.cn/{}/100", guildId) : std::string{};
        return Nt::GuildSummaryInfo{
                .guildId     = std::move(guildId),
                .guildName   = std::move(guildName),
                .guildNumber = std::move(guildNumber),
                .avatarUrl   = std::move(avatarUrl),
                .memberCount = memberCount,
                .joinTime    = joinTime,
        };
    }

    [[nodiscard]] auto parseGuildChannelObj(v8::Isolate*                 iso,
                                            const v8::Local<v8::Context> ctx,
                                            const std::string&           fallbackGuildId,
                                            const v8::Local<v8::Object>  co) -> Nt::GuildChannelInfo {
        auto gId = toUtf8(iso, getProp(ctx, co, "guild_id"));
        if (gId.empty()) {
            gId = fallbackGuildId;
        }
        std::string categoryId;
        std::string categoryName;
        if (const auto cat = getProp(ctx, co, "category_info"); cat->IsObject()) {
            const auto catObj = cat.As<v8::Object>();
            categoryId        = toUtf8(iso, getProp(ctx, catObj, "category_id"));
            categoryName      = toUtf8(iso, getProp(ctx, catObj, "category_name"));
        }
        return Nt::GuildChannelInfo{
                .guildId      = std::move(gId),
                .channelId    = toUtf8(iso, getProp(ctx, co, "channel_id")),
                .channelName  = toUtf8(iso, getProp(ctx, co, "channel_name")),
                .channelType  = toInt32(ctx, getProp(ctx, co, "channel_type")),
                .categoryId   = std::move(categoryId),
                .categoryName = std::move(categoryName),
        };
    }

    [[nodiscard]] auto extractChannelsFromGuildInitList(v8::Isolate*                 iso,
                                                        const v8::Local<v8::Context> ctx,
                                                        const v8::Local<v8::Value>   initListVal,
                                                        const std::string&           guildId)
            -> std::vector<Nt::GuildChannelInfo> {
        std::vector<Nt::GuildChannelInfo> out;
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
            auto       initGid = toUtf8(iso, getProp(ctx, io, "guild_id"));
            if (initGid.empty()) {
                initGid = toUtf8(iso, getProp(ctx, io, "guildId"));
            }
            if (!guildId.empty() && !initGid.empty() && initGid != guildId) {
                continue;
            }
            const auto chMap = getProp(ctx, io, "channel_map");
            const auto chAlt = !chMap.IsEmpty() && !chMap->IsUndefined() ? chMap : getProp(ctx, io, "channelMap");
            forEachV8MapOrObject(iso, ctx, chAlt, [&](const std::string&, const v8::Local<v8::Value> cv) {
                if (cv->IsObject()) {
                    out.push_back(parseGuildChannelObj(iso, ctx, guildId, cv.As<v8::Object>()));
                }
            });
        }
        return out;
    }

    [[nodiscard]] auto parseRobotArray(v8::Isolate*                 iso,
                                       const v8::Local<v8::Context> ctx,
                                       const v8::Local<v8::Array>   arr) -> std::vector<Nt::RobotFriendInfo> {
        std::vector<Nt::RobotFriendInfo> out;
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                continue;
            }
            const auto ro  = item.As<v8::Object>();
            auto       uid = toUtf8(iso, getProp(ctx, ro, "uid"));
            const auto uin = toInt64(ctx, getProp(ctx, ro, "robotUin"));
            if (!uid.empty() && uin > 0) {
                NtStore::instance().recordUidUin(uid, uin);
            }
            out.push_back(Nt::RobotFriendInfo{
                    .uid       = std::move(uid),
                    .uin       = uin,
                    .name      = toUtf8(iso, getProp(ctx, ro, "name")),
                    .desc      = toUtf8(iso, getProp(ctx, ro, "desc")),
                    .avatarUrl = toUtf8(iso, getProp(ctx, ro, "robotAvatar")),
            });
        }
        return out;
    }

} // namespace

auto NtEngineServiceBackend::getAutoLoginSwitch() -> Async::Future<bool> {
    return callKernel<bool>(
            "SettingService",
            "getAutoLoginSwitch",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return val->IsObject() ? toBool(iso, getProp(ctx, val.As<v8::Object>(), "state"), false) : false;
            });
}

auto NtEngineServiceBackend::setAutoLoginSwitch(const bool enable) -> Async::Future<void> {
    return callKernelVoid("SettingService",
                          "setAutoLoginSwitch",
                          [enable](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Boolean::New(iso, enable));
                          });
}

auto NtEngineServiceBackend::loadUnitedConfig(std::string group) -> Async::Future<std::string> {
    return callKernel<std::string>(
            "UnitedConfigService",
            "loadUnitedConfig",
            [group = std::move(group)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, group));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    if (const auto cfg = getProp(ctx, val.As<v8::Object>(), "configData"); cfg->IsObject()) {
                        if (const auto content = getProp(ctx, cfg.As<v8::Object>(), "content"); content->IsString()) {
                            return toUtf8(iso, content);
                        }
                        return v8ToJson(iso, ctx, cfg).dump();
                    }
                }
                return std::string{"{}"};
            });
}

auto NtEngineServiceBackend::isUnitedConfigSwitchOn(std::string group) -> Async::Future<bool> {
    return callKernel<bool>(
            "UnitedConfigService",
            "isUnitedConfigSwitchOn",
            [group = std::move(group)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, group));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return val->IsObject() ? toBool(iso, getProp(ctx, val.As<v8::Object>(), "isSwitchOn"), false) : false;
            });
}

auto NtEngineServiceBackend::scanStorageCache() -> Async::Future<std::int64_t> {
    return callKernel<std::int64_t>(
            "SettingService",
            "scanCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::int64_t totalBytes = 0;
                if (val->IsObject()) {
                    if (const auto sizesVal = getProp(ctx, val.As<v8::Object>(), "size"); sizesVal->IsArray()) {
                        const auto arr = sizesVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> slot;
                            if (arr->Get(ctx, i).ToLocal(&slot)) {
                                totalBytes += toInt64(ctx, slot, 0);
                            }
                        }
                    }
                }
                return totalBytes;
            },
            false);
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
                                  setPropStr(ctx, cObj, "chatSize", "0");
                                  setPropStr(ctx, cObj, "uid", peers[i].peerUid);
                                  (void) chats->Set(ctx, i, cObj);
                              }
                              args.emplace_back(chats);
                              args.emplace_back(v8::Array::New(iso, 0));
                          });
}

auto NtEngineServiceBackend::getAllRobots() -> Async::Future<std::vector<Nt::RobotFriendInfo>> {
    co_return co_await NtSessionBridge::instance().runAsync<std::vector<Nt::RobotFriendInfo>>(
            [](v8::Isolate*                                            iso,
               const v8::Local<v8::Context>                            ctx,
               const Async::Promise<std::vector<Nt::RobotFriendInfo>>& p) {
                const auto robotSvc = resolveKernelService(iso, ctx, "RobotService");
                if (robotSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RobotService unavailable"));
                    return;
                }
                if (const auto cached = callMethod(ctx, robotSvc, "getAllRobotFriendsFromCache");
                    cached && !cached->IsEmpty() && (*cached)->IsArray()) {
                    if (auto list = parseRobotArray(iso, ctx, cached->As<v8::Array>()); !list.empty()) {
                        p.resolve(std::move(list));
                        return;
                    }
                }

                const auto category = v8::Object::New(iso);
                setPropStr(ctx, category, "categoryId", "0");
                setPropStr(ctx, category, "name", "");
                setPropInt(ctx, category, "pageNum", 50);
                setPropStr(ctx, category, "listenerId", "");

                v8::Local<v8::Value> fArgs[2] = {v8::Boolean::New(iso, true), category};
                const auto           fRes     = callMethod(ctx, robotSvc, "fetchAllRobots", fArgs);
                if (!fRes) {
                    p.reject(fRes.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *fRes,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "fetchAllRobots"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            if (v->IsObject()) {
                                if (const auto arrVal = getProp(c, v.As<v8::Object>(), "Robots"); arrVal->IsArray()) {
                                    p.resolve(parseRobotArray(iso, c, arrVal.As<v8::Array>()));
                                    return;
                                }
                            }
                            p.resolve({});
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
}

auto NtEngineServiceBackend::getRobotFunctions(Nt::Peer peer, const std::int64_t robotUin)
        -> Async::Future<std::string> {
    return callKernel<std::string>(
            "RobotService",
            "getRobotFunctions",
            [peer = std::move(peer),
             robotUin](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto clientInfo = v8::Object::New(iso);
                setPropStr(ctx, clientInfo, "platform", "windows");
                setPropStr(ctx, clientInfo, "version", "");
                setPropInt(ctx, clientInfo, "build_num", 9999);

                const auto req = v8::Object::New(iso);
                if (robotUin > 0) {
                    const std::array uins = {std::to_string(robotUin)};
                    setProp(ctx, req, "uins", makeV8StringArray(iso, ctx, uins));
                } else {
                    setProp(ctx, req, "uins", v8::Array::New(iso, 0));
                }
                setPropInt(ctx, req, "num", 0);
                setProp(ctx, req, "client_info", clientInfo);
                setProp(ctx, req, "tinyids", v8::Array::New(iso, 0));
                setPropInt(ctx, req, "page", 0);
                setPropBool(ctx, req, "full_fetch", false);
                // RobotFeatureScene (nt-enum.js:bn / 53257.js:132): 1=kChannel, 2=kDM, 3=kShare, 4=GROUP, 5=C2C
                std::int32_t scene = 5;
                if (peer.chatType == 2) {
                    scene = 4;
                } else if (peer.chatType == 4) {
                    scene = 1;
                } else if (peer.chatType == 16) {
                    scene = 2;
                }
                setPropInt(ctx, req, "scene", scene);
                setPropInt(ctx, req, "filter", robotUin > 0 ? 0 : 1);
                setPropStr(ctx, req, "bkn", "");

                args.emplace_back(makeV8Peer(iso, ctx, peer));
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return v8ToJson(iso, ctx, val).dump();
            });
}

auto NtEngineServiceBackend::resetRobotConversation(const std::int64_t robotUin) -> Async::Future<void> {
    auto resolved = co_await resolveUid(robotUin);
    if (!resolved || resolved->empty()) {
        throw std::runtime_error("Robot uid not found for resetRobotConversation");
    }
    if (auto r = co_await callKernelVoid("RobotService",
                                         "resetConversation",
                                         [uid = std::move(*resolved)](v8::Isolate*                       iso,
                                                                      const v8::Local<v8::Context>       ctx,
                                                                      std::vector<v8::Local<v8::Value>>& args) {
                                             const auto req = v8::Object::New(iso);
                                             setPropStr(ctx, req, "uid", uid);
                                             setPropBool(ctx, req, "isRestHistory", true);
                                             setPropInt(ctx, req, "chatType", 1);
                                             args.emplace_back(req);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::getGuildSelfProfile() -> Async::Future<Nt::GuildSelfProfile> {
    const auto self   = NtStore::instance().getSelfAccount();
    const auto tinyId = NtStore::instance().getGuildSelfTinyId();

    co_return co_await NtSessionBridge::instance().runAsync<Nt::GuildSelfProfile>(
            [self, tinyId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Nt::GuildSelfProfile>& p) {
                Nt::GuildSelfProfile prof{
                        .tinyId    = tinyId,
                        .nickname  = self.nickname,
                        .avatarUrl = self.avatarUrl,
                };
                const auto guildSvc = resolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.resolve(std::move(prof));
                    return;
                }

                if (!prof.tinyId.empty() && prof.tinyId != "0") {
                    v8::Local<v8::Value> nArgs[1] = {v8Str(iso, prof.tinyId)};
                    if (const auto nVal = callMethod(ctx, guildSvc, "getGuildUserNickname", nArgs);
                        nVal && (*nVal)->IsString()) {
                        if (auto nick = toUtf8(iso, *nVal); !nick.empty()) {
                            prof.nickname = std::move(nick);
                        }
                    }
                }

                const auto fetchRes = callMethod(ctx, guildSvc, "fetchQQNickAndAvatar");
                if (!fetchRes) {
                    p.resolve(std::move(prof));
                    return;
                }
                attachV8PromiseContinuation(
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
                                if (auto basicName = toUtf8(iso, getProp(c, vo, "basicName")); !basicName.empty()) {
                                    prof.nickname = std::move(basicName);
                                }
                                if (const auto avatarMeta = toUtf8(iso, getProp(c, vo, "avatarMeta"));
                                    !avatarMeta.empty()) {
                                    v8::Local<v8::Value> aArgs[2] = {v8Str(iso, avatarMeta), v8::Integer::New(iso, 0)};
                                    std::string          fullUrl;
                                    if (const auto exports = NtSessionBridge::instance().wrapperExports(iso);
                                        !exports.IsEmpty()) {
                                        if (const auto ctor = getProp(c, exports, "NodeIKernelGuildService");
                                            ctor->IsObject()) {
                                            if (const auto u =
                                                        callMethod(c, ctor.As<v8::Object>(), "getFullAvatarUrl", aArgs);
                                                u && (*u)->IsString()) {
                                                fullUrl = toUtf8(iso, *u);
                                            }
                                        }
                                    }
                                    if (fullUrl.empty()) {
                                        if (const auto gSvc = resolveKernelService(iso, c, "GuildService");
                                            !gSvc.IsEmpty()) {
                                            if (const auto u = callMethod(c, gSvc, "getFullAvatarUrl", aArgs);
                                                u && (*u)->IsString()) {
                                                fullUrl = toUtf8(iso, *u);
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

auto NtEngineServiceBackend::getGuildList(const bool forceRefresh) -> Async::Future<std::vector<Nt::GuildSummaryInfo>> {
    if (forceRefresh) {
        (void) co_await callKernel<int>(
                "GuildService",
                "loadGuildAndChannels",
                [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, true));
                },
                [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                false);
    }
    co_return co_await callKernel<std::vector<Nt::GuildSummaryInfo>>(
            "GuildService",
            "getGuildListFromCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::vector<Nt::GuildSummaryInfo> out;
                if (val->IsArray()) {
                    const auto arr = val.As<v8::Array>();
                    out.reserve(arr->Length());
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
}

auto NtEngineServiceBackend::getGuildChannelList(std::string guildId, const bool forceRefresh)
        -> Async::Future<std::vector<Nt::GuildChannelInfo>> {
    if (guildId.empty()) {
        co_return std::vector<Nt::GuildChannelInfo>{};
    }
    if (forceRefresh) {
        co_return co_await callKernel<std::vector<Nt::GuildChannelInfo>>(
                "GuildService",
                "fetchChannelList",
                [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array ids = {guildId};
                    args.emplace_back(makeV8StringArray(iso, ctx, ids));
                },
                [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    if (!val->IsObject()) {
                        return std::vector<Nt::GuildChannelInfo>{};
                    }
                    return extractChannelsFromGuildInitList(
                            iso, ctx, getProp(ctx, val.As<v8::Object>(), "guildInitList"), guildId);
                });
    }

    auto cachedDirect = co_await NtSessionBridge::instance().runAsync<std::vector<Nt::GuildChannelInfo>>(
            [guildId](v8::Isolate*                                             iso,
                      const v8::Local<v8::Context>                             ctx,
                      const Async::Promise<std::vector<Nt::GuildChannelInfo>>& p) {
                const auto guildSvc = resolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GuildService unavailable"));
                    return;
                }
                v8::Local<v8::Value> args[1] = {v8Str(iso, guildId)};
                if (const auto res = callMethod(ctx, guildSvc, "getGuildChannelInfos", args);
                    res && !res->IsEmpty() && (*res)->IsArray()) {
                    const auto                        arr = res->As<v8::Array>();
                    std::vector<Nt::GuildChannelInfo> out;
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> cv;
                        if (arr->Get(ctx, i).ToLocal(&cv) && cv->IsObject()) {
                            out.push_back(parseGuildChannelObj(iso, ctx, guildId, cv.As<v8::Object>()));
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
        co_return unexpected(cachedDirect.error());
    }
    if (!cachedDirect->empty()) {
        co_return std::move(*cachedDirect);
    }

    co_return co_await callKernel<std::vector<Nt::GuildChannelInfo>>(
            "GuildService",
            "getGuildAndChannelListFromCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [guildId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (!val->IsObject()) {
                    return std::vector<Nt::GuildChannelInfo>{};
                }
                return extractChannelsFromGuildInitList(
                        iso, ctx, getProp(ctx, val.As<v8::Object>(), "guildInitList"), guildId);
            },
            false);
}

auto NtEngineServiceBackend::getGuildUserAvatarPendantUrl(std::string tinyId) -> Async::Future<std::string> {
    if (tinyId.empty()) {
        co_return std::string{};
    }
    auto res = co_await NtSessionBridge::instance().runAsync<std::string>(
            [tinyId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto guildSvc = resolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.resolve({});
                    return;
                }
                v8::Local<v8::Value> args[1] = {v8Str(iso, tinyId)};
                if (const auto callRes = callMethod(ctx, guildSvc, "getUserAvatarPendantUrl", args);
                    callRes && !callRes->IsEmpty()) {
                    if ((*callRes)->IsString()) {
                        p.resolve(PacketFallback::buildGuildFullAvatarPendantUrl(toUtf8(iso, *callRes)));
                        return;
                    }
                    if ((*callRes)->IsPromise()) {
                        attachV8PromiseContinuation(
                                iso,
                                ctx,
                                *callRes,
                                [iso, p](const v8::Local<v8::Context>, const v8::Local<v8::Value> v) mutable {
                                    p.resolve(v->IsString()
                                                      ? PacketFallback::buildGuildFullAvatarPendantUrl(toUtf8(iso, v))
                                                      : std::string{});
                                },
                                [p](const std::string&) mutable { p.resolve({}); });
                        return;
                    }
                }
                p.resolve({});
            });
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return *res;
}

auto NtEngineServiceBackend::getGuildBatchUserAvatarPendantUrls(std::vector<std::string> tinyIds)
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
                const auto                         guildSvc = resolveKernelService(iso, ctx, "GuildService");
                if (guildSvc.IsEmpty()) {
                    p.resolve(std::move(out));
                    return;
                }
                v8::Local<v8::Value> args[1]  = {makeV8StringArray(iso, ctx, tinyIds)};
                const auto           parseMap = [&](const v8::Local<v8::Context> c, const v8::Local<v8::Value> val) {
                    std::map<std::string, std::string> m;
                    auto                               src = val;
                    if (val->IsObject() && !val->IsMap()) {
                        if (const auto inner = getProp(c, val.As<v8::Object>(), "avatarPendants");
                            !inner.IsEmpty() && (inner->IsMap() || inner->IsObject())) {
                            src = inner;
                        }
                    }
                    forEachV8MapOrObject(iso, c, src, [&](const std::string& k, const v8::Local<v8::Value> v) {
                        if (!k.empty() && v->IsString()) {
                            m[k] = PacketFallback::buildGuildFullAvatarPendantUrl(toUtf8(iso, v));
                        }
                    });
                    return m;
                };
                if (const auto callRes = callMethod(ctx, guildSvc, "getUserAvatarPendantUrls", args);
                    callRes && !callRes->IsEmpty()) {
                    if ((*callRes)->IsPromise()) {
                        attachV8PromiseContinuation(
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
                    v8::Local<v8::Value> sArgs[1] = {v8Str(iso, tid)};
                    if (const auto r = callMethod(ctx, guildSvc, "getUserAvatarPendantUrl", sArgs);
                        r && (*r)->IsString()) {
                        if (auto url = PacketFallback::buildGuildFullAvatarPendantUrl(toUtf8(iso, *r)); !url.empty()) {
                            out[tid] = std::move(url);
                        }
                    }
                }
                p.resolve(std::move(out));
            });
}

auto NtEngineServiceBackend::getGuildFullAvatarPendantUrl(std::string avatarPendant) -> Async::Future<std::string> {
    if (avatarPendant.empty()) {
        co_return std::string{};
    }
    auto res = co_await NtSessionBridge::instance().runAsync<std::string>(
            [avatarPendant](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                v8::Local<v8::Value> args[1] = {v8Str(iso, avatarPendant)};
                if (const auto exports = NtSessionBridge::instance().wrapperExports(iso); !exports.IsEmpty()) {
                    if (const auto ctor = getProp(ctx, exports, "NodeIKernelGuildService"); ctor->IsObject()) {
                        if (const auto u = callMethod(ctx, ctor.As<v8::Object>(), "getFullAvatarPendantUrl", args);
                            u && (*u)->IsString()) {
                            if (auto s = toUtf8(iso, *u); !s.empty()) {
                                p.resolve(std::move(s));
                                return;
                            }
                        }
                    }
                }
                if (const auto guildSvc = resolveKernelService(iso, ctx, "GuildService"); !guildSvc.IsEmpty()) {
                    if (const auto u = callMethod(ctx, guildSvc, "getFullAvatarPendantUrl", args);
                        u && (*u)->IsString()) {
                        if (auto s = toUtf8(iso, *u); !s.empty()) {
                            p.resolve(std::move(s));
                            return;
                        }
                    }
                }
                p.resolve(PacketFallback::buildGuildFullAvatarPendantUrl(avatarPendant));
            });
    if (res && !res->empty()) {
        co_return *res;
    }
    co_return PacketFallback::buildGuildFullAvatarPendantUrl(avatarPendant);
}

} // namespace CloverNT::Core::NtEngine
