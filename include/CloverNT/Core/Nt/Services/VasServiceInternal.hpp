#pragma once

#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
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


namespace CloverNT::Core::NtEngine::VasDetail {

constexpr std::int32_t kSettingKeyFont               = 15;
constexpr std::int32_t kSettingKeyUseMyFont          = 16;
constexpr std::int32_t kSettingKeyFontSize           = 34;
constexpr std::int32_t kSettingKeyVasBubble          = 62;
constexpr std::int32_t kSettingKeyPersonalizedBubble = 103;

[[nodiscard]] inline auto sanitizeCacheFileName(const std::string_view raw) -> std::string {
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

[[nodiscard]] inline auto defaultVasCacheFilePath(const std::int64_t bid, const std::string_view scid)
        -> std::filesystem::path {
    std::error_code ec;
    auto            base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        base = utf8ToPath(Host::environment().dataDir);
    }
    const auto dir = base / "CloverNT" / "vas_cache";
    std::filesystem::create_directories(dir, ec);
    const auto safeName = sanitizeCacheFileName(scid);
    return dir / (bid > 0 ? std::format("{}_{}", bid, safeName) : safeName);
}

[[nodiscard]] inline auto readSmallTextFile(const std::filesystem::path& p) -> std::string {
    std::error_code ec;
    auto            candidate = p;
    if (std::filesystem::is_directory(candidate, ec) && !ec) {
        candidate /= "config.json";
    }
    if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
        return {};
    }
    if (const auto sz = std::filesystem::file_size(candidate, ec); ec || sz == 0 || sz > 2 * 1024 * 1024) {
        return {};
    }
    std::ifstream ifs(candidate, std::ios::binary);
    if (!ifs) {
        return {};
    }
    return std::string{std::istreambuf_iterator{ifs}, std::istreambuf_iterator<char>{}};
}

template <class T = void>
[[nodiscard]] auto rejectedFuture(Error err) -> Async::Future<T> {
    Async::Promise<T> p;
    p.reject(std::move(err));
    return p.getFuture();
}

[[nodiscard]] inline auto queryWrapperVasInfoByUids(std::vector<std::string> uids, const bool forceRefresh)
        -> Async::Future<std::map<std::string, Nt::UserVasInfo>> {
    std::erase_if(uids, [](const std::string& u) { return u.empty(); });
    if (uids.empty() || !NtSessionBridge::instance().isSessionReady()) {
        co_return std::map<std::string, Nt::UserVasInfo>{};
    }
    if (forceRefresh) {
        (void) co_await callKernel<int>(
                "ProfileService",
                "getUserSimpleInfo",
                [uids](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, true));
                    args.emplace_back(makeV8StringArray(iso, ctx, uids));
                },
                [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>) { return 0; },
                false);
    }

    auto fetched = co_await callKernel<std::map<std::string, Nt::UserVasInfo>>(
            "ProfileService",
            "getVasInfo",
            [uids](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, "CloverNT"));
                args.emplace_back(makeV8StringArray(iso, ctx, uids));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::map<std::string, Nt::UserVasInfo> out;
                forEachV8MapOrObject(iso, ctx, val, [&](const std::string& k, const v8::Local<v8::Value> v) {
                    if (!v->IsObject()) {
                        return;
                    }
                    auto parsed = parseUserVasInfoV8(iso, ctx, v.As<v8::Object>());
                    if (parsed.uid.empty()) {
                        parsed.uid = k;
                    }
                    if (parsed.uin <= 0 && !parsed.uid.empty()) {
                        parsed.uin = resolveUinFromKernelSync(iso, ctx, parsed.uid);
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
        co_return std::map<std::string, Nt::UserVasInfo>{};
    }
    co_return std::move(*fetched);
}

[[nodiscard]] inline auto parseVasVipUserDataV8(const v8::Isolate*           iso,
                                                const v8::Local<v8::Context> ctx,
                                                const v8::Local<v8::Object>  entryObj) -> Nt::VasVipUserData {
    Nt::VasVipUserData out{};
    out.uin          = toInt64(ctx, getProp(ctx, entryObj, "uin"));
    const auto udVal = getProp(ctx, entryObj, "userData");
    const auto ud    = !udVal.IsEmpty() && udVal->IsObject() ? udVal.As<v8::Object>() : entryObj;

    out.vipBitflag = toInt64(ctx, getProp(ctx, ud, "vipBitflag"), toInt64(ctx, getProp(ctx, ud, "vip_bitflag")));
    out.faceMaskId = toInt32(ctx, getProp(ctx, ud, "faceMaskId"), toInt32(ctx, getProp(ctx, ud, "face_mask_id")));

    if (const auto sp = getProp(ctx, ud, "splendid"); !sp.IsEmpty() && sp->IsObject()) {
        const auto spo              = sp.As<v8::Object>();
        out.splendid.isSplendidFace = toInt32(ctx,
                                              getProp(ctx, spo, "isSplendidFace"),
                                              toInt32(ctx, getProp(ctx, spo, "is_splendid_face"))) != 0;
        out.splendid.nvalue         = toInt64(ctx, getProp(ctx, spo, "nvalue"));
        out.splendid.cardItemId =
                toInt64(ctx, getProp(ctx, spo, "isSplendidCard"), toInt64(ctx, getProp(ctx, spo, "is_splendid_card")));
        out.splendid.avatarType =
                toInt32(ctx, getProp(ctx, spo, "avatarType"), toInt32(ctx, getProp(ctx, spo, "avatar_type")));
        out.splendid.faceItemId =
                toInt64(ctx, getProp(ctx, spo, "faceItemId"), toInt64(ctx, getProp(ctx, spo, "face_item_id")));
    }
    if (const auto np = getProp(ctx, ud, "nameplate"); !np.IsEmpty() && np->IsObject()) {
        const auto npo       = np.As<v8::Object>();
        out.nameplate.itemId = toInt32(ctx, getProp(ctx, npo, "itemId"), toInt32(ctx, getProp(ctx, npo, "item_id")));
        out.nameplate.vipTypeId =
                toInt32(ctx, getProp(ctx, npo, "vipTypeId"), toInt32(ctx, getProp(ctx, npo, "vip_type_id")));
        out.splendid.isGray =
                toInt32(ctx, getProp(ctx, npo, "isGray"), toInt32(ctx, getProp(ctx, npo, "is_gray"))) != 0;
        out.nameplate.pendantId = toInt32(ctx, getProp(ctx, npo, "pendant"));
        out.nameplate.type      = toInt32(ctx, getProp(ctx, npo, "type"));
        out.nameplate.fgId      = toInt32(ctx, getProp(ctx, npo, "fgId"), toInt32(ctx, getProp(ctx, npo, "fg_id")));
        if (const auto cArr = getProp(ctx, npo, "content"); !cArr.IsEmpty() && cArr->IsArray()) {
            const auto arr = cArr.As<v8::Array>();
            out.nameplate.content.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem)) {
                    out.nameplate.content.push_back(toInt32(ctx, elem));
                }
            }
        }
    }
    auto cn = getProp(ctx, ud, "colourNick");
    if (cn.IsEmpty() || !cn->IsObject()) {
        cn = getProp(ctx, ud, "colour_nick");
    }
    if (!cn.IsEmpty() && cn->IsObject()) {
        const auto cno        = cn.As<v8::Object>();
        out.colourNick.itemId = toInt32(ctx, getProp(ctx, cno, "itemId"), toInt32(ctx, getProp(ctx, cno, "item_id")));
        out.colourNick.isClose =
                toInt32(ctx, getProp(ctx, cno, "isClose"), toInt32(ctx, getProp(ctx, cno, "is_close"))) != 0;
    }
    if (const auto ad = getProp(ctx, ud, "addon"); !ad.IsEmpty() && ad->IsObject()) {
        const auto ado    = ad.As<v8::Object>();
        out.addon.itemId  = toInt32(ctx, getProp(ctx, ado, "itemId"), toInt32(ctx, getProp(ctx, ado, "item_id")));
        out.addon.isClose = toInt32(ctx, getProp(ctx, ado, "isLogo"), toInt32(ctx, getProp(ctx, ado, "is_logo"))) != 0;
    }
    auto ai = getProp(ctx, ud, "appIcon");
    if (ai.IsEmpty() || !ai->IsObject()) {
        ai = getProp(ctx, ud, "app_icon");
    }
    if (!ai.IsEmpty() && ai->IsObject()) {
        const auto aio = ai.As<v8::Object>();
        out.appIconId  = toInt32(ctx, getProp(ctx, aio, "iconId"), toInt32(ctx, getProp(ctx, aio, "icon_id")));
    }
    auto lcf = getProp(ctx, ud, "loveChatFrameInfo");
    if (lcf.IsEmpty() || !lcf->IsObject()) {
        lcf = getProp(ctx, ud, "love_chat_frame_info");
    }
    if (!lcf.IsEmpty() && lcf->IsObject()) {
        const auto lcfo     = lcf.As<v8::Object>();
        out.loveChatFrameId = toInt32(ctx, getProp(ctx, lcfo, "itemId"), toInt32(ctx, getProp(ctx, lcfo, "item_id")));
    }
    auto bb = getProp(ctx, ud, "bigBadge");
    if (bb.IsEmpty() || !bb->IsObject()) {
        bb = getProp(ctx, ud, "big_badge");
    }
    if (!bb.IsEmpty() && bb->IsObject()) {
        const auto bbo = bb.As<v8::Object>();
        out.bigBadgeId = toInt32(ctx, getProp(ctx, bbo, "itemId"), toInt32(ctx, getProp(ctx, bbo, "item_id")));
    }

    const auto parseNumberArr = [&](const std::string_view propName) {
        const auto arrVal = getProp(ctx, ud, propName);
        if (arrVal.IsEmpty() || !arrVal->IsArray()) {
            return;
        }
        const auto arr = arrVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> nv;
            if (!arr->Get(ctx, i).ToLocal(&nv) || !nv->IsObject()) {
                continue;
            }
            const auto           no = nv.As<v8::Object>();
            Nt::VasVipNumberItem ni{};
            ni.numberItemId =
                    toInt64(ctx, getProp(ctx, no, "numberItemId"), toInt64(ctx, getProp(ctx, no, "number_item_id")));
            ni.numberIdx = toInt32(ctx, getProp(ctx, no, "numberIdx"), toInt32(ctx, getProp(ctx, no, "number_idx")));
            if (const auto inner = getProp(ctx, no, "item"); !inner.IsEmpty() && inner->IsObject()) {
                const auto io = inner.As<v8::Object>();
                ni.appId      = toInt32(ctx, getProp(ctx, io, "appId"), toInt32(ctx, getProp(ctx, io, "app_id")));
                ni.itemId     = toInt64(ctx, getProp(ctx, io, "itemId"), toInt64(ctx, getProp(ctx, io, "item_id")));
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

[[nodiscard]] inline auto parseThemeArrayV8(v8::Isolate*                                  iso,
                                            const v8::Local<v8::Context>                  ctx,
                                            const v8::Local<v8::Value>                    val,
                                            const std::initializer_list<std::string_view> listKeys)
        -> std::vector<Nt::SkinThemeInfo> {
    std::vector<Nt::SkinThemeInfo> out;
    auto                           arrVal = val;
    if (val->IsObject() && !val->IsArray()) {
        const auto obj = val.As<v8::Object>();
        for (const auto k: listKeys) {
            if (const auto sub = getProp(ctx, obj, k); !sub.IsEmpty() && sub->IsArray()) {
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
            out.push_back(parseSkinThemeInfoV8(iso, ctx, item.As<v8::Object>()));
        }
    }
    return out;
}

[[nodiscard]] inline auto parseColorStringListV8(v8::Isolate*                 iso,
                                                 const v8::Local<v8::Context> ctx,
                                                 const v8::Local<v8::Value>   val) -> std::vector<std::string> {
    std::vector<std::string> out;
    auto                     arrVal = val;
    if (val->IsObject() && !val->IsArray()) {
        const auto obj = val.As<v8::Object>();
        for (const std::string_view k: {"colors", "colorList", "aioColors", "bubbleColors", "list"}) {
            if (const auto sub = getProp(ctx, obj, k); !sub.IsEmpty() && sub->IsArray()) {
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
                if (auto s = toUtf8(iso, elem); !s.empty()) {
                    out.push_back(std::move(s));
                }
            } else if (elem->IsNumber() || elem->IsBigInt()) {
                out.push_back(std::format("#{:06X}", toInt64(ctx, elem) & 0xFFFFFFLL));
            } else if (elem->IsObject()) {
                if (auto s = toUtf8(iso, getProp(ctx, elem.As<v8::Object>(), "color")); !s.empty()) {
                    out.push_back(std::move(s));
                }
            }
        }
    }
    return out;
}

[[nodiscard]] inline auto setSingleNumSetting(const std::int32_t key, const std::int32_t value) -> Async::Future<void> {
    auto res = co_await callKernelVoid(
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
    co_return;
}

} // namespace CloverNT::Core::NtEngine::VasDetail
