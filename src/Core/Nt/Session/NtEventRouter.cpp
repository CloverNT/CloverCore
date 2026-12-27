#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouterInternal.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridgeInternal.hpp>

namespace CloverNT::Core::Nt {

using namespace RouterDetail;

namespace {

    [[nodiscard]] auto decodeBulletinText(const std::string_view src) -> std::string {
        std::string pctDecoded;
        pctDecoded.reserve(src.size());
        auto hexVal = [](const char c) -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return -1;
        };
        for (std::size_t i = 0; i < src.size(); ++i) {
            if (src[i] == '%' && i + 2 < src.size()) {
                const int hi = hexVal(src[i + 1]);
                const int lo = hexVal(src[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    pctDecoded.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }
            pctDecoded.push_back(src[i]);
        }
        std::string out;
        out.reserve(pctDecoded.size());
        for (std::size_t i = 0; i < pctDecoded.size(); ++i) {
            if (pctDecoded[i] == '&') {
                const std::string_view rem{pctDecoded.data() + i, pctDecoded.size() - i};
                if (rem.starts_with("&nbsp;")) {
                    out.push_back(' ');
                    i += 5;
                    continue;
                }
                if (rem.starts_with("&amp;")) {
                    out.push_back('&');
                    i += 4;
                    continue;
                }
                if (rem.starts_with("&lt;")) {
                    out.push_back('<');
                    i += 3;
                    continue;
                }
                if (rem.starts_with("&gt;")) {
                    out.push_back('>');
                    i += 3;
                    continue;
                }
                if (rem.starts_with("&quot;")) {
                    out.push_back('"');
                    i += 5;
                    continue;
                }
                if (rem.starts_with("&#39;") || rem.starts_with("&apos;")) {
                    out.push_back('\'');
                    i += rem.starts_with("&#39;") ? 4 : 5;
                    continue;
                }
                if (rem.starts_with("&#10;") || rem.starts_with("&#x0A;") || rem.starts_with("&#x0a;")) {
                    out.push_back('\n');
                    i += rem.starts_with("&#10;") ? 4 : 5;
                    continue;
                }
            }
            out.push_back(pctDecoded[i]);
        }
        return out;
    }

    void bindFnProp(v8::Isolate*                 isolate,
                    const v8::Local<v8::Context> ctx,
                    const v8::Local<v8::Object>  obj,
                    const std::string_view       name,
                    const v8::FunctionCallback   cb) {
        v8::Local<v8::Function> fn;
        if (v8::Function::New(ctx, cb).ToLocal(&fn)) {
            SetProperty(ctx, obj, name, fn);
        }
    }

} // namespace

auto ParseUserStatusV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> CloverNT::Nt::UserStatusDetail {
    const auto infoVal = GetProperty(ctx, obj, "info");
    const auto inner =
            !infoVal.IsEmpty() && infoVal->IsObject() && !infoVal->IsArray() ? infoVal.As<v8::Object>() : obj;
    CloverNT::Nt::UserStatusDetail d{};
    d.uid           = ToUtf8(isolate, GetProperty(ctx, inner, "uid"));
    d.uin           = ToInt64(ctx, GetProperty(ctx, inner, "uin"));
    d.status        = ToInt32(ctx, GetProperty(ctx, inner, "status"));
    d.extStatus     = ToInt32(ctx, GetProperty(ctx, inner, "extStatus"));
    d.batteryStatus = ToInt32(ctx, GetProperty(ctx, inner, "batteryStatus"));
    d.termDesc      = ToUtf8(isolate, GetProperty(ctx, inner, "termDesc"));
    if (const auto cust = GetProperty(ctx, inner, "customStatus"); !cust.IsEmpty() && cust->IsObject()) {
        const auto cObj = cust.As<v8::Object>();
        d.customText    = ToUtf8(isolate, GetProperty(ctx, cObj, "wording"));
        d.customFaceId  = ToInt32(ctx, GetProperty(ctx, cObj, "faceId"));
    }
    if (d.customText.empty()) {
        if (const auto descInfo = GetProperty(ctx, inner, "customStatusDescInfo");
            !descInfo.IsEmpty() && descInfo->IsObject()) {
            if (const auto dObj = descInfo.As<v8::Object>();
                ToInt32(ctx, GetProperty(ctx, dObj, "hasCustomInfo"), 0) != 0) {
                d.customText = ToUtf8(isolate, GetProperty(ctx, dObj, "customDesc"));
            }
        }
    }
    return d;
}

auto ParseGroupObject(v8::Isolate*                 isolate,
                      const v8::Local<v8::Context> ctx,
                      const v8::Local<v8::Object>  obj,
                      bool*                        outHasRole) -> CloverNT::Nt::GroupInfo {
    CloverNT::Nt::GroupInfo g;
    g.groupCode = ToUtf8(isolate, GetProperty(ctx, obj, "groupCode"));
    (void) std::from_chars(g.groupCode.data(), g.groupCode.data() + g.groupCode.size(), g.groupId);
    g.groupName = ToUtf8(isolate, GetProperty(ctx, obj, "groupName"));
    if (g.groupName.empty()) {
        g.groupName = ToUtf8(isolate, GetProperty(ctx, obj, "longGroupName"));
    }
    g.remark = ToUtf8(isolate, GetProperty(ctx, obj, "remarkName"));
    g.memberCount =
            ToInt32(ctx, GetProperty(ctx, obj, "memberCount"), ToInt32(ctx, GetProperty(ctx, obj, "memberNum")));
    g.maxMemberCount =
            ToInt32(ctx, GetProperty(ctx, obj, "maxMember"), ToInt32(ctx, GetProperty(ctx, obj, "maxMemberNum")));
    g.groupLevel = ToInt32(ctx, GetProperty(ctx, obj, "groupGrade"));
    g.ownerUin   = ToInt64(ctx, GetProperty(ctx, obj, "ownerUin"));
    g.ownerUid   = ToUtf8(isolate, GetProperty(ctx, obj, "ownerUid"));
    if (const auto ownerIdObj = GetProperty(ctx, obj, "groupOwnerId"); ownerIdObj->IsObject()) {
        const auto oObj = ownerIdObj.As<v8::Object>();
        if (g.ownerUin == 0) {
            g.ownerUin = ToInt64(ctx, GetProperty(ctx, oObj, "memberUin"));
        }
        if (g.ownerUid.empty()) {
            g.ownerUid = ToUtf8(isolate, GetProperty(ctx, oObj, "memberUid"));
        }
    }
    if (g.ownerUin == 0 && !g.ownerUid.empty()) {
        g.ownerUin = ResolveUinFromKernelSync(isolate, ctx, g.ownerUid);
    } else if (g.ownerUin > 0 && !g.ownerUid.empty()) {
        NtStore::instance().recordUidUin(g.ownerUid, g.ownerUin);
    }
    g.createTime =
            ToInt64(ctx, GetProperty(ctx, obj, "createTime"), ToInt64(ctx, GetProperty(ctx, obj, "groupCreateTime")));
    for (const std::string_view memoKey: {"richFingerMemo", "fingerMemo", "groupMemo"}) {
        if (const auto memoVal = GetProperty(ctx, obj, memoKey); !memoVal.IsEmpty() && memoVal->IsString()) {
            if (auto s = ToUtf8(isolate, memoVal); !s.empty()) {
                g.description = std::move(s);
                break;
            }
        }
    }
    const auto roleProp    = GetProperty(ctx, obj, "memberRole");
    const auto cmdPrivProp = GetProperty(ctx, obj, "cmdUinPrivilege");
    const bool hasRole     = (!roleProp.IsEmpty() && !roleProp->IsUndefined() && !roleProp->IsNull()) ||
                             (!cmdPrivProp.IsEmpty() && !cmdPrivProp->IsUndefined() && !cmdPrivProp->IsNull());
    if (outHasRole != nullptr) {
        *outHasRole = hasRole;
    }
    const int role  = ToInt32(ctx, roleProp, ToInt32(ctx, cmdPrivProp, 0));
    g.isOwner       = role == 4;
    g.isAdmin       = role == 3 || role == 4;
    const auto shut = ToInt64(ctx,
                              GetProperty(ctx, obj, "shutUpAllTimestamp"),
                              ToInt64(ctx, GetProperty(ctx, obj, "groupShutupExpireTime")));
    g.wholeMuted    = shut == -1 || shut == 0xFFFFFFFFLL || shut > NowUnixSeconds();
    if (g.groupId > 0) {
        g.avatarUrl          = FormatGroupAvatarUrl(g.groupId);
        const auto isConf    = GetProperty(ctx, obj, "isConf");
        const auto isConfGrp = GetProperty(ctx, obj, "isConfGroup");
        if (!isConf.IsEmpty() && isConf->IsBoolean()) {
            NtStore::instance().setGroupIsConf(g.groupId, isConf->BooleanValue(isolate));
        } else if (!isConfGrp.IsEmpty() && (isConfGrp->IsBoolean() || isConfGrp->IsNumber())) {
            NtStore::instance().setGroupIsConf(g.groupId, ToBool(isolate, isConfGrp, false));
        }
    }
    return g;
}

auto ParseGroupBulletinFeed(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, v8::Local<v8::Object> f)
        -> CloverNT::Nt::GroupAnnouncementInfo {
    CloverNT::Nt::GroupAnnouncementInfo ann;
    ann.noticeId = ToUtf8(isolate, GetProperty(ctx, f, "feedId"));
    if (ann.noticeId.empty()) {
        ann.noticeId = ToUtf8(isolate, GetProperty(ctx, f, "feedsId"));
    }
    ann.senderUin      = ToInt64(ctx, GetProperty(ctx, f, "uin"));
    ann.publishTime    = ToInt64(ctx, GetProperty(ctx, f, "publishTime"));
    ann.pinned         = ToInt32(ctx, GetProperty(ctx, f, "pinned")) != 0;
    ann.confirmedCount = ToInt32(ctx, GetProperty(ctx, f, "cn"), ToInt32(ctx, GetProperty(ctx, f, "readNum")));
    if (const auto msg = GetProperty(ctx, f, "msg"); msg->IsObject()) {
        const auto mObj = msg.As<v8::Object>();
        auto       raw  = ToUtf8(isolate, GetProperty(ctx, mObj, "text"));
        if (raw.empty()) {
            raw = ToUtf8(isolate, GetProperty(ctx, mObj, "textFace"));
        }
        ann.content = decodeBulletinText(raw);
        if (const auto pics = GetProperty(ctx, mObj, "pics"); pics->IsArray() && pics.As<v8::Array>()->Length() > 0) {
            v8::Local<v8::Value> p0;
            if (pics.As<v8::Array>()->Get(ctx, 0).ToLocal(&p0) && p0->IsObject()) {
                ann.imageId     = ToUtf8(isolate, GetProperty(ctx, p0.As<v8::Object>(), "id"));
                ann.imageWidth  = ToInt32(ctx, GetProperty(ctx, p0.As<v8::Object>(), "width"));
                ann.imageHeight = ToInt32(ctx, GetProperty(ctx, p0.As<v8::Object>(), "height"));
            }
        }
    }
    return ann;
}

namespace {

    [[nodiscard]] auto
    parsePrivilegeIconItemsV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> arrVal)
            -> std::vector<CloverNT::Nt::VasPrivilegeIconItem> {
        std::vector<CloverNT::Nt::VasPrivilegeIconItem> out;
        if (arrVal.IsEmpty() || !arrVal->IsArray()) {
            return out;
        }
        const auto arr = arrVal.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!arr->Get(ctx, i).ToLocal(&v) || !v->IsObject()) {
                continue;
            }
            const auto o = v.As<v8::Object>();
            out.push_back(CloverNT::Nt::VasPrivilegeIconItem{
                    .type          = ToInt32(ctx, GetProperty(ctx, o, "type")),
                    .level         = ToInt32(ctx, GetProperty(ctx, o, "level")),
                    .flag          = ToInt32(ctx, GetProperty(ctx, o, "flag")),
                    .isOfficial    = ToInt32(ctx, GetProperty(ctx, o, "isOfficial")) != 0 ||
                                     ToBool(isolate, GetProperty(ctx, o, "isOfficial"), false),
                    .iconUrl       = ToUtf8(isolate, GetProperty(ctx, o, "iconUrl")),
                    .deluxeIconUrl = ToUtf8(isolate, GetProperty(ctx, o, "deluxeIconUrl")),
                    .jumpUrl       = ToUtf8(isolate, GetProperty(ctx, o, "jumpUrl")),
            });
        }
        return out;
    }

    [[nodiscard]] auto
    parseQuotaArrayV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> arrVal)
            -> std::vector<CloverNT::Nt::GroupUpgradeQuotaItem> {
        std::vector<CloverNT::Nt::GroupUpgradeQuotaItem> out;
        if (arrVal.IsEmpty() || !arrVal->IsArray()) {
            return out;
        }
        const auto arr = arrVal.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!arr->Get(ctx, i).ToLocal(&v) || !v->IsObject()) {
                continue;
            }
            const auto o = v.As<v8::Object>();
            out.push_back(CloverNT::Nt::GroupUpgradeQuotaItem{
                    .name        = ToUtf8(isolate, GetProperty(ctx, o, "name")),
                    .desc        = ToUtf8(isolate, GetProperty(ctx, o, "desc")),
                    .btnDesc     = ToUtf8(isolate, GetProperty(ctx, o, "btnDesc")),
                    .link        = ToUtf8(isolate, GetProperty(ctx, o, "link")),
                    .memberCount = ToInt32(ctx, GetProperty(ctx, o, "memberCount")),
                    .toastMsg    = ToUtf8(isolate, GetProperty(ctx, o, "toastMsg")),
                    .btnEnable   = ToBool(isolate, GetProperty(ctx, o, "btnEnable"), false),
                    .vipIcon     = ToUtf8(isolate, GetProperty(ctx, o, "vipIcon")),
            });
        }
        return out;
    }

} // namespace

auto ParseUserVasInfoV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> CloverNT::Nt::UserVasInfo {
    CloverNT::Nt::UserVasInfo info{};
    info.uid                 = ToUtf8(isolate, GetProperty(ctx, obj, "uid"));
    info.uin                 = ToInt64(ctx, GetProperty(ctx, obj, "uin"));
    info.vipFlag             = ToBool(isolate, GetProperty(ctx, obj, "vipFlag"), false);
    info.yearVipFlag         = ToBool(isolate, GetProperty(ctx, obj, "yearVipFlag"), false);
    info.svipFlag            = ToBool(isolate, GetProperty(ctx, obj, "svipFlag"), false);
    info.vipLevel            = ToInt32(ctx, GetProperty(ctx, obj, "vipLevel"));
    info.bigClub             = ToBool(isolate, GetProperty(ctx, obj, "bigClub"), false);
    info.bigClubLevel        = ToInt32(ctx, GetProperty(ctx, obj, "bigClubLevel"));
    info.nameplateVipType    = ToInt32(ctx, GetProperty(ctx, obj, "nameplateVipType"));
    info.grayNameplateFlag   = ToInt32(ctx, GetProperty(ctx, obj, "grayNameplateFlag"));
    info.extendNameplateId   = ToInt32(ctx, GetProperty(ctx, obj, "extendNameplateId"));
    info.diyFontId           = ToInt32(ctx, GetProperty(ctx, obj, "diyFontId"));
    info.vipStartFlag        = ToInt32(ctx, GetProperty(ctx, obj, "vipStartFlag"));
    info.vipDataFlag         = ToInt32(ctx, GetProperty(ctx, obj, "vipDataFlag"));
    info.pendantId           = ToInt64(ctx, GetProperty(ctx, obj, "pendantId"));
    info.pendantDiyId        = ToInt32(ctx, GetProperty(ctx, obj, "pendantDiyId"));
    info.faceId              = ToInt32(ctx, GetProperty(ctx, obj, "faceId"));
    info.vipFont             = ToInt32(ctx, GetProperty(ctx, obj, "vipFont"));
    info.vipFontType         = ToInt32(ctx, GetProperty(ctx, obj, "vipFontType"));
    info.magicFont           = ToInt32(ctx, GetProperty(ctx, obj, "magicFont"));
    info.fontEffect          = ToInt32(ctx, GetProperty(ctx, obj, "fontEffect"));
    info.newLoverDiamondFlag = ToInt32(ctx, GetProperty(ctx, obj, "newLoverDiamondFlag"));
    info.superVipTemplateId  = ToInt32(ctx, GetProperty(ctx, obj, "superVipTemplateId"));
    info.vipNameColorId      = ToInt64(ctx, GetProperty(ctx, obj, "vipNameColorId"));

    info.gameInfo.gameCardId        = ToInt64(ctx, GetProperty(ctx, obj, "gameCardId"));
    info.gameInfo.gameNameplateId   = ToInt64(ctx, GetProperty(ctx, obj, "gameNameplateId"));
    info.gameInfo.gameLastLoginTime = ToInt64(ctx, GetProperty(ctx, obj, "gameLastLoginTime"));
    info.gameInfo.gameRank          = ToInt32(ctx, GetProperty(ctx, obj, "gameRank"));
    info.gameInfo.gameIconShowFlag  = ToBool(isolate, GetProperty(ctx, obj, "gameIconShowFlag"), false);

    auto diyArr = GetProperty(ctx, obj, "diyNameplateIDs");
    if (diyArr.IsEmpty() || !diyArr->IsArray()) {
        diyArr = GetProperty(ctx, obj, "diyNameplateIds");
    }
    if (!diyArr.IsEmpty() && diyArr->IsArray()) {
        const auto arr = diyArr.As<v8::Array>();
        info.diyNameplateIds.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem)) {
                info.diyNameplateIds.push_back(ToInt32(ctx, elem));
            }
        }
    }

    if (const auto priv = GetProperty(ctx, obj, "privilegeIcon"); !priv.IsEmpty() && priv->IsObject()) {
        const auto po                   = priv.As<v8::Object>();
        info.privilegeIcon.jumpUrl      = ToUtf8(isolate, GetProperty(ctx, po, "jumpUrl"));
        info.privilegeIcon.openIconList = parsePrivilegeIconItemsV8(isolate, ctx, GetProperty(ctx, po, "openIconList"));
        info.privilegeIcon.closeIconList =
                parsePrivilegeIconItemsV8(isolate, ctx, GetProperty(ctx, po, "closeIconList"));
    }
    return info;
}

auto ParseSkinThemeInfoV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> CloverNT::Nt::SkinThemeInfo {
    auto inner = obj;
    if (const auto ti = GetProperty(ctx, obj, "themeInfo"); !ti.IsEmpty() && ti->IsObject() && !ti->IsArray()) {
        inner = ti.As<v8::Object>();
    }
    CloverNT::Nt::SkinThemeInfo out{};
    out.themeId = ToUtf8(isolate, GetProperty(ctx, inner, "themeId"));
    if (out.themeId.empty()) {
        out.themeId = ToUtf8(isolate, GetProperty(ctx, obj, "themeId"));
    }
    out.name = ToUtf8(isolate, GetProperty(ctx, inner, "themeName"));
    if (out.name.empty()) {
        out.name = ToUtf8(isolate, GetProperty(ctx, inner, "name"));
    }
    out.isDark       = ToBool(isolate, GetProperty(ctx, inner, "isDark"), false) ||
                       ToBool(isolate, GetProperty(ctx, inner, "isNight"), false);
    out.primaryColor = ToUtf8(isolate, GetProperty(ctx, inner, "primaryColor"));
    if (out.primaryColor.empty()) {
        out.primaryColor = ToUtf8(isolate, GetProperty(ctx, inner, "customPrimaryColor"));
    }
    out.resourcePath = ToUtf8(isolate, GetProperty(ctx, inner, "themePath"));
    if (out.resourcePath.empty()) {
        out.resourcePath = ToUtf8(isolate, GetProperty(ctx, inner, "resourcePath"));
    }
    out.previewUrl = ToUtf8(isolate, GetProperty(ctx, inner, "previewUrl"));
    if (out.previewUrl.empty()) {
        out.previewUrl = ToUtf8(isolate, GetProperty(ctx, inner, "coverUrl"));
    }
    out.rawJson = V8ToJson(isolate, ctx, inner).dump();
    return out;
}

auto ParseGroupUpgradeQuotasV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> CloverNT::Nt::GroupUpgradeQuotaInfo {
    auto inner = obj;
    if (const auto qVal = GetProperty(ctx, obj, "quotas"); !qVal.IsEmpty() && qVal->IsObject() && !qVal->IsArray()) {
        inner = qVal.As<v8::Object>();
    }
    return CloverNT::Nt::GroupUpgradeQuotaInfo{
            .quotas   = parseQuotaArrayV8(isolate, ctx, GetProperty(ctx, inner, "quotas")),
            .lhQuotas = parseQuotaArrayV8(isolate, ctx, GetProperty(ctx, inner, "lhQuotas")),
    };
}

auto NtEventRouter::instance() noexcept -> NtEventRouter& {
    return NtSubsystem::EventRouter();
}

bool NtEventRouter::registerKernelListener(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Object>  svcObj,
                                           const std::string_view       addMethod,
                                           const std::string_view       removeMethod,
                                           const v8::Local<v8::Value>   proxy) {
    if (isolate == nullptr || ctx.IsEmpty() || svcObj.IsEmpty() || proxy.IsEmpty()) {
        return false;
    }
    v8::Local<v8::Value> args[1] = {proxy};
    const auto           res     = CallMethod(ctx, svcObj, addMethod, args);
    if (!res) {
        return false;
    }
    const auto      tokenVal = !res->IsEmpty() && !(*res)->IsUndefined() && !(*res)->IsNull() ? *res : proxy;
    std::lock_guard lock(mListenersMutex);
    mRegisteredListeners.push_back(RegisteredKernelListener{
            .service      = SessionDetail::WrapV8Value(isolate, ctx, svcObj),
            .removeMethod = std::string{removeMethod},
            .token        = SessionDetail::WrapV8Value(isolate, ctx, tokenVal),
    });
    return true;
}

void NtEventRouter::detachFromSession(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) noexcept {
    std::vector<RegisteredKernelListener> listeners;
    {
        std::lock_guard lock(mListenersMutex);
        listeners.swap(mRegisteredListeners);
    }
    if (isolate != nullptr && !ctx.IsEmpty() && v8::Isolate::TryGetCurrent() == isolate) {
        const v8::TryCatch tc(isolate);
        for (auto it = listeners.rbegin(); it != listeners.rend(); ++it) {
            const auto svcObj = SessionDetail::AsV8Object(it->service, isolate);
            if (const auto token = it->token.local(isolate);
                !svcObj.IsEmpty() && !token.IsEmpty() && !token->IsUndefined() && !token->IsNull()) {
                v8::Local<v8::Value> rmArgs[1] = {token};
                (void) CallMethod(ctx, svcObj, it->removeMethod, rmArgs);
            }
        }
    }
    listeners.clear();
    reset();
}

void NtEventRouter::reset() noexcept {
    {
        std::lock_guard lock(mListenersMutex);
        mRegisteredListeners.clear();
    }
    mCorrelator.reset("NtEventRouter reset");
    mSentMsgSeen.clear();
    mRecallSeen.clear();
    mFileUploadSeen.clear();
    mGroupNotifySeen.clear();
    mFriendReqSeen.clear();
    mGroupMuteSeen.clear();
    mAttached.store(false, std::memory_order_release);
    mProfileAttached.store(false, std::memory_order_release);
    mSearchAttached.store(false, std::memory_order_release);
    mCollectionAttached.store(false, std::memory_order_release);
    mSettingAttached.store(false, std::memory_order_release);
    mVasAttached.store(false, std::memory_order_release);
}

void NtEventRouter::ensureServiceListenersAttached(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
    if (!mProfileAttached.load(std::memory_order_acquire)) {
        if (const auto profSvc = ResolveKernelService(isolate, ctx, "ProfileService"); !profSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onSelfStatusChanged", &OnSelfStatusChangedCallback);
            bindFnProp(isolate, ctx, handlers, "onStatusUpdate", &OnStatusUpdateCallback);
            bindFnProp(isolate, ctx, handlers, "onProfileSimpleChanged", &OnProfileSimpleChangedCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       profSvc,
                                       "addKernelProfileListener",
                                       "removeKernelProfileListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                mProfileAttached.store(true, std::memory_order_release);
            }
        }
    }
    if (!mSearchAttached.load(std::memory_order_acquire)) {
        if (const auto searchSvc = ResolveKernelService(isolate, ctx, "SearchService"); !searchSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onSearchResult", &OnSearchResultCallback);
            bindFnProp(isolate, ctx, handlers, "onSearchGroupResult", &OnSearchGroupResultCallback);
            bindFnProp(isolate, ctx, handlers, "onSearchLocalInfoResult", &OnSearchLocalInfoResultCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       searchSvc,
                                       "addKernelSearchListener",
                                       "removeKernelSearchListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                mSearchAttached.store(true, std::memory_order_release);
            }
        }
    }
    if (!mCollectionAttached.load(std::memory_order_acquire)) {
        if (const auto collSvc = ResolveKernelService(isolate, ctx, "CollectionService"); !collSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate,
                       ctx,
                       handlers,
                       "onCreateNewCollectionItemSuccess",
                       &OnCreateNewCollectionItemSuccessCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       collSvc,
                                       "addKernelCollectionListener",
                                       "removeKernelCollectionListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                mCollectionAttached.store(true, std::memory_order_release);
            }
        }
    }
    if (!mSettingAttached.load(std::memory_order_acquire)) {
        if (const auto setSvc = ResolveKernelService(isolate, ctx, "SettingService"); !setSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onNumSettingChanged", &OnNumSettingChangedCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       setSvc,
                                       "addKernelSettingListener",
                                       "removeKernelSettingListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                mSettingAttached.store(true, std::memory_order_release);
            }
        }
    }
    if (!mVasAttached.load(std::memory_order_acquire)) {
        int vasCount = 0;
        if (const auto clubSvc = ResolveKernelService(isolate, ctx, "VasClubService"); !clubSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onVipDataFlagChanged", &OnVipDataFlagChangedCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       clubSvc,
                                       "addKernelVasClubListener",
                                       "removeKernelVasClubListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                ++vasCount;
            }
        }
        if (const auto sysUpdSvc = ResolveKernelService(isolate, ctx, "VasSystemUpdateService"); !sysUpdSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onMaterialChangedByPush", &OnVasMaterialChangedByPushCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       sysUpdSvc,
                                       "addKernelVasSystemUpdateListener",
                                       "removeKernelVasSystemUpdateListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                ++vasCount;
            }
        }
        if (const auto skinSvc = ResolveKernelService(isolate, ctx, "SkinService"); !skinSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onThemeInfoChange", &OnSkinThemeInfoChangeCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       skinSvc,
                                       "addKernelSkinListener",
                                       "removeKernelSkinListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                ++vasCount;
            }
        }
        if (const auto vgSvc = ResolveKernelService(isolate, ctx, "VasGroupService"); !vgSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onUserQuotasChanged", &OnVasGroupUserQuotasChangedCallback);
            if (registerKernelListener(isolate,
                                       ctx,
                                       vgSvc,
                                       "addListener",
                                       "removeListener",
                                       CreateJsListenerProxy(isolate, ctx, handlers))) {
                ++vasCount;
            }
        }
        if (vasCount > 0) {
            mVasAttached.store(true, std::memory_order_release);
        }
    }
}

void NtEventRouter::attachToSession(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> ctx,
                                    v8::Local<v8::Object>        sessionObj) {
    if (sessionObj.IsEmpty() || mAttached.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    int attachedServices = 0;

    if (auto msgSvc = CallMethod(ctx, sessionObj, "getMsgService"); msgSvc && (*msgSvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onRecvMsg", &OnMsgArrayReceived);
        bindFnProp(isolate, ctx, handlers, "onRecvOnlineFileMsg", &OnOnlineOrOfflineFileMsgCallback);
        bindFnProp(isolate, ctx, handlers, "onRecvOfflineFileMsg", &OnOnlineOrOfflineFileMsgCallback);
        bindFnProp(isolate, ctx, handlers, "onAddSendMsg", &OnAddSendMsgReceived);
        bindFnProp(isolate, ctx, handlers, "onMsgRecall", &OnMsgRecallCallback);
        bindFnProp(isolate, ctx, handlers, "onMsgInfoListUpdate", &OnMsgInfoListUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onInputStatusPush", &OnInputStatusPushCallback);
        bindFnProp(isolate, ctx, handlers, "onKickedOffLine", &OnKickedOffLineCallback);
        bindFnProp(isolate, ctx, handlers, "onRichMediaUploadComplete", &OnRichMediaUploadCompleteCallback);
        bindFnProp(isolate, ctx, handlers, "onRichMediaDownloadComplete", &OnRichMediaDownloadCompleteCallback);
        bindFnProp(isolate, ctx, handlers, "onRichMediaProgerssUpdate", &OnRichMediaProgressUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onEmojiDownloadComplete", &OnEmojiDownloadCompleteCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupFileInfoUpdate", &OnGroupFileInfoUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onSearchGroupFileInfoUpdate", &OnSearchGroupFileInfoUpdateCallback);
        if (registerKernelListener(isolate,
                                   ctx,
                                   msgSvc->As<v8::Object>(),
                                   "addKernelMsgListener",
                                   "removeKernelMsgListener",
                                   CreateJsListenerProxy(isolate, ctx, handlers))) {
            ++attachedServices;
        }
    }

    if (auto buddySvc = CallMethod(ctx, sessionObj, "getBuddyService"); buddySvc && (*buddySvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onBuddyReqChange", &OnBuddyReqChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onDoubtBuddyReqChange", &OnDoubtBuddyReqChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onBuddyDeleted", &OnBuddyDeletedCallback);
        if (registerKernelListener(isolate,
                                   ctx,
                                   buddySvc->As<v8::Object>(),
                                   "addKernelBuddyListener",
                                   "removeKernelBuddyListener",
                                   CreateJsListenerProxy(isolate, ctx, handlers))) {
            ++attachedServices;
        }
    }

    if (auto grpSvc = CallMethod(ctx, sessionObj, "getGroupService"); grpSvc && (*grpSvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onGroupListUpdate", &OnGroupListUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupDetailInfoChange", &OnGroupDetailInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupDetailInfoListChange", &OnGroupDetailInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupAllInfoChange", &OnGroupAllInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupAllInfoListChange", &OnGroupAllInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onMemberInfoChange", &OnMemberInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onShutUpMemberListChanged", &OnShutUpMemberListChangedCallback);
        bindFnProp(isolate, ctx, handlers, "onSearchMemberChange", &OnSearchMemberChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGetGroupBulletinListResult", &OnGetGroupBulletinListResultCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupNotifiesUpdated", &OnGroupNotifiesUpdatedCallback);
        if (registerKernelListener(isolate,
                                   ctx,
                                   grpSvc->As<v8::Object>(),
                                   "addKernelGroupListener",
                                   "removeKernelGroupListener",
                                   CreateJsListenerProxy(isolate, ctx, handlers))) {
            ++attachedServices;
        }
    }

    if (auto rcSvc = CallMethod(ctx, sessionObj, "getRecentContactService"); rcSvc && (*rcSvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onRecentContactListChanged", &OnRecentContactListChangedCallback);
        if (registerKernelListener(isolate,
                                   ctx,
                                   rcSvc->As<v8::Object>(),
                                   "addKernelRecentContactListener",
                                   "removeKernelRecentContactListener",
                                   CreateJsListenerProxy(isolate, ctx, handlers))) {
            ++attachedServices;
        }
    }

    if (const auto guildSvc = ResolveKernelService(isolate, ctx, "GuildService"); !guildSvc.IsEmpty()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onGetSelfTinyId", &OnGuildSelfTinyIdCallback);
        bindFnProp(
                isolate, ctx, handlers, "onGuildUserAvatarPendantsUpdated", &OnGuildUserAvatarPendantsUpdatedCallback);
        if (registerKernelListener(isolate,
                                   ctx,
                                   guildSvc,
                                   "addKernelGuildListener",
                                   "removeKernelGuildListener",
                                   CreateJsListenerProxy(isolate, ctx, handlers))) {
            ++attachedServices;
        }
    }

    ensureServiceListenersAttached(isolate, ctx);
    RouterLogger().debug("Kernel session listeners registered (services={})", attachedServices);
}

} // namespace CloverNT::Core::Nt
