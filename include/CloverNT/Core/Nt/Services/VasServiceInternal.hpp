#pragma once

#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>


namespace CloverNT::Core::Nt::VasDetail {

constexpr std::int32_t kSettingKeyFont               = 15;
constexpr std::int32_t kSettingKeyUseMyFont          = 16;
constexpr std::int32_t kSettingKeyFontSize           = 34;
constexpr std::int32_t kSettingKeyVasBubble          = 62;
constexpr std::int32_t kSettingKeyPersonalizedBubble = 103;

[[nodiscard]] inline auto SanitizeCacheFileName(const std::string_view raw) -> std::string {
    std::string out;
    out.reserve(raw.size());
    for (const char ch: raw) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' ||
            ch == '_' || ch == '-') {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

inline void PruneVasCacheDirIfNeeded(const std::filesystem::path& rootDir) noexcept {
    static std::atomic<std::int64_t> sLastPruneMs{0};
    const auto                       nowMs  = NowEpochMillis();
    auto                             prevMs = sLastPruneMs.load(std::memory_order_relaxed);
    if (prevMs != 0 && nowMs - prevMs < 600'000) {
        return;
    }
    if (!sLastPruneMs.compare_exchange_strong(prevMs, nowMs, std::memory_order_acq_rel)) {
        return;
    }
    constexpr std::size_t   kMaxFiles = 512;
    constexpr std::uint64_t kMaxBytes = 64ULL * 1024ULL * 1024ULL;
    const auto              cutoff    = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * 7);

    struct FileEntry {
        std::filesystem::path           path;
        std::filesystem::file_time_type mtime;
        std::uint64_t                   size{};
    };
    std::vector<FileEntry> files;
    std::uint64_t          totalBytes = 0;
    for (std::error_code ec; const auto& entry: std::filesystem::recursive_directory_iterator(rootDir, ec)) {
        if (ec) {
            break;
        }
        std::error_code fe;
        if (!entry.is_regular_file(fe) || fe) {
            continue;
        }
        const auto mtime = entry.last_write_time(fe);
        if (fe) {
            continue;
        }
        if (mtime < cutoff) {
            std::filesystem::remove(entry.path(), fe);
            continue;
        }
        const auto sz = entry.file_size(fe);
        if (fe) {
            continue;
        }
        totalBytes += sz;
        files.push_back(FileEntry{.path = entry.path(), .mtime = mtime, .size = sz});
    }
    if (files.size() <= kMaxFiles && totalBytes <= kMaxBytes) {
        return;
    }
    std::ranges::sort(files, [](const FileEntry& a, const FileEntry& b) { return a.mtime < b.mtime; });
    std::size_t remaining = files.size();
    for (const auto& f: files) {
        if (remaining <= kMaxFiles && totalBytes <= kMaxBytes) {
            break;
        }
        if (std::error_code remEc; std::filesystem::remove(f.path, remEc) && !remEc) {
            --remaining;
            totalBytes = totalBytes >= f.size ? totalBytes - f.size : 0;
        }
    }
}

[[nodiscard]] inline auto DefaultVasCacheRootDir() -> std::filesystem::path {
    std::error_code ec;
    auto            base = Host::GetDataDirectory();
    if (!base.empty()) {
        const auto dir = base / "vas_cache";
        std::filesystem::create_directories(dir, ec);
        if (!ec) {
            PruneVasCacheDirIfNeeded(dir);
            return dir;
        }
    }
    ec.clear();
    base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        base = Utf8ToPath(Host::GetEnvironment().dataDir);
    }
    const auto dir = base / "CloverNT" / "vas_cache";
    std::filesystem::create_directories(dir, ec);
    PruneVasCacheDirIfNeeded(dir);
    return dir;
}

[[nodiscard]] inline auto DefaultVasCacheFilePath(const std::int64_t bid, const std::string_view scid)
        -> std::filesystem::path {
    const auto dir      = DefaultVasCacheRootDir();
    const auto safeName = SanitizeCacheFileName(scid);
    return dir / (bid > 0 ? std::format("{}_{}", bid, safeName) : safeName);
}

[[nodiscard]] inline auto DefaultPendantImageCachePath(const std::int64_t pendantId, const std::string_view ext)
        -> std::filesystem::path {
    std::error_code ec;
    const auto      dir = DefaultVasCacheRootDir() / "pendants";
    std::filesystem::create_directories(dir, ec);
    return dir / std::format("{}.{}", pendantId, ext);
}

[[nodiscard]] inline auto FindCachedPendantImagePath(const std::int64_t pendantId) -> std::string {
    if (pendantId <= 0) {
        return {};
    }
    std::error_code ec;
    for (const std::string_view ext: {"avif", "png"}) {
        if (const auto candidate = DefaultPendantImageCachePath(pendantId, ext);
            std::filesystem::is_regular_file(candidate, ec) && !ec) {
            if (const auto sz = std::filesystem::file_size(candidate, ec); !ec && sz > 64) {
                return PathToUtf8(candidate);
            }
        }
    }
    return {};
}

[[nodiscard]] inline auto WriteBinaryFileAtomic(const std::filesystem::path&        finalPath,
                                                const std::span<const std::uint8_t> bytes) -> bool {
    if (finalPath.empty() || bytes.empty()) {
        return false;
    }
    std::error_code ec;
    if (finalPath.has_parent_path()) {
        std::filesystem::create_directories(finalPath.parent_path(), ec);
    }
    const auto tempPath = Utf8ToPath(std::format("{}.{}.tmp", PathToUtf8(finalPath), NowEpochMillis()));
    {
        std::ofstream ofs(tempPath, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        ofs.flush();
        if (!ofs) {
            ofs.close();
            std::filesystem::remove(tempPath, ec);
            return false;
        }
    }
    std::filesystem::rename(tempPath, finalPath, ec);
    if (ec) {
        ec.clear();
        std::filesystem::copy_file(tempPath, finalPath, std::filesystem::copy_options::overwrite_existing, ec);
        std::error_code remEc;
        std::filesystem::remove(tempPath, remEc);
        return !ec;
    }
    return true;
}

[[nodiscard]] inline auto ReadBinaryFileBytes(const std::filesystem::path& p,
                                              const std::size_t            maxBytes = std::size_t{16} * 1024 * 1024)
        -> std::vector<std::uint8_t> {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec) || ec) {
        return {};
    }
    const auto sz = std::filesystem::file_size(p, ec);
    if (ec || sz == 0 || sz > maxBytes) {
        return {};
    }
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) {
        return {};
    }
    std::vector<std::uint8_t> buf(sz);
    ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(sz));
    if (!ifs) {
        return {};
    }
    return buf;
}

[[nodiscard]] inline auto ExtractPendantImageFromLocalPath(const std::int64_t           pendantId,
                                                           const std::filesystem::path& localPath) -> std::string {
    std::error_code ec;
    if (localPath.empty() || !std::filesystem::exists(localPath, ec) || ec) {
        return {};
    }

    if (std::filesystem::is_regular_file(localPath, ec) && !ec) {
        const auto raw = ReadBinaryFileBytes(localPath);
        if (auto extracted = Protocol::ExtractAvatarPendantImageFromArchive(raw)) {
            if (const auto outPath = DefaultPendantImageCachePath(pendantId, extracted->extension);
                WriteBinaryFileAtomic(outPath, extracted->data)) {
                return PathToUtf8(outPath);
            }
        }
        return {};
    }

    if (std::filesystem::is_directory(localPath, ec) && !ec) {
        static constexpr std::array<std::pair<std::string_view, std::string_view>, 5> kDirectFiles = {{
                {"special-avif-image.avif", "avif"},
                {"avif-image.avif", "avif"},
                {"preview_50.png", "png"},
                {"special_shape_aio_file/1.png", "png"},
                {"aio_file/1.png", "png"},
        }};
        for (const auto& [rel, ext]: kDirectFiles) {
            if (const auto full = localPath / Utf8ToPath(rel); std::filesystem::is_regular_file(full, ec) && !ec) {
                if (const auto sz = std::filesystem::file_size(full, ec); !ec && sz > 64) {
                    const auto outPath = DefaultPendantImageCachePath(pendantId, ext);
                    std::filesystem::copy_file(full, outPath, std::filesystem::copy_options::overwrite_existing, ec);
                    return !ec ? PathToUtf8(outPath) : PathToUtf8(full);
                }
            }
        }
        for (const std::string_view nestedName: {"special_shape_aio_file.zip", "aio_file.zip"}) {
            if (const auto nestedFull = localPath / Utf8ToPath(nestedName);
                std::filesystem::is_regular_file(nestedFull, ec) && !ec) {
                const auto raw = ReadBinaryFileBytes(nestedFull);
                if (auto extracted = Protocol::ExtractAvatarPendantImageFromArchive(raw)) {
                    if (const auto outPath = DefaultPendantImageCachePath(pendantId, extracted->extension);
                        WriteBinaryFileAtomic(outPath, extracted->data)) {
                        return PathToUtf8(outPath);
                    }
                }
            }
        }
    }
    return {};
}

[[nodiscard]] inline auto ReadSmallTextFile(const std::filesystem::path& p) -> std::string {
    std::error_code ec;
    auto            candidate = p;
    if (std::filesystem::is_directory(candidate, ec) && !ec) {
        candidate /= "config.json";
    }
    if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
        return {};
    }
    if (const auto sz = std::filesystem::file_size(candidate, ec);
        ec || sz == 0 || sz > std::uintmax_t{2} * 1024 * 1024) {
        return {};
    }
    std::ifstream ifs(candidate, std::ios::binary);
    if (!ifs) {
        return {};
    }
    return std::string{std::istreambuf_iterator{ifs}, std::istreambuf_iterator<char>{}};
}

[[nodiscard]] inline auto QueryWrapperVasInfoByUids(std::vector<std::string> uids, const bool forceRefresh)
        -> Async::Future<std::map<std::string, CloverNT::Nt::UserVasInfo>> {
    std::erase_if(uids, [](const std::string& u) { return u.empty(); });
    if (uids.empty() || !NtSessionBridge::instance().isSessionReady()) {
        co_return std::map<std::string, CloverNT::Nt::UserVasInfo>{};
    }
    if (forceRefresh) {
        (void) co_await CallKernel<int>(
                "ProfileService",
                "getUserSimpleInfo",
                [uids](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, true));
                    args.emplace_back(MakeV8StringArray(iso, ctx, uids));
                },
                [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                false);
    }

    auto fetched = co_await CallKernel<std::map<std::string, CloverNT::Nt::UserVasInfo>>(
            "ProfileService",
            "getVasInfo",
            [uids](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, "CloverNT"));
                args.emplace_back(MakeV8StringArray(iso, ctx, uids));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::map<std::string, CloverNT::Nt::UserVasInfo> out;
                ForEachV8MapOrObject(iso, ctx, val, [&](const std::string& k, const v8::Local<v8::Value> v) {
                    if (!v->IsObject()) {
                        return;
                    }
                    auto parsed = ParseUserVasInfoV8(iso, ctx, v.As<v8::Object>());
                    if (parsed.uid.empty()) {
                        parsed.uid = k;
                    }
                    if (parsed.uin <= 0 && !parsed.uid.empty()) {
                        parsed.uin = ResolveUinFromKernelSync(iso, ctx, parsed.uid);
                    } else if (parsed.uin > 0 && !parsed.uid.empty()) {
                        NtStore::instance().recordUidUin(parsed.uid, parsed.uin);
                    }
                    if (!parsed.uid.empty()) {
                        out.emplace(parsed.uid, std::move(parsed));
                    }
                });
                return out;
            },
            false);
    if (!fetched) {
        co_return std::map<std::string, CloverNT::Nt::UserVasInfo>{};
    }
    co_return std::move(*fetched);
}

[[nodiscard]] inline auto ParseVasVipUserDataV8(const v8::Isolate*           iso,
                                                const v8::Local<v8::Context> ctx,
                                                const v8::Local<v8::Object>  entryObj) -> CloverNT::Nt::VasVipUserData {
    CloverNT::Nt::VasVipUserData out{};
    out.uin          = ToInt64(ctx, GetProperty(ctx, entryObj, "uin"));
    const auto udVal = GetProperty(ctx, entryObj, "userData");
    const auto ud    = !udVal.IsEmpty() && udVal->IsObject() ? udVal.As<v8::Object>() : entryObj;

    out.vipBitflag =
            ToInt64(ctx, GetProperty(ctx, ud, "vipBitflag"), ToInt64(ctx, GetProperty(ctx, ud, "vip_bitflag")));
    out.faceMaskId =
            ToInt32(ctx, GetProperty(ctx, ud, "faceMaskId"), ToInt32(ctx, GetProperty(ctx, ud, "face_mask_id")));

    if (const auto sp = GetProperty(ctx, ud, "splendid"); !sp.IsEmpty() && sp->IsObject()) {
        const auto spo              = sp.As<v8::Object>();
        out.splendid.isSplendidFace = ToInt32(ctx,
                                              GetProperty(ctx, spo, "isSplendidFace"),
                                              ToInt32(ctx, GetProperty(ctx, spo, "is_splendid_face"))) != 0;
        out.splendid.nvalue         = ToInt64(ctx, GetProperty(ctx, spo, "nvalue"));
        out.splendid.cardItemId     = ToInt64(
                ctx, GetProperty(ctx, spo, "isSplendidCard"), ToInt64(ctx, GetProperty(ctx, spo, "is_splendid_card")));
        out.splendid.avatarType =
                ToInt32(ctx, GetProperty(ctx, spo, "avatarType"), ToInt32(ctx, GetProperty(ctx, spo, "avatar_type")));
        out.splendid.faceItemId =
                ToInt64(ctx, GetProperty(ctx, spo, "faceItemId"), ToInt64(ctx, GetProperty(ctx, spo, "face_item_id")));
    }
    if (const auto np = GetProperty(ctx, ud, "nameplate"); !np.IsEmpty() && np->IsObject()) {
        const auto npo = np.As<v8::Object>();
        out.nameplate.itemId =
                ToInt32(ctx, GetProperty(ctx, npo, "itemId"), ToInt32(ctx, GetProperty(ctx, npo, "item_id")));
        out.nameplate.vipTypeId =
                ToInt32(ctx, GetProperty(ctx, npo, "vipTypeId"), ToInt32(ctx, GetProperty(ctx, npo, "vip_type_id")));
        out.splendid.isGray =
                ToInt32(ctx, GetProperty(ctx, npo, "isGray"), ToInt32(ctx, GetProperty(ctx, npo, "is_gray"))) != 0;
        out.nameplate.pendantId = ToInt32(ctx, GetProperty(ctx, npo, "pendant"));
        out.nameplate.type      = ToInt32(ctx, GetProperty(ctx, npo, "type"));
        out.nameplate.fgId = ToInt32(ctx, GetProperty(ctx, npo, "fgId"), ToInt32(ctx, GetProperty(ctx, npo, "fg_id")));
        if (const auto cArr = GetProperty(ctx, npo, "content"); !cArr.IsEmpty() && cArr->IsArray()) {
            const auto arr = cArr.As<v8::Array>();
            out.nameplate.content.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem)) {
                    out.nameplate.content.push_back(ToInt32(ctx, elem));
                }
            }
        }
    }
    auto cn = GetProperty(ctx, ud, "colourNick");
    if (cn.IsEmpty() || !cn->IsObject()) {
        cn = GetProperty(ctx, ud, "colour_nick");
    }
    if (!cn.IsEmpty() && cn->IsObject()) {
        const auto cno = cn.As<v8::Object>();
        out.colourNick.itemId =
                ToInt32(ctx, GetProperty(ctx, cno, "itemId"), ToInt32(ctx, GetProperty(ctx, cno, "item_id")));
        out.colourNick.isClose =
                ToInt32(ctx, GetProperty(ctx, cno, "isClose"), ToInt32(ctx, GetProperty(ctx, cno, "is_close"))) != 0;
    }
    if (const auto ad = GetProperty(ctx, ud, "addon"); !ad.IsEmpty() && ad->IsObject()) {
        const auto ado = ad.As<v8::Object>();
        out.addon.itemId =
                ToInt32(ctx, GetProperty(ctx, ado, "itemId"), ToInt32(ctx, GetProperty(ctx, ado, "item_id")));
        out.addon.isClose =
                ToInt32(ctx, GetProperty(ctx, ado, "isLogo"), ToInt32(ctx, GetProperty(ctx, ado, "is_logo"))) != 0;
    }
    auto ai = GetProperty(ctx, ud, "appIcon");
    if (ai.IsEmpty() || !ai->IsObject()) {
        ai = GetProperty(ctx, ud, "app_icon");
    }
    if (!ai.IsEmpty() && ai->IsObject()) {
        const auto aio = ai.As<v8::Object>();
        out.appIconId  = ToInt32(ctx, GetProperty(ctx, aio, "iconId"), ToInt32(ctx, GetProperty(ctx, aio, "icon_id")));
    }
    auto lcf = GetProperty(ctx, ud, "loveChatFrameInfo");
    if (lcf.IsEmpty() || !lcf->IsObject()) {
        lcf = GetProperty(ctx, ud, "love_chat_frame_info");
    }
    if (!lcf.IsEmpty() && lcf->IsObject()) {
        const auto lcfo = lcf.As<v8::Object>();
        out.loveChatFrameId =
                ToInt32(ctx, GetProperty(ctx, lcfo, "itemId"), ToInt32(ctx, GetProperty(ctx, lcfo, "item_id")));
    }
    auto bb = GetProperty(ctx, ud, "bigBadge");
    if (bb.IsEmpty() || !bb->IsObject()) {
        bb = GetProperty(ctx, ud, "big_badge");
    }
    if (!bb.IsEmpty() && bb->IsObject()) {
        const auto bbo = bb.As<v8::Object>();
        out.bigBadgeId = ToInt32(ctx, GetProperty(ctx, bbo, "itemId"), ToInt32(ctx, GetProperty(ctx, bbo, "item_id")));
    }

    const auto parseNumberArr = [&](const std::string_view propName) {
        const auto arrVal = GetProperty(ctx, ud, propName);
        if (arrVal.IsEmpty() || !arrVal->IsArray()) {
            return;
        }
        const auto arr = arrVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> nv;
            if (!arr->Get(ctx, i).ToLocal(&nv) || !nv->IsObject()) {
                continue;
            }
            const auto                     no = nv.As<v8::Object>();
            CloverNT::Nt::VasVipNumberItem ni{};
            ni.numberItemId = ToInt64(
                    ctx, GetProperty(ctx, no, "numberItemId"), ToInt64(ctx, GetProperty(ctx, no, "number_item_id")));
            ni.numberIdx =
                    ToInt32(ctx, GetProperty(ctx, no, "numberIdx"), ToInt32(ctx, GetProperty(ctx, no, "number_idx")));
            if (const auto inner = GetProperty(ctx, no, "item"); !inner.IsEmpty() && inner->IsObject()) {
                const auto io = inner.As<v8::Object>();
                ni.appId  = ToInt32(ctx, GetProperty(ctx, io, "appId"), ToInt32(ctx, GetProperty(ctx, io, "app_id")));
                ni.itemId = ToInt64(ctx, GetProperty(ctx, io, "itemId"), ToInt64(ctx, GetProperty(ctx, io, "item_id")));
            }
            out.numberItems.push_back(ni);
        }
    };
    parseNumberArr("numberItems");
    parseNumberArr("number_items");
    parseNumberArr("numberItemsLong");
    parseNumberArr("number_items_long");
    (void) iso;
    return out;
}

[[nodiscard]] inline auto ParseThemeArrayV8(v8::Isolate*                                  iso,
                                            const v8::Local<v8::Context>                  ctx,
                                            const v8::Local<v8::Value>                    val,
                                            const std::initializer_list<std::string_view> listKeys)
        -> std::vector<CloverNT::Nt::SkinThemeInfo> {
    std::vector<CloverNT::Nt::SkinThemeInfo> out;
    auto                                     arrVal = val;
    if (val->IsObject() && !val->IsArray()) {
        const auto obj = val.As<v8::Object>();
        for (const auto k: listKeys) {
            if (const auto sub = GetProperty(ctx, obj, k); !sub.IsEmpty() && sub->IsArray()) {
                arrVal = sub;
                break;
            }
        }
    }
    if (arrVal.IsEmpty() || !arrVal->IsArray()) {
        return out;
    }
    const auto arr = arrVal.As<v8::Array>();
    out.reserve(arr->Length());
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> item;
        if (arr->Get(ctx, i).ToLocal(&item) && item->IsObject()) {
            out.push_back(ParseSkinThemeInfoV8(iso, ctx, item.As<v8::Object>()));
        }
    }
    return out;
}

[[nodiscard]] inline auto ParseColorStringListV8(v8::Isolate*                 iso,
                                                 const v8::Local<v8::Context> ctx,
                                                 const v8::Local<v8::Value>   val) -> std::vector<std::string> {
    std::vector<std::string> out;
    auto                     arrVal = val;
    if (val->IsObject() && !val->IsArray()) {
        const auto obj = val.As<v8::Object>();
        for (const std::string_view k: {"colors", "colorList", "aioColors", "bubbleColors", "list"}) {
            if (const auto sub = GetProperty(ctx, obj, k); !sub.IsEmpty() && sub->IsArray()) {
                arrVal = sub;
                break;
            }
        }
    }
    if (!arrVal.IsEmpty() && arrVal->IsArray()) {
        const auto arr = arrVal.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem)) {
                continue;
            }
            if (elem->IsString()) {
                if (auto s = ToUtf8(iso, elem); !s.empty()) {
                    out.push_back(std::move(s));
                }
            } else if (elem->IsNumber() || elem->IsBigInt()) {
                out.push_back(std::format("#{:06X}", ToInt64(ctx, elem) & 0xFFFFFFLL));
            } else if (elem->IsObject()) {
                if (auto s = ToUtf8(iso, GetProperty(ctx, elem.As<v8::Object>(), "color")); !s.empty()) {
                    out.push_back(std::move(s));
                }
            }
        }
    }
    return out;
}

[[nodiscard]] inline auto SetSingleNumSetting(const std::int32_t key, const std::int32_t value) -> Async::Future<> {
    auto res = co_await CallKernelVoid(
            "SettingService",
            "setSettingForNum",
            [key, value](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                auto map = v8::Map::New(iso);
                (void) map->Set(ctx, v8::Integer::New(iso, key), v8::Integer::New(iso, value)).ToLocal(&map);
                args.emplace_back(map);
            });
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
    NtEventRouter::instance().updateCachedNumSettings({{key, value}});
    co_return {};
}

} // namespace CloverNT::Core::Nt::VasDetail
