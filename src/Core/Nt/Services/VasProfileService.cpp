#include <CloverNT/Core/Nt/Services/VasServiceInternal.hpp>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::VasDetail;

auto VasService::getUserVasInfo(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<UserVasInfo>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    if (!forceRefresh) {
        auto uid = NtStore::instance().getUid(userUin);
        if (uid.empty()) {
            if (auto resolved = co_await Client().user().resolveUid(userUin); resolved && !resolved->empty()) {
                uid = std::move(*resolved);
            }
        }
        if (!uid.empty()) {
            if (auto mapRes = co_await QueryWrapperVasInfoByUids({uid}, false); mapRes && mapRes->contains(uid)) {
                auto item = std::move(mapRes->at(uid));
                if (item.uin <= 0) {
                    item.uin = userUin;
                }
                co_return std::move(item);
            }
        }
    }

    auto pktRes = co_await Protocol::QueryVasProfileByUins0xfe1_2({userUin});
    if (pktRes && !pktRes->empty()) {
        auto item = std::move(pktRes->front());
        if (item.uin <= 0) {
            item.uin = userUin;
        }
        co_return std::move(item);
    }

    if (auto resolved = co_await Client().user().resolveUid(userUin); resolved && !resolved->empty()) {
        if (auto mapRes = co_await QueryWrapperVasInfoByUids({*resolved}, forceRefresh);
            mapRes && mapRes->contains(*resolved)) {
            auto item = std::move(mapRes->at(*resolved));
            if (item.uin <= 0) {
                item.uin = userUin;
            }
            co_return std::move(item);
        }
    }
    if (!pktRes) {
        co_return Unexpected(pktRes.error());
    }
    co_return std::nullopt;
}

auto VasService::getUserVasInfoByUid(std::string uid, const bool forceRefresh) const
        -> Async::Future<std::optional<UserVasInfo>> {
    if (uid.empty()) {
        co_return std::nullopt;
    }
    if (!forceRefresh) {
        if (auto mapRes = co_await QueryWrapperVasInfoByUids({uid}, false); mapRes && mapRes->contains(uid)) {
            auto item = std::move(mapRes->at(uid));
            if (item.uin <= 0) {
                if (auto uinRes = co_await Client().user().resolveUin(uid); uinRes && *uinRes > 0) {
                    item.uin = *uinRes;
                }
            }
            co_return std::move(item);
        }
    }

    auto pktRes = co_await Protocol::QueryVasProfileByUids0xfe1_8({uid});
    if (pktRes && !pktRes->empty()) {
        auto item = std::move(pktRes->front());
        if (item.uid.empty()) {
            item.uid = uid;
        }
        if (item.uin <= 0) {
            if (auto uinRes = co_await Client().user().resolveUin(uid); uinRes && *uinRes > 0) {
                item.uin = *uinRes;
            }
        }
        co_return std::move(item);
    }

    if (auto mapRes = co_await QueryWrapperVasInfoByUids({uid}, forceRefresh); mapRes && mapRes->contains(uid)) {
        co_return std::move(mapRes->at(uid));
    }
    if (!pktRes) {
        co_return Unexpected(pktRes.error());
    }
    co_return std::nullopt;
}

auto VasService::getBatchUserVasInfo(std::vector<std::int64_t> userUins, const bool forceRefresh) const
        -> Async::Future<std::vector<UserVasInfo>> {
    std::vector<std::int64_t>        orderedUins;
    std::unordered_set<std::int64_t> seen;
    orderedUins.reserve(userUins.size());
    for (const auto u: userUins) {
        if (u > 0 && seen.insert(u).second) {
            orderedUins.push_back(u);
        }
    }
    if (orderedUins.empty()) {
        co_return std::vector<UserVasInfo>{};
    }

    std::unordered_map<std::int64_t, UserVasInfo> byUin;
    std::vector<std::int64_t>                     missingUins;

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
            auto mapRes = co_await QueryWrapperVasInfoByUids(std::move(cachedUids), false);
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
        if (auto pktRes = co_await Protocol::QueryVasProfileByUins0xfe1_2(missingUins); pktRes) {
            for (auto& item: *pktRes) {
                if (item.uin > 0) {
                    byUin[item.uin] = std::move(item);
                }
            }
        } else if (byUin.empty()) {
            co_return Unexpected(pktRes.error());
        }
    }

    std::vector<UserVasInfo> out;
    out.reserve(byUin.size());
    for (const auto u: orderedUins) {
        if (const auto it = byUin.find(u); it != byUin.end()) {
            out.push_back(std::move(it->second));
        }
    }
    co_return out;
}

auto VasService::getBatchVipUserData(std::vector<std::int64_t> userUins) const
        -> Async::Future<std::vector<VasVipUserData>> {
    std::vector<std::int64_t>        orderedUins;
    std::unordered_set<std::int64_t> seen;
    for (const auto u: userUins) {
        if (u > 0 && seen.insert(u).second) {
            orderedUins.push_back(u);
        }
    }
    if (orderedUins.empty()) {
        co_return std::vector<VasVipUserData>{};
    }

    std::unordered_map<std::int64_t, VasVipUserData> byUin;
    if (NtSessionBridge::instance().isSessionReady()) {
        std::vector<std::string> uinStrs;
        uinStrs.reserve(orderedUins.size());
        for (const auto u: orderedUins) {
            uinStrs.push_back(std::to_string(u));
        }
        auto wrapperRes = co_await CallKernel<std::vector<VasVipUserData>>(
                "VasClubService",
                "getUserData",
                [uinStrs](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8StringArray(iso, ctx, uinStrs));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    std::vector<VasVipUserData> parsed;
                    if (!val->IsObject()) {
                        return parsed;
                    }
                    const auto arrVal = GetProperty(ctx, val.As<v8::Object>(), "results");
                    if (!arrVal->IsArray()) {
                        return parsed;
                    }
                    const auto arr = arrVal.As<v8::Array>();
                    parsed.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> ev;
                        if (arr->Get(ctx, i).ToLocal(&ev) && ev->IsObject()) {
                            parsed.push_back(ParseVasVipUserDataV8(iso, ctx, ev.As<v8::Object>()));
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
        if (auto ssoRes = co_await Protocol::QueryVipUserDataSso(missingUins); ssoRes) {
            for (auto& item: *ssoRes) {
                if (item.uin > 0) {
                    byUin[item.uin] = std::move(item);
                }
            }
        } else if (byUin.empty()) {
            co_return Unexpected(ssoRes.error());
        }
    }

    std::vector<VasVipUserData> out;
    out.reserve(byUin.size());
    for (const auto u: orderedUins) {
        if (const auto it = byUin.find(u); it != byUin.end()) {
            out.push_back(std::move(it->second));
        }
    }
    co_return out;
}

auto VasService::getVipUserData(const std::int64_t userUin) const -> Async::Future<std::optional<VasVipUserData>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    auto list = co_await getBatchVipUserData({userUin});
    if (!list) {
        co_return Unexpected(list.error());
    }
    if (list->empty()) {
        co_return std::nullopt;
    }
    co_return std::move(list->front());
}

auto VasService::queryMaterialUrls(std::vector<VasMaterialQueryItem> items) const
        -> Async::Future<std::vector<VasMaterialUrlInfo>> {
    return Protocol::QueryScUpdateMaterialUrls(std::move(items));
}

auto VasService::getMaterialLocalInfo(const std::int64_t bid, std::string scid) const
        -> Async::Future<VasMaterialLocalInfo> {
    VasMaterialLocalInfo info{.bid = bid, .scid = scid};
    if (scid.empty()) {
        co_return info;
    }

    if (NtSessionBridge::instance().isSessionReady()) {
        if (bid > 0) {
            auto exRes = co_await CallKernel<bool>(
                    "VasSystemUpdateService",
                    "isExistByBid",
                    [bid, scid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(v8::Number::New(iso, static_cast<double>(bid)));
                        args.emplace_back(V8Str(iso, scid));
                        args.emplace_back(v8::Boolean::New(iso, true));
                    },
                    [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                        return ToBool(iso, val, false);
                    },
                    false);
            if (exRes) {
                info.exists = *exRes;
            }
            auto pathRes = co_await CallKernel<std::string>(
                    "VasSystemUpdateService",
                    "getResPathByBid",
                    [bid, scid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(v8::Number::New(iso, static_cast<double>(bid)));
                        args.emplace_back(V8Str(iso, scid));
                    },
                    [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                        return val->IsString() ? ToUtf8(iso, val) : std::string{};
                    },
                    false);
            if (pathRes && !pathRes->empty()) {
                info.localPath = std::move(*pathRes);
            }
        } else {
            auto exRes = co_await CallKernel<bool>(
                    "VasSystemUpdateService",
                    "isExist",
                    [scid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(V8Str(iso, scid));
                    },
                    [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                        return ToBool(iso, val, false);
                    },
                    false);
            if (exRes) {
                info.exists = *exRes;
            }
            auto pathRes = co_await CallKernel<std::string>(
                    "VasSystemUpdateService",
                    "getResPath",
                    [scid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(V8Str(iso, scid));
                    },
                    [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                        return val->IsString() ? ToUtf8(iso, val) : std::string{};
                    },
                    false);
            if (pathRes && !pathRes->empty()) {
                info.localPath = std::move(*pathRes);
            }
        }
    }

    std::error_code ec;
    if (info.exists && !info.localPath.empty() && std::filesystem::exists(Utf8ToPath(info.localPath), ec) && !ec) {
        co_return info;
    }
    ec.clear();
    if (const auto fallbackCache = DefaultVasCacheFilePath(bid, scid);
        std::filesystem::exists(fallbackCache, ec) && !ec) {
        info.localPath = PathToUtf8(fallbackCache);
        info.exists    = true;
    } else {
        info.localPath.clear();
        info.exists = false;
    }
    co_return info;
}

auto VasService::downloadMaterial(const std::int64_t bid,
                                  std::string        scid,
                                  std::string        savePath,
                                  const bool         forceUpdate) const -> Async::Future<VasMaterialLocalInfo> {
    if (scid.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "scid cannot be empty"));
    }

    const auto copyIfRequested = [&](VasMaterialLocalInfo& info) {
        if (!savePath.empty() && info.exists && !info.localPath.empty()) {
            const auto src = Utf8ToPath(info.localPath);
            const auto dst = Utf8ToPath(savePath);
            if (src != dst) {
                std::error_code ec;
                if (dst.has_parent_path()) {
                    std::filesystem::create_directories(dst.parent_path(), ec);
                }
                ec.clear();
                if (std::filesystem::is_regular_file(src, ec) && !ec) {
                    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        info.localPath = PathToUtf8(dst);
                    }
                } else if (ec.clear(); std::filesystem::is_directory(src, ec) && !ec) {
                    std::filesystem::copy(src,
                                          dst,
                                          std::filesystem::copy_options::recursive |
                                                  std::filesystem::copy_options::overwrite_existing,
                                          ec);
                    if (!ec) {
                        info.localPath = PathToUtf8(dst);
                    }
                }
            }
        }
    };

    if (!forceUpdate) {
        if (auto local = co_await getMaterialLocalInfo(bid, scid); local && local->exists) {
            copyIfRequested(*local);
            co_return std::move(*local);
        }
    }

    if (NtSessionBridge::instance().isSessionReady()) {
        if (bid > 0) {
            (void) co_await CallKernel<int>(
                    "VasSystemUpdateService",
                    "startDownloadByBid",
                    [bid, scid, forceUpdate](
                            v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(v8::Number::New(iso, static_cast<double>(bid)));
                        args.emplace_back(V8Str(iso, scid));
                        args.emplace_back(v8::Boolean::New(iso, true));
                        args.emplace_back(v8::Boolean::New(iso, forceUpdate));
                    },
                    [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                    false);
        } else {
            (void) co_await CallKernel<int>(
                    "VasSystemUpdateService",
                    "startDownload",
                    [scid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                        args.emplace_back(V8Str(iso, scid));
                    },
                    [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                    false);
        }
        if (auto after = co_await getMaterialLocalInfo(bid, scid); after && after->exists) {
            copyIfRequested(*after);
            co_return std::move(*after);
        }
    }

    auto urlList = co_await Protocol::QueryScUpdateMaterialUrls({VasMaterialQueryItem{
            .bid        = bid,
            .scid       = scid,
            .curVersion = {},
    }});
    if (!urlList) {
        co_return Unexpected(urlList.error());
    }
    std::string cdnUrl;
    for (const auto& item: *urlList) {
        if (item.code == 0 && !item.url.empty()) {
            cdnUrl = item.url;
            break;
        }
    }
    if (cdnUrl.empty()) {
        co_return Unexpected(MakeError(
                ErrorCategory::General, CommonErrorCode::NotFound, std::format("no SCUpdate URL found for {}", scid)));
    }

    const auto targetFs = !savePath.empty() ? Utf8ToPath(savePath) : DefaultVasCacheFilePath(bid, scid);
    auto       dlRes    = co_await Client().file().downloadUrl(cdnUrl, PathToUtf8(targetFs));
    if (!dlRes) {
        co_return Unexpected(dlRes.error());
    }
    co_return VasMaterialLocalInfo{
            .bid       = bid,
            .scid      = std::move(scid),
            .exists    = true,
            .localPath = std::move(*dlRes),
            .url       = std::move(cdnUrl),
    };
}

auto VasService::getAvatarPendantResource(const std::int64_t pendantId, const bool download) const
        -> Async::Future<AvatarPendantResourceInfo> {
    AvatarPendantResourceInfo out{.pendantId = pendantId};
    if (pendantId <= 0) {
        co_return out;
    }

    const auto avifScid = std::format("pendant.{}.other.avif.zip", pendantId);
    const auto zipScid  = std::format("pendant.{}.other.zip", pendantId);

    out.localStaticPath = FindCachedPendantImagePath(pendantId);
    if (download && !out.localStaticPath.empty()) {
        std::error_code ec;
        for (const auto& scid: {avifScid, zipScid}) {
            const auto cachedArchive = DefaultVasCacheFilePath(4, scid);
            if (std::filesystem::exists(cachedArchive, ec) && !ec) {
                out.localDynamicZipPath = PathToUtf8(cachedArchive);
                break;
            }
        }
        co_return out;
    }

    std::string avifZipUrl;
    std::string otherZipUrl;
    bool        avifNotFound = false;
    bool        zipNotFound  = false;

    if (auto urls = co_await Protocol::QueryScUpdateMaterialUrls({
                VasMaterialQueryItem{.bid = 4, .scid = avifScid, .curVersion = {}},
                VasMaterialQueryItem{.bid = 4, .scid = zipScid, .curVersion = {}},
        });
        urls) {
        for (const auto& u: *urls) {
            if (u.scid == avifScid) {
                if (u.code == 0 && !u.url.empty()) {
                    avifZipUrl = u.url;
                } else if (u.code == -20002 || u.code == -20011) {
                    avifNotFound = true;
                }
            } else if (u.scid == zipScid) {
                if (u.code == 0 && !u.url.empty()) {
                    otherZipUrl = u.url;
                } else if (u.code == -20002 || u.code == -20011) {
                    zipNotFound = true;
                }
            }
        }
    }

    out.dynamicZipUrl = !avifZipUrl.empty() ? avifZipUrl : otherZipUrl;
    if (out.dynamicZipUrl.empty() && avifNotFound && zipNotFound) {
        out.staticUrl = Protocol::BuildAvatarPendantPreviewUrl(pendantId);
    }

    for (const auto& scid: {avifScid, zipScid}) {
        if (auto loc = co_await getMaterialLocalInfo(4, scid); loc && loc->exists && !loc->localPath.empty()) {
            if (out.localDynamicZipPath.empty()) {
                out.localDynamicZipPath = loc->localPath;
            }
            if (out.localStaticPath.empty()) {
                out.localStaticPath = ExtractPendantImageFromLocalPath(pendantId, Utf8ToPath(loc->localPath));
            }
            if (!out.localStaticPath.empty()) {
                break;
            }
        }
    }

    if (!download) {
        co_return out;
    }

    const std::array<std::pair<std::string, std::string>, 2> candidates = {{
            {avifScid, avifZipUrl},
            {zipScid, otherZipUrl},
    }};
    for (const auto& [scid, cdnUrl]: candidates) {
        if (!out.localStaticPath.empty()) {
            break;
        }
        if (cdnUrl.empty() && avifNotFound && scid == avifScid) {
            continue;
        }
        if (cdnUrl.empty() && zipNotFound && scid == zipScid) {
            continue;
        }

        if (!cdnUrl.empty()) {
            const auto archivePath = DefaultVasCacheFilePath(4, scid);
            if (auto dl = co_await Client().file().downloadUrl(cdnUrl, PathToUtf8(archivePath)); dl && !dl->empty()) {
                out.localStaticPath = ExtractPendantImageFromLocalPath(pendantId, Utf8ToPath(*dl));
                if (!out.localStaticPath.empty()) {
                    if (out.localDynamicZipPath.empty()) {
                        out.localDynamicZipPath = *dl;
                    }
                    break;
                }
                std::error_code remEc;
                std::filesystem::remove(Utf8ToPath(*dl), remEc);
            }
        }

        if (auto mat = co_await downloadMaterial(4, scid, {}, true); mat && mat->exists && !mat->localPath.empty()) {
            if (out.localDynamicZipPath.empty()) {
                out.localDynamicZipPath = mat->localPath;
            }
            if (out.dynamicZipUrl.empty() && !mat->url.empty()) {
                out.dynamicZipUrl = mat->url;
            }
            out.localStaticPath = ExtractPendantImageFromLocalPath(pendantId, Utf8ToPath(mat->localPath));
            if (!out.localStaticPath.empty()) {
                break;
            }
        }
    }

    if (out.localStaticPath.empty()) {
        const auto legacyUrl =
                !out.staticUrl.empty() ? out.staticUrl : Protocol::BuildAvatarPendantPreviewUrl(pendantId);
        if (!legacyUrl.empty()) {
            const auto tmpLegacy = DefaultVasCacheFilePath(4, std::format("pendant.{}.legacy.tmp", pendantId));
            if (auto dl = co_await Client().file().downloadUrl(legacyUrl, PathToUtf8(tmpLegacy)); dl && !dl->empty()) {
                const auto tmpFs = Utf8ToPath(*dl);
                if (const auto img = InspectImageFile(tmpFs); img.valid && img.extension == "png") {
                    const auto      finalPng = DefaultPendantImageCachePath(pendantId, "png");
                    std::error_code ec;
                    std::filesystem::rename(tmpFs, finalPng, ec);
                    if (ec) {
                        ec.clear();
                        std::filesystem::copy_file(
                                tmpFs, finalPng, std::filesystem::copy_options::overwrite_existing, ec);
                        std::error_code remEc;
                        std::filesystem::remove(tmpFs, remEc);
                    }
                    if (!ec) {
                        out.localStaticPath = PathToUtf8(finalPng);
                        out.staticUrl       = legacyUrl;
                    }
                } else {
                    std::error_code remEc;
                    std::filesystem::remove(tmpFs, remEc);
                    out.staticUrl.clear();
                }
            } else {
                out.staticUrl.clear();
            }
        }
    }

    co_return out;
}

auto VasService::getUserAvatarPendant(const std::int64_t userUin, const bool forceRefresh) const
        -> Async::Future<std::optional<AvatarPendantResourceInfo>> {
    auto vas = co_await getUserVasInfo(userUin, forceRefresh);
    if (!vas) {
        co_return Unexpected(vas.error());
    }
    if (!vas->has_value() || (*vas)->pendantId <= 0) {
        co_return std::nullopt;
    }
    auto res = co_await getAvatarPendantResource((*vas)->pendantId, false);
    if (!res) {
        co_return Unexpected(res.error());
    }
    res->pendantDiyId = (*vas)->pendantDiyId;
    co_return std::move(*res);
}

auto VasService::getBubbleResource(const std::int32_t bubbleId, const bool download) const
        -> Async::Future<BubbleResourceInfo> {
    BubbleResourceInfo out{.bubbleId = bubbleId};
    if (bubbleId <= 0) {
        co_return out;
    }

    const auto cfgScid    = std::format("bubble.ios.{}.config.json", bubbleId);
    const auto staticScid = std::format("bubble.ios.{}.static.zip", bubbleId);
    const auto animScid   = std::format("bubble.ios.{}.other.zip", bubbleId);

    auto urls = co_await Protocol::QueryScUpdateMaterialUrls({
            VasMaterialQueryItem{.bid = 2, .scid = cfgScid, .curVersion = {}},
            VasMaterialQueryItem{.bid = 2, .scid = staticScid, .curVersion = {}},
            VasMaterialQueryItem{.bid = 2, .scid = animScid, .curVersion = {}},
    });
    if (urls) {
        for (const auto& u: *urls) {
            if (u.code != 0 || u.url.empty()) {
                continue;
            }
            if (u.scid == cfgScid) {
                out.configUrl = u.url;
            } else if (u.scid == staticScid) {
                out.staticZipUrl = u.url;
            } else if (u.scid == animScid) {
                out.dynamicZipUrl = u.url;
            }
        }
    }

    if (download) {
        if (auto cfgDl = co_await downloadMaterial(2, cfgScid, {}, false); cfgDl && cfgDl->exists) {
            out.localConfigPath = std::move(cfgDl->localPath);
        }
        if (auto stDl = co_await downloadMaterial(2, staticScid, {}, false); stDl && stDl->exists) {
            out.localStaticPath = std::move(stDl->localPath);
        }
        if (auto anDl = co_await downloadMaterial(2, animScid, {}, false); anDl && anDl->exists) {
            out.localDynamicPath = std::move(anDl->localPath);
        }
    } else {
        if (auto cfgLoc = co_await getMaterialLocalInfo(0, cfgScid); cfgLoc && cfgLoc->exists) {
            out.localConfigPath = std::move(cfgLoc->localPath);
        } else if (auto cfgLoc2 = co_await getMaterialLocalInfo(2, cfgScid); cfgLoc2 && cfgLoc2->exists) {
            out.localConfigPath = std::move(cfgLoc2->localPath);
        }
        if (auto stLoc = co_await getMaterialLocalInfo(0, staticScid); stLoc && stLoc->exists) {
            out.localStaticPath = std::move(stLoc->localPath);
        } else if (auto stLoc2 = co_await getMaterialLocalInfo(2, staticScid); stLoc2 && stLoc2->exists) {
            out.localStaticPath = std::move(stLoc2->localPath);
        }
        if (auto anLoc = co_await getMaterialLocalInfo(0, animScid); anLoc && anLoc->exists) {
            out.localDynamicPath = std::move(anLoc->localPath);
        } else if (auto anLoc2 = co_await getMaterialLocalInfo(2, animScid); anLoc2 && anLoc2->exists) {
            out.localDynamicPath = std::move(anLoc2->localPath);
        }
    }

    if (!out.localConfigPath.empty()) {
        out.configJson = ReadSmallTextFile(Utf8ToPath(out.localConfigPath));
    }
    co_return out;
}

auto VasService::getNameplateResource(const std::int32_t nameplateId,
                                      const bool         isAlphabetDiy,
                                      const bool         preferAvif,
                                      const bool         download) const -> Async::Future<NameplateResourceInfo> {
    auto [bid, scid] = Protocol::BuildNameplateScid(nameplateId, isAlphabetDiy, preferAvif);
    NameplateResourceInfo out{
            .nameplateId   = nameplateId,
            .isAlphabetDiy = isAlphabetDiy,
            .bid           = bid,
            .scid          = scid,
    };
    if (nameplateId <= 0 || scid.empty()) {
        co_return out;
    }

    std::vector queries{
            VasMaterialQueryItem{.bid = bid, .scid = scid, .curVersion = {}},
    };
    std::string fallbackScid;
    if (!isAlphabetDiy && preferAvif) {
        fallbackScid = Protocol::BuildNameplateScid(nameplateId, false, false).second;
        if (!fallbackScid.empty() && fallbackScid != scid) {
            queries.push_back(VasMaterialQueryItem{.bid = bid, .scid = fallbackScid, .curVersion = {}});
        }
    }

    if (auto urls = co_await Protocol::QueryScUpdateMaterialUrls(std::move(queries)); urls) {
        std::string fallbackUrl;
        for (const auto& u: *urls) {
            if (u.code != 0 || u.url.empty()) {
                continue;
            }
            if (u.scid == scid) {
                out.zipUrl = u.url;
                break;
            }
            if (!fallbackScid.empty() && u.scid == fallbackScid) {
                fallbackUrl = u.url;
            }
        }
        if (out.zipUrl.empty() && !fallbackUrl.empty()) {
            out.scid   = fallbackScid;
            out.zipUrl = std::move(fallbackUrl);
        }
    }

    if (download) {
        if (auto dl = co_await downloadMaterial(out.bid, out.scid, {}, false); dl && dl->exists) {
            out.localPath = std::move(dl->localPath);
            if (out.zipUrl.empty()) {
                out.zipUrl = std::move(dl->url);
            }
        }
    } else if (auto loc = co_await getMaterialLocalInfo(out.bid, out.scid); loc && loc->exists) {
        out.localPath = std::move(loc->localPath);
    }
    co_return out;
}

} // namespace CloverNT::Nt
