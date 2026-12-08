#include <CloverNT/Core/Nt/Services/VasServiceInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace VasDetail;

auto NtEngineServiceBackend::getUserVasInfo(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserVasInfo>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    if (!forceRefresh) {
        auto uid = NtStore::instance().getUid(userUin);
        if (uid.empty()) {
            if (auto resolved = co_await resolveUid(userUin); resolved && !resolved->empty()) {
                uid = std::move(*resolved);
            }
        }
        if (!uid.empty()) {
            if (auto mapRes = co_await queryWrapperVasInfoByUids({uid}, false); mapRes && mapRes->contains(uid)) {
                auto item = std::move(mapRes->at(uid));
                if (item.uin <= 0) {
                    item.uin = userUin;
                }
                co_return std::move(item);
            }
        }
    }

    auto pktRes = co_await PacketFallback::queryVasProfileByUins0xfe1_2({userUin});
    if (pktRes && !pktRes->empty()) {
        auto item = std::move(pktRes->front());
        if (item.uin <= 0) {
            item.uin = userUin;
        }
        co_return std::move(item);
    }

    if (auto resolved = co_await resolveUid(userUin); resolved && !resolved->empty()) {
        if (auto mapRes = co_await queryWrapperVasInfoByUids({*resolved}, forceRefresh);
            mapRes && mapRes->contains(*resolved)) {
            auto item = std::move(mapRes->at(*resolved));
            if (item.uin <= 0) {
                item.uin = userUin;
            }
            co_return std::move(item);
        }
    }
    if (!pktRes) {
        co_return unexpected(pktRes.error());
    }
    co_return std::nullopt;
}

auto NtEngineServiceBackend::getUserVasInfoByUid(std::string uid, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserVasInfo>> {
    if (uid.empty()) {
        co_return std::nullopt;
    }
    if (!forceRefresh) {
        if (auto mapRes = co_await queryWrapperVasInfoByUids({uid}, false); mapRes && mapRes->contains(uid)) {
            auto item = std::move(mapRes->at(uid));
            if (item.uin <= 0) {
                if (auto uinRes = co_await resolveUin(uid); uinRes && *uinRes > 0) {
                    item.uin = *uinRes;
                }
            }
            co_return std::move(item);
        }
    }

    auto pktRes = co_await PacketFallback::queryVasProfileByUids0xfe1_8({uid});
    if (pktRes && !pktRes->empty()) {
        auto item = std::move(pktRes->front());
        if (item.uid.empty()) {
            item.uid = uid;
        }
        if (item.uin <= 0) {
            if (auto uinRes = co_await resolveUin(uid); uinRes && *uinRes > 0) {
                item.uin = *uinRes;
            }
        }
        co_return std::move(item);
    }

    if (auto mapRes = co_await queryWrapperVasInfoByUids({uid}, forceRefresh); mapRes && mapRes->contains(uid)) {
        co_return std::move(mapRes->at(uid));
    }
    if (!pktRes) {
        co_return unexpected(pktRes.error());
    }
    co_return std::nullopt;
}

auto NtEngineServiceBackend::getBatchUserVasInfo(std::vector<std::int64_t> userUins, const bool forceRefresh)
        -> Async::Future<std::vector<Nt::UserVasInfo>> {
    std::vector<std::int64_t>        orderedUins;
    std::unordered_set<std::int64_t> seen;
    orderedUins.reserve(userUins.size());
    for (const auto u: userUins) {
        if (u > 0 && seen.insert(u).second) {
            orderedUins.push_back(u);
        }
    }
    if (orderedUins.empty()) {
        co_return std::vector<Nt::UserVasInfo>{};
    }

    std::unordered_map<std::int64_t, Nt::UserVasInfo> byUin;
    std::vector<std::int64_t>                         missingUins;

    if (!forceRefresh) {
        std::vector<std::string>                      cachedUids;
        std::unordered_map<std::string, std::int64_t> uidToUin;
        for (const auto u: orderedUins) {
            if (auto uid = NtStore::instance().getUid(u); !uid.empty()) {
                uidToUin.emplace(uid, u);
                cachedUids.push_back(std::move(uid));
            } else {
                missingUins.push_back(u);
            }
        }
        if (!cachedUids.empty()) {
            auto mapRes = co_await queryWrapperVasInfoByUids(std::move(cachedUids), false);
            for (const auto& [uid, targetUin]: uidToUin) {
                if (mapRes && mapRes->contains(uid)) {
                    auto item = std::move(mapRes->at(uid));
                    if (item.uin <= 0) {
                        item.uin = targetUin;
                    }
                    byUin.emplace(targetUin, std::move(item));
                } else {
                    missingUins.push_back(targetUin);
                }
            }
        }
    } else {
        missingUins = orderedUins;
    }

    if (!missingUins.empty()) {
        if (auto pktRes = co_await PacketFallback::queryVasProfileByUins0xfe1_2(missingUins); pktRes) {
            for (auto& item: *pktRes) {
                if (item.uin > 0) {
                    byUin[item.uin] = std::move(item);
                }
            }
        } else if (byUin.empty()) {
            co_return unexpected(pktRes.error());
        }
    }

    std::vector<Nt::UserVasInfo> out;
    out.reserve(byUin.size());
    for (const auto u: orderedUins) {
        if (const auto it = byUin.find(u); it != byUin.end()) {
            out.push_back(std::move(it->second));
        }
    }
    co_return out;
}

auto NtEngineServiceBackend::getBatchVipUserData(std::vector<std::int64_t> userUins)
        -> Async::Future<std::vector<Nt::VasVipUserData>> {
    std::vector<std::int64_t>        orderedUins;
    std::unordered_set<std::int64_t> seen;
    for (const auto u: userUins) {
        if (u > 0 && seen.insert(u).second) {
            orderedUins.push_back(u);
        }
    }
    if (orderedUins.empty()) {
        co_return std::vector<Nt::VasVipUserData>{};
    }

    std::unordered_map<std::int64_t, Nt::VasVipUserData> byUin;
    if (NtSessionBridge::instance().isSessionReady()) {
        std::vector<std::string> uinStrs;
        uinStrs.reserve(orderedUins.size());
        for (const auto u: orderedUins) {
            uinStrs.push_back(std::to_string(u));
        }
        auto wrapperRes = co_await callKernel<std::vector<Nt::VasVipUserData>>(
                "VasClubService",
                "getUserData",
                [uinStrs](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringArray(iso, ctx, uinStrs));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    std::vector<Nt::VasVipUserData> parsed;
                    if (!val->IsObject()) {
                        return parsed;
                    }
                    const auto arrVal = getProp(ctx, val.As<v8::Object>(), "results");
                    if (!arrVal->IsArray()) {
                        return parsed;
                    }
                    const auto arr = arrVal.As<v8::Array>();
                    parsed.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> ev;
                        if (arr->Get(ctx, i).ToLocal(&ev) && ev->IsObject()) {
                            parsed.push_back(parseVasVipUserDataV8(iso, ctx, ev.As<v8::Object>()));
                        }
                    }
                    return parsed;
                },
                false);
        if (wrapperRes) {
            for (auto& item: *wrapperRes) {
                if (item.uin > 0) {
                    byUin.emplace(item.uin, std::move(item));
                }
            }
        }
    }

    std::vector<std::int64_t> missingUins;
    for (const auto u: orderedUins) {
        if (!byUin.contains(u)) {
            missingUins.push_back(u);
        }
    }

    if (!missingUins.empty()) {
        if (auto ssoRes = co_await PacketFallback::queryVipUserDataSso(missingUins); ssoRes) {
            for (auto& item: *ssoRes) {
                if (item.uin > 0) {
                    byUin[item.uin] = std::move(item);
                }
            }
        } else if (byUin.empty()) {
            co_return unexpected(ssoRes.error());
        }
    }

    std::vector<Nt::VasVipUserData> out;
    out.reserve(byUin.size());
    for (const auto u: orderedUins) {
        if (const auto it = byUin.find(u); it != byUin.end()) {
            out.push_back(std::move(it->second));
        }
    }
    co_return out;
}

auto NtEngineServiceBackend::getVipUserData(const std::int64_t userUin)
        -> Async::Future<std::optional<Nt::VasVipUserData>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    auto list = co_await getBatchVipUserData({userUin});
    if (!list) {
        co_return unexpected(list.error());
    }
    if (list->empty()) {
        co_return std::nullopt;
    }
    co_return std::move(list->front());
}

auto NtEngineServiceBackend::queryVasMaterialUrls(std::vector<Nt::VasMaterialQueryItem> items)
        -> Async::Future<std::vector<Nt::VasMaterialUrlInfo>> {
    return PacketFallback::queryScUpdateMaterialUrls(std::move(items));
}

auto NtEngineServiceBackend::getVasMaterialLocalInfo(const std::int64_t bid, std::string scid)
        -> Async::Future<Nt::VasMaterialLocalInfo> {
    Nt::VasMaterialLocalInfo info{.bid = bid, .scid = scid};
    if (scid.empty()) {
        co_return info;
    }

    if (NtSessionBridge::instance().isSessionReady()) {
        auto wrapperInfo = co_await NtSessionBridge::instance().runAsync<Nt::VasMaterialLocalInfo>(
                [bid, scid](v8::Isolate*                                    iso,
                            const v8::Local<v8::Context>                    ctx,
                            const Async::Promise<Nt::VasMaterialLocalInfo>& p) {
                    Nt::VasMaterialLocalInfo out{.bid = bid, .scid = scid};
                    const auto               svc = resolveKernelService(iso, ctx, "VasSystemUpdateService");
                    if (svc.IsEmpty()) {
                        p.resolve(std::move(out));
                        return;
                    }
                    if (bid > 0) {
                        v8::Local<v8::Value> pArgs[2] = {v8::Number::New(iso, static_cast<double>(bid)),
                                                         v8Str(iso, scid)};
                        if (const auto pathRes = callMethod(ctx, svc, "getResPathByBid", pArgs);
                            pathRes && (*pathRes)->IsString()) {
                            out.localPath = toUtf8(iso, *pathRes);
                        }
                        v8::Local<v8::Value> eArgs[3] = {v8::Number::New(iso, static_cast<double>(bid)),
                                                         v8Str(iso, scid),
                                                         v8::Boolean::New(iso, true)};
                        if (const auto exRes = callMethod(ctx, svc, "isExistByBid", eArgs); exRes) {
                            out.exists = toBool(iso, *exRes, false);
                        }
                    } else {
                        v8::Local<v8::Value> sArgs[1] = {v8Str(iso, scid)};
                        if (const auto pathRes = callMethod(ctx, svc, "getResPath", sArgs);
                            pathRes && (*pathRes)->IsString()) {
                            out.localPath = toUtf8(iso, *pathRes);
                        }
                        if (const auto exRes = callMethod(ctx, svc, "isExist", sArgs); exRes) {
                            out.exists = toBool(iso, *exRes, false);
                        }
                    }
                    p.resolve(std::move(out));
                });
        if (wrapperInfo) {
            info = std::move(*wrapperInfo);
        }
    }

    std::error_code ec;
    if (!info.localPath.empty() && std::filesystem::exists(utf8ToPath(info.localPath), ec) && !ec) {
        info.exists = true;
        co_return info;
    }
    if (const auto fallbackCache = defaultVasCacheFilePath(bid, scid);
        std::filesystem::exists(fallbackCache, ec) && !ec) {
        info.localPath = pathToUtf8(fallbackCache);
        info.exists    = true;
    } else {
        info.exists = false;
    }
    co_return info;
}

auto NtEngineServiceBackend::downloadVasMaterial(const std::int64_t bid,
                                                 std::string        scid,
                                                 std::string        savePath,
                                                 const bool forceUpdate) -> Async::Future<Nt::VasMaterialLocalInfo> {
    if (scid.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "scid cannot be empty"));
    }

    const auto copyIfRequested = [&](Nt::VasMaterialLocalInfo& info) {
        if (!savePath.empty() && info.exists && !info.localPath.empty()) {
            const auto src = utf8ToPath(info.localPath);
            const auto dst = utf8ToPath(savePath);
            if (src != dst) {
                std::error_code ec;
                if (dst.has_parent_path()) {
                    std::filesystem::create_directories(dst.parent_path(), ec);
                }
                if (std::filesystem::is_regular_file(src, ec) && !ec) {
                    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        info.localPath = pathToUtf8(dst);
                    }
                }
            }
        }
    };

    if (!forceUpdate) {
        if (auto local = co_await getVasMaterialLocalInfo(bid, scid); local && local->exists) {
            copyIfRequested(*local);
            co_return std::move(*local);
        }
    }

    if (NtSessionBridge::instance().isSessionReady()) {
        if (bid > 0) {
            (void) co_await callKernel<int>(
                    "VasSystemUpdateService",
                    "startDownloadByBid",
                    [bid, scid, forceUpdate](
                            v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(v8::Number::New(iso, static_cast<double>(bid)));
                        args.emplace_back(v8Str(iso, scid));
                        args.emplace_back(v8::Boolean::New(iso, false));
                        args.emplace_back(v8::Boolean::New(iso, forceUpdate));
                    },
                    [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                    false);
        } else {
            (void) co_await callKernel<int>(
                    "VasSystemUpdateService",
                    "startDownload",
                    [scid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(v8Str(iso, scid));
                    },
                    [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                    false);
        }
        if (auto after = co_await getVasMaterialLocalInfo(bid, scid); after && after->exists) {
            copyIfRequested(*after);
            co_return std::move(*after);
        }
    }

    auto urlList = co_await PacketFallback::queryScUpdateMaterialUrls({Nt::VasMaterialQueryItem{
            .bid        = bid,
            .scid       = scid,
            .curVersion = {},
    }});
    if (!urlList) {
        co_return unexpected(urlList.error());
    }
    std::string cdnUrl;
    for (const auto& item: *urlList) {
        if (!item.url.empty()) {
            cdnUrl = item.url;
            break;
        }
    }
    if (cdnUrl.empty()) {
        co_return unexpected(makeError(
                ErrorCategory::General, CommonErrorCode::NotFound, std::format("no SCUpdate URL found for {}", scid)));
    }

    const auto targetFs = !savePath.empty() ? utf8ToPath(savePath) : defaultVasCacheFilePath(bid, scid);
    auto       dlRes    = co_await downloadUrl(cdnUrl, pathToUtf8(targetFs));
    if (!dlRes) {
        co_return unexpected(dlRes.error());
    }
    co_return Nt::VasMaterialLocalInfo{
            .bid       = bid,
            .scid      = std::move(scid),
            .exists    = true,
            .localPath = std::move(*dlRes),
            .url       = std::move(cdnUrl),
    };
}

auto NtEngineServiceBackend::getAvatarPendantResource(const std::int64_t pendantId, const bool download)
        -> Async::Future<Nt::AvatarPendantResourceInfo> {
    Nt::AvatarPendantResourceInfo out{.pendantId = pendantId};
    if (pendantId <= 0) {
        co_return out;
    }

    const auto staticScid = std::format("pendant.{}.static.png", pendantId);
    const auto animScid   = std::format("pendant.{}.other.zip", pendantId);
    const auto xydataScid = std::format("pendant.{}.xydata", pendantId);

    auto urls = co_await PacketFallback::queryScUpdateMaterialUrls({
            Nt::VasMaterialQueryItem{.bid = 4, .scid = staticScid, .curVersion = {}},
            Nt::VasMaterialQueryItem{.bid = 4, .scid = animScid, .curVersion = {}},
            Nt::VasMaterialQueryItem{.bid = 4, .scid = xydataScid, .curVersion = {}},
    });
    if (urls) {
        for (const auto& u: *urls) {
            if (u.scid == staticScid && !u.url.empty()) {
                out.staticUrl = u.url;
            } else if (u.scid == animScid && !u.url.empty()) {
                out.dynamicZipUrl = u.url;
            } else if (u.scid == xydataScid && !u.url.empty()) {
                out.xydataUrl = u.url;
            }
        }
    }
    if (out.staticUrl.empty()) {
        out.staticUrl = PacketFallback::buildAvatarPendantPreviewUrl(pendantId);
    }

    if (download) {
        if (!out.staticUrl.empty()) {
            const auto staticPath = defaultVasCacheFilePath(4, staticScid);
            if (auto dl = co_await downloadUrl(out.staticUrl, pathToUtf8(staticPath)); dl) {
                out.localStaticPath = std::move(*dl);
            }
        }
        if (!out.dynamicZipUrl.empty()) {
            const auto animPath = defaultVasCacheFilePath(4, animScid);
            if (auto dl = co_await downloadUrl(out.dynamicZipUrl, pathToUtf8(animPath)); dl) {
                out.localDynamicZipPath = std::move(*dl);
            }
        }
    } else {
        if (auto stLocal = co_await getVasMaterialLocalInfo(4, staticScid); stLocal && stLocal->exists) {
            out.localStaticPath = std::move(stLocal->localPath);
        }
        if (auto anLocal = co_await getVasMaterialLocalInfo(4, animScid); anLocal && anLocal->exists) {
            out.localDynamicZipPath = std::move(anLocal->localPath);
        }
    }
    co_return out;
}

auto NtEngineServiceBackend::getUserAvatarPendant(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::AvatarPendantResourceInfo>> {
    auto vas = co_await getUserVasInfo(userUin, forceRefresh);
    if (!vas) {
        co_return unexpected(vas.error());
    }
    if (!vas->has_value() || (*vas)->pendantId <= 0) {
        co_return std::nullopt;
    }
    auto res = co_await getAvatarPendantResource((*vas)->pendantId, false);
    if (!res) {
        co_return unexpected(res.error());
    }
    res->pendantDiyId = (*vas)->pendantDiyId;
    co_return std::move(*res);
}

auto NtEngineServiceBackend::getBubbleResource(const std::int32_t bubbleId, const bool download)
        -> Async::Future<Nt::BubbleResourceInfo> {
    Nt::BubbleResourceInfo out{.bubbleId = bubbleId};
    if (bubbleId <= 0) {
        co_return out;
    }

    const auto cfgScid    = std::format("bubble.ios.{}.config.json", bubbleId);
    const auto staticScid = std::format("bubble.ios.{}.static.zip", bubbleId);
    const auto animScid   = std::format("bubble.ios.{}.other.zip", bubbleId);

    auto urls = co_await PacketFallback::queryScUpdateMaterialUrls({
            Nt::VasMaterialQueryItem{.bid = 2, .scid = cfgScid, .curVersion = {}},
            Nt::VasMaterialQueryItem{.bid = 2, .scid = staticScid, .curVersion = {}},
            Nt::VasMaterialQueryItem{.bid = 2, .scid = animScid, .curVersion = {}},
    });
    if (urls) {
        for (const auto& u: *urls) {
            if (u.scid == cfgScid && !u.url.empty()) {
                out.configUrl = u.url;
            } else if (u.scid == staticScid && !u.url.empty()) {
                out.staticZipUrl = u.url;
            } else if (u.scid == animScid && !u.url.empty()) {
                out.dynamicZipUrl = u.url;
            }
        }
    }

    if (download) {
        if (auto cfgDl = co_await downloadVasMaterial(2, cfgScid, {}, false); cfgDl && cfgDl->exists) {
            out.localConfigPath = std::move(cfgDl->localPath);
        }
        if (auto stDl = co_await downloadVasMaterial(2, staticScid, {}, false); stDl && stDl->exists) {
            out.localStaticPath = std::move(stDl->localPath);
        }
        if (auto anDl = co_await downloadVasMaterial(2, animScid, {}, false); anDl && anDl->exists) {
            out.localDynamicPath = std::move(anDl->localPath);
        }
    } else {
        if (auto cfgLoc = co_await getVasMaterialLocalInfo(0, cfgScid); cfgLoc && cfgLoc->exists) {
            out.localConfigPath = std::move(cfgLoc->localPath);
        } else if (auto cfgLoc2 = co_await getVasMaterialLocalInfo(2, cfgScid); cfgLoc2 && cfgLoc2->exists) {
            out.localConfigPath = std::move(cfgLoc2->localPath);
        }
        if (auto stLoc = co_await getVasMaterialLocalInfo(0, staticScid); stLoc && stLoc->exists) {
            out.localStaticPath = std::move(stLoc->localPath);
        } else if (auto stLoc2 = co_await getVasMaterialLocalInfo(2, staticScid); stLoc2 && stLoc2->exists) {
            out.localStaticPath = std::move(stLoc2->localPath);
        }
        if (auto anLoc = co_await getVasMaterialLocalInfo(0, animScid); anLoc && anLoc->exists) {
            out.localDynamicPath = std::move(anLoc->localPath);
        } else if (auto anLoc2 = co_await getVasMaterialLocalInfo(2, animScid); anLoc2 && anLoc2->exists) {
            out.localDynamicPath = std::move(anLoc2->localPath);
        }
    }

    if (!out.localConfigPath.empty()) {
        out.configJson = readSmallTextFile(utf8ToPath(out.localConfigPath));
    }
    co_return out;
}

auto NtEngineServiceBackend::getNameplateResource(const std::int32_t nameplateId,
                                                  const bool         isAlphabetDiy,
                                                  const bool         preferAvif,
                                                  const bool download) -> Async::Future<Nt::NameplateResourceInfo> {
    auto [bid, scid] = PacketFallback::buildNameplateScid(nameplateId, isAlphabetDiy, preferAvif);
    Nt::NameplateResourceInfo out{
            .nameplateId   = nameplateId,
            .isAlphabetDiy = isAlphabetDiy,
            .bid           = bid,
            .scid          = scid,
    };
    if (nameplateId <= 0 || scid.empty()) {
        co_return out;
    }

    std::vector queries{
            Nt::VasMaterialQueryItem{.bid = bid, .scid = scid, .curVersion = {}},
    };
    std::string fallbackScid;
    if (!isAlphabetDiy && preferAvif) {
        fallbackScid = PacketFallback::buildNameplateScid(nameplateId, false, false).second;
        if (!fallbackScid.empty() && fallbackScid != scid) {
            queries.push_back(Nt::VasMaterialQueryItem{.bid = bid, .scid = fallbackScid, .curVersion = {}});
        }
    }

    if (auto urls = co_await PacketFallback::queryScUpdateMaterialUrls(std::move(queries)); urls) {
        std::string fallbackUrl;
        for (const auto& u: *urls) {
            if (u.scid == scid && !u.url.empty()) {
                out.zipUrl = u.url;
                break;
            }
            if (!fallbackScid.empty() && u.scid == fallbackScid && !u.url.empty()) {
                fallbackUrl = u.url;
            }
        }
        if (out.zipUrl.empty() && !fallbackUrl.empty()) {
            out.scid   = fallbackScid;
            out.zipUrl = std::move(fallbackUrl);
        }
    }

    if (download) {
        if (auto dl = co_await downloadVasMaterial(out.bid, out.scid, {}, false); dl && dl->exists) {
            out.localPath = std::move(dl->localPath);
            if (out.zipUrl.empty()) {
                out.zipUrl = std::move(dl->url);
            }
        }
    } else if (auto loc = co_await getVasMaterialLocalInfo(out.bid, out.scid); loc && loc->exists) {
        out.localPath = std::move(loc->localPath);
    }
    co_return out;
}

} // namespace CloverNT::Core::NtEngine
