#include <CloverNT/Core/Nt/Session/NtEventRouterInternal.hpp>

namespace CloverNT::Core::NtEngine {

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
            setProp(ctx, obj, name, fn);
        }
    }

} // namespace

auto parseUserStatusV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> Nt::UserStatusDetail {
    const auto infoVal = getProp(ctx, obj, "info");
    const auto inner =
            !infoVal.IsEmpty() && infoVal->IsObject() && !infoVal->IsArray() ? infoVal.As<v8::Object>() : obj;
    Nt::UserStatusDetail d{};
    d.uid           = toUtf8(isolate, getProp(ctx, inner, "uid"));
    d.uin           = toInt64(ctx, getProp(ctx, inner, "uin"));
    d.status        = toInt32(ctx, getProp(ctx, inner, "status"));
    d.extStatus     = toInt32(ctx, getProp(ctx, inner, "extStatus"));
    d.batteryStatus = toInt32(ctx, getProp(ctx, inner, "batteryStatus"));
    d.termDesc      = toUtf8(isolate, getProp(ctx, inner, "termDesc"));
    if (const auto cust = getProp(ctx, inner, "customStatus"); !cust.IsEmpty() && cust->IsObject()) {
        const auto cObj = cust.As<v8::Object>();
        d.customText    = toUtf8(isolate, getProp(ctx, cObj, "wording"));
        d.customFaceId  = toInt32(ctx, getProp(ctx, cObj, "faceId"));
    }
    if (d.customText.empty()) {
        if (const auto descInfo = getProp(ctx, inner, "customStatusDescInfo");
            !descInfo.IsEmpty() && descInfo->IsObject()) {
            if (const auto dObj = descInfo.As<v8::Object>();
                toInt32(ctx, getProp(ctx, dObj, "hasCustomInfo"), 0) != 0) {
                d.customText = toUtf8(isolate, getProp(ctx, dObj, "customDesc"));
            }
        }
    }
    return d;
}

auto parseGroupObject(v8::Isolate*                 isolate,
                      const v8::Local<v8::Context> ctx,
                      const v8::Local<v8::Object>  obj,
                      bool*                        outHasRole) -> Nt::GroupInfo {
    Nt::GroupInfo g;
    g.groupCode = toUtf8(isolate, getProp(ctx, obj, "groupCode"));
    (void) std::from_chars(g.groupCode.data(), g.groupCode.data() + g.groupCode.size(), g.groupId);
    g.groupName = toUtf8(isolate, getProp(ctx, obj, "groupName"));
    if (g.groupName.empty()) {
        g.groupName = toUtf8(isolate, getProp(ctx, obj, "longGroupName"));
    }
    g.remark         = toUtf8(isolate, getProp(ctx, obj, "remarkName"));
    g.memberCount    = toInt32(ctx, getProp(ctx, obj, "memberCount"), toInt32(ctx, getProp(ctx, obj, "memberNum")));
    g.maxMemberCount = toInt32(ctx, getProp(ctx, obj, "maxMember"), toInt32(ctx, getProp(ctx, obj, "maxMemberNum")));
    g.groupLevel     = toInt32(ctx, getProp(ctx, obj, "groupGrade"));
    g.ownerUin       = toInt64(ctx, getProp(ctx, obj, "ownerUin"));
    g.ownerUid       = toUtf8(isolate, getProp(ctx, obj, "ownerUid"));
    if (const auto ownerIdObj = getProp(ctx, obj, "groupOwnerId"); ownerIdObj->IsObject()) {
        const auto oObj = ownerIdObj.As<v8::Object>();
        if (g.ownerUin == 0) {
            g.ownerUin = toInt64(ctx, getProp(ctx, oObj, "memberUin"));
        }
        if (g.ownerUid.empty()) {
            g.ownerUid = toUtf8(isolate, getProp(ctx, oObj, "memberUid"));
        }
    }
    if (g.ownerUin == 0 && !g.ownerUid.empty()) {
        g.ownerUin = resolveUinFromKernelSync(isolate, ctx, g.ownerUid);
    } else if (g.ownerUin > 0 && !g.ownerUid.empty()) {
        NtStore::instance().recordUidUin(g.ownerUid, g.ownerUin);
    }
    g.createTime = toInt64(ctx, getProp(ctx, obj, "createTime"), toInt64(ctx, getProp(ctx, obj, "groupCreateTime")));
    for (const std::string_view memoKey: {"richFingerMemo", "fingerMemo", "groupMemo"}) {
        if (const auto memoVal = getProp(ctx, obj, memoKey); !memoVal.IsEmpty() && memoVal->IsString()) {
            if (auto s = toUtf8(isolate, memoVal); !s.empty()) {
                g.description = std::move(s);
                break;
            }
        }
    }
    const auto roleProp    = getProp(ctx, obj, "memberRole");
    const auto cmdPrivProp = getProp(ctx, obj, "cmdUinPrivilege");
    const bool hasRole     = (!roleProp.IsEmpty() && !roleProp->IsUndefined() && !roleProp->IsNull()) ||
                             (!cmdPrivProp.IsEmpty() && !cmdPrivProp->IsUndefined() && !cmdPrivProp->IsNull());
    if (outHasRole != nullptr) {
        *outHasRole = hasRole;
    }
    const int role  = toInt32(ctx, roleProp, toInt32(ctx, cmdPrivProp, 0));
    g.isOwner       = role == 4;
    g.isAdmin       = role == 3 || role == 4;
    const auto shut = toInt64(
            ctx, getProp(ctx, obj, "shutUpAllTimestamp"), toInt64(ctx, getProp(ctx, obj, "groupShutupExpireTime")));
    g.wholeMuted = shut == -1 || shut == 0xFFFFFFFFLL || shut > nowUnixSeconds();
    if (g.groupId > 0) {
        g.avatarUrl          = formatGroupAvatarUrl(g.groupId);
        const auto isConf    = getProp(ctx, obj, "isConf");
        const auto isConfGrp = getProp(ctx, obj, "isConfGroup");
        if (!isConf.IsEmpty() && isConf->IsBoolean()) {
            NtStore::instance().setGroupIsConf(g.groupId, isConf->BooleanValue(isolate));
        } else if (!isConfGrp.IsEmpty() && (isConfGrp->IsBoolean() || isConfGrp->IsNumber())) {
            NtStore::instance().setGroupIsConf(g.groupId, toBool(isolate, isConfGrp, false));
        }
    }
    return g;
}

auto parseGroupBulletinFeed(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, v8::Local<v8::Object> f)
        -> Nt::GroupAnnouncementInfo {
    Nt::GroupAnnouncementInfo ann;
    ann.noticeId = toUtf8(isolate, getProp(ctx, f, "feedId"));
    if (ann.noticeId.empty()) {
        ann.noticeId = toUtf8(isolate, getProp(ctx, f, "feedsId"));
    }
    ann.senderUin      = toInt64(ctx, getProp(ctx, f, "uin"));
    ann.publishTime    = toInt64(ctx, getProp(ctx, f, "publishTime"));
    ann.pinned         = toInt32(ctx, getProp(ctx, f, "pinned")) != 0;
    ann.confirmedCount = toInt32(ctx, getProp(ctx, f, "cn"), toInt32(ctx, getProp(ctx, f, "readNum")));
    if (const auto msg = getProp(ctx, f, "msg"); msg->IsObject()) {
        const auto mObj = msg.As<v8::Object>();
        auto       raw  = toUtf8(isolate, getProp(ctx, mObj, "text"));
        if (raw.empty()) {
            raw = toUtf8(isolate, getProp(ctx, mObj, "textFace"));
        }
        ann.content = decodeBulletinText(raw);
        if (const auto pics = getProp(ctx, mObj, "pics"); pics->IsArray() && pics.As<v8::Array>()->Length() > 0) {
            v8::Local<v8::Value> p0;
            if (pics.As<v8::Array>()->Get(ctx, 0).ToLocal(&p0) && p0->IsObject()) {
                ann.imageId     = toUtf8(isolate, getProp(ctx, p0.As<v8::Object>(), "id"));
                ann.imageWidth  = toInt32(ctx, getProp(ctx, p0.As<v8::Object>(), "width"));
                ann.imageHeight = toInt32(ctx, getProp(ctx, p0.As<v8::Object>(), "height"));
            }
        }
    }
    return ann;
}

namespace {

    [[nodiscard]] auto
    parsePrivilegeIconItemsV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> arrVal)
            -> std::vector<Nt::VasPrivilegeIconItem> {
        std::vector<Nt::VasPrivilegeIconItem> out;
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
            out.push_back(Nt::VasPrivilegeIconItem{
                    .type          = toInt32(ctx, getProp(ctx, o, "type")),
                    .level         = toInt32(ctx, getProp(ctx, o, "level")),
                    .flag          = toInt32(ctx, getProp(ctx, o, "flag")),
                    .isOfficial    = toInt32(ctx, getProp(ctx, o, "isOfficial")) != 0 ||
                                     toBool(isolate, getProp(ctx, o, "isOfficial"), false),
                    .iconUrl       = toUtf8(isolate, getProp(ctx, o, "iconUrl")),
                    .deluxeIconUrl = toUtf8(isolate, getProp(ctx, o, "deluxeIconUrl")),
                    .jumpUrl       = toUtf8(isolate, getProp(ctx, o, "jumpUrl")),
            });
        }
        return out;
    }

    [[nodiscard]] auto parseQuotaArrayV8(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const v8::Local<v8::Value> arrVal) -> std::vector<Nt::GroupUpgradeQuotaItem> {
        std::vector<Nt::GroupUpgradeQuotaItem> out;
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
            out.push_back(Nt::GroupUpgradeQuotaItem{
                    .name        = toUtf8(isolate, getProp(ctx, o, "name")),
                    .desc        = toUtf8(isolate, getProp(ctx, o, "desc")),
                    .btnDesc     = toUtf8(isolate, getProp(ctx, o, "btnDesc")),
                    .link        = toUtf8(isolate, getProp(ctx, o, "link")),
                    .memberCount = toInt32(ctx, getProp(ctx, o, "memberCount")),
                    .toastMsg    = toUtf8(isolate, getProp(ctx, o, "toastMsg")),
                    .btnEnable   = toBool(isolate, getProp(ctx, o, "btnEnable"), false),
                    .vipIcon     = toUtf8(isolate, getProp(ctx, o, "vipIcon")),
            });
        }
        return out;
    }

} // namespace

auto parseUserVasInfoV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> Nt::UserVasInfo {
    Nt::UserVasInfo info{};
    info.uid                 = toUtf8(isolate, getProp(ctx, obj, "uid"));
    info.uin                 = toInt64(ctx, getProp(ctx, obj, "uin"));
    info.vipFlag             = toBool(isolate, getProp(ctx, obj, "vipFlag"), false);
    info.yearVipFlag         = toBool(isolate, getProp(ctx, obj, "yearVipFlag"), false);
    info.svipFlag            = toBool(isolate, getProp(ctx, obj, "svipFlag"), false);
    info.vipLevel            = toInt32(ctx, getProp(ctx, obj, "vipLevel"));
    info.bigClub             = toBool(isolate, getProp(ctx, obj, "bigClub"), false);
    info.bigClubLevel        = toInt32(ctx, getProp(ctx, obj, "bigClubLevel"));
    info.nameplateVipType    = toInt32(ctx, getProp(ctx, obj, "nameplateVipType"));
    info.grayNameplateFlag   = toInt32(ctx, getProp(ctx, obj, "grayNameplateFlag"));
    info.extendNameplateId   = toInt32(ctx, getProp(ctx, obj, "extendNameplateId"));
    info.diyFontId           = toInt32(ctx, getProp(ctx, obj, "diyFontId"));
    info.vipStartFlag        = toInt32(ctx, getProp(ctx, obj, "vipStartFlag"));
    info.vipDataFlag         = toInt32(ctx, getProp(ctx, obj, "vipDataFlag"));
    info.pendantId           = toInt64(ctx, getProp(ctx, obj, "pendantId"));
    info.pendantDiyId        = toInt32(ctx, getProp(ctx, obj, "pendantDiyId"));
    info.faceId              = toInt32(ctx, getProp(ctx, obj, "faceId"));
    info.vipFont             = toInt32(ctx, getProp(ctx, obj, "vipFont"));
    info.vipFontType         = toInt32(ctx, getProp(ctx, obj, "vipFontType"));
    info.magicFont           = toInt32(ctx, getProp(ctx, obj, "magicFont"));
    info.fontEffect          = toInt32(ctx, getProp(ctx, obj, "fontEffect"));
    info.newLoverDiamondFlag = toInt32(ctx, getProp(ctx, obj, "newLoverDiamondFlag"));
    info.superVipTemplateId  = toInt32(ctx, getProp(ctx, obj, "superVipTemplateId"));
    info.vipNameColorId      = toInt64(ctx, getProp(ctx, obj, "vipNameColorId"));

    info.gameInfo.gameCardId        = toInt64(ctx, getProp(ctx, obj, "gameCardId"));
    info.gameInfo.gameNameplateId   = toInt64(ctx, getProp(ctx, obj, "gameNameplateId"));
    info.gameInfo.gameLastLoginTime = toInt64(ctx, getProp(ctx, obj, "gameLastLoginTime"));
    info.gameInfo.gameRank          = toInt32(ctx, getProp(ctx, obj, "gameRank"));
    info.gameInfo.gameIconShowFlag  = toBool(isolate, getProp(ctx, obj, "gameIconShowFlag"), false);

    auto diyArr = getProp(ctx, obj, "diyNameplateIDs");
    if (diyArr.IsEmpty() || !diyArr->IsArray()) {
        diyArr = getProp(ctx, obj, "diyNameplateIds");
    }
    if (!diyArr.IsEmpty() && diyArr->IsArray()) {
        const auto arr = diyArr.As<v8::Array>();
        info.diyNameplateIds.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem)) {
                info.diyNameplateIds.push_back(toInt32(ctx, elem));
            }
        }
    }

    if (const auto priv = getProp(ctx, obj, "privilegeIcon"); !priv.IsEmpty() && priv->IsObject()) {
        const auto po                    = priv.As<v8::Object>();
        info.privilegeIcon.jumpUrl       = toUtf8(isolate, getProp(ctx, po, "jumpUrl"));
        info.privilegeIcon.openIconList  = parsePrivilegeIconItemsV8(isolate, ctx, getProp(ctx, po, "openIconList"));
        info.privilegeIcon.closeIconList = parsePrivilegeIconItemsV8(isolate, ctx, getProp(ctx, po, "closeIconList"));
    }
    return info;
}

auto parseSkinThemeInfoV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> Nt::SkinThemeInfo {
    auto inner = obj;
    if (const auto ti = getProp(ctx, obj, "themeInfo"); !ti.IsEmpty() && ti->IsObject() && !ti->IsArray()) {
        inner = ti.As<v8::Object>();
    }
    Nt::SkinThemeInfo out{};
    out.themeId = toUtf8(isolate, getProp(ctx, inner, "themeId"));
    if (out.themeId.empty()) {
        out.themeId = toUtf8(isolate, getProp(ctx, obj, "themeId"));
    }
    out.name = toUtf8(isolate, getProp(ctx, inner, "themeName"));
    if (out.name.empty()) {
        out.name = toUtf8(isolate, getProp(ctx, inner, "name"));
    }
    out.isDark       = toBool(isolate, getProp(ctx, inner, "isDark"), false) ||
                       toBool(isolate, getProp(ctx, inner, "isNight"), false);
    out.primaryColor = toUtf8(isolate, getProp(ctx, inner, "primaryColor"));
    if (out.primaryColor.empty()) {
        out.primaryColor = toUtf8(isolate, getProp(ctx, inner, "customPrimaryColor"));
    }
    out.resourcePath = toUtf8(isolate, getProp(ctx, inner, "themePath"));
    if (out.resourcePath.empty()) {
        out.resourcePath = toUtf8(isolate, getProp(ctx, inner, "resourcePath"));
    }
    out.previewUrl = toUtf8(isolate, getProp(ctx, inner, "previewUrl"));
    if (out.previewUrl.empty()) {
        out.previewUrl = toUtf8(isolate, getProp(ctx, inner, "coverUrl"));
    }
    out.rawJson = v8ToJson(isolate, ctx, inner).dump();
    return out;
}

auto parseGroupUpgradeQuotasV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj)
        -> Nt::GroupUpgradeQuotaInfo {
    auto inner = obj;
    if (const auto qVal = getProp(ctx, obj, "quotas"); !qVal.IsEmpty() && qVal->IsObject() && !qVal->IsArray()) {
        inner = qVal.As<v8::Object>();
    }
    return Nt::GroupUpgradeQuotaInfo{
            .quotas   = parseQuotaArrayV8(isolate, ctx, getProp(ctx, inner, "quotas")),
            .lhQuotas = parseQuotaArrayV8(isolate, ctx, getProp(ctx, inner, "lhQuotas")),
    };
}

auto NtEventRouter::instance() noexcept -> NtEventRouter& {
    static auto* const sInstance = new NtEventRouter{};
    return *sInstance;
}

void NtEventRouter::reset() noexcept {
    std::lock_guard lock(mWaitMutex);
    mGroupFileWaiters.clear();
    mGroupFileSearchWaiters.clear();
    mBulletinWaiters.clear();
    mDownloadWaiters.clear();
    mUploadWaiters.clear();
    mEmojiWaiters.clear();
    mPttWaiters.clear();
    mQrWaiters.clear();
    mAddSendMsgWaiters.clear();
    mGroupListWaiters.clear();
    mGroupDetailWaiters.clear();
    mGroupShutUpWaiters.clear();
    mGroupMemberSearchWaiters.clear();
    mBuddyReqWaiters.clear();
    mDoubtBuddyReqWaiters.clear();
    mSelfStatusWaiters.clear();
    mUserStatusWaiters.clear();
    mStrangerSearchWaiters.clear();
    mGroupSearchWaiters.clear();
    mLocalInfoSearchWaiters.clear();
    mCollectionCreateWaiters.clear();
    mNumSettingWaiters.clear();
    mCachedNumSettings.clear();
    mAttached           = false;
    mProfileAttached    = false;
    mSearchAttached     = false;
    mCollectionAttached = false;
    mSettingAttached    = false;
    mVasAttached        = false;
}

void NtEventRouter::ensureServiceListenersAttached(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
    if (!mProfileAttached) {
        if (const auto profSvc = resolveKernelService(isolate, ctx, "ProfileService"); !profSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onSelfStatusChanged", &onSelfStatusChangedCallback);
            bindFnProp(isolate, ctx, handlers, "onStatusUpdate", &onStatusUpdateCallback);
            bindFnProp(isolate, ctx, handlers, "onProfileSimpleChanged", &onProfileSimpleChangedCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, profSvc, "addKernelProfileListener", args)) {
                mProfileAttached = true;
            }
        }
    }
    if (!mSearchAttached) {
        if (const auto searchSvc = resolveKernelService(isolate, ctx, "SearchService"); !searchSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onSearchResult", &onSearchResultCallback);
            bindFnProp(isolate, ctx, handlers, "onSearchGroupResult", &onSearchGroupResultCallback);
            bindFnProp(isolate, ctx, handlers, "onSearchLocalInfoResult", &onSearchLocalInfoResultCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, searchSvc, "addKernelSearchListener", args)) {
                mSearchAttached = true;
            }
        }
    }
    if (!mCollectionAttached) {
        if (const auto collSvc = resolveKernelService(isolate, ctx, "CollectionService"); !collSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate,
                       ctx,
                       handlers,
                       "onCreateNewCollectionItemSuccess",
                       &onCreateNewCollectionItemSuccessCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, collSvc, "addKernelCollectionListener", args)) {
                mCollectionAttached = true;
            }
        }
    }
    if (!mSettingAttached) {
        if (const auto setSvc = resolveKernelService(isolate, ctx, "SettingService"); !setSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onNumSettingChanged", &onNumSettingChangedCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, setSvc, "addKernelSettingListener", args)) {
                mSettingAttached = true;
            }
        }
    }
    if (!mVasAttached) {
        int vasCount = 0;
        if (const auto clubSvc = resolveKernelService(isolate, ctx, "VasClubService"); !clubSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onVipDataFlagChanged", &onVipDataFlagChangedCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, clubSvc, "addKernelVasClubListener", args)) {
                ++vasCount;
            }
        }
        if (const auto sysUpdSvc = resolveKernelService(isolate, ctx, "VasSystemUpdateService"); !sysUpdSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onMaterialChangedByPush", &onVasMaterialChangedByPushCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, sysUpdSvc, "addKernelVasSystemUpdateListener", args)) {
                ++vasCount;
            }
        }
        if (const auto skinSvc = resolveKernelService(isolate, ctx, "SkinService"); !skinSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onThemeInfoChange", &onSkinThemeInfoChangeCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, skinSvc, "addKernelSkinListener", args)) {
                ++vasCount;
            }
        }
        if (const auto vgSvc = resolveKernelService(isolate, ctx, "VasGroupService"); !vgSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onUserQuotasChanged", &onVasGroupUserQuotasChangedCallback);
            v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
            if (callMethod(ctx, vgSvc, "addListener", args)) {
                ++vasCount;
            }
        }
        if (vasCount > 0) {
            mVasAttached = true;
        }
    }
}

void NtEventRouter::attachToSession(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> ctx,
                                    v8::Local<v8::Object>        sessionObj) {
    if (mAttached || sessionObj.IsEmpty()) {
        return;
    }
    mAttached = true;

    int attachedServices = 0;

    if (auto msgSvc = callMethod(ctx, sessionObj, "getMsgService"); msgSvc && (*msgSvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onRecvMsg", &onMsgArrayReceived);
        bindFnProp(isolate, ctx, handlers, "onRecvOnlineFileMsg", &onOnlineOrOfflineFileMsgCallback);
        bindFnProp(isolate, ctx, handlers, "onRecvOfflineFileMsg", &onOnlineOrOfflineFileMsgCallback);
        bindFnProp(isolate, ctx, handlers, "onAddSendMsg", &onAddSendMsgReceived);
        bindFnProp(isolate, ctx, handlers, "onMsgRecall", &onMsgRecallCallback);
        bindFnProp(isolate, ctx, handlers, "onMsgInfoListUpdate", &onMsgInfoListUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onInputStatusPush", &onInputStatusPushCallback);
        bindFnProp(isolate, ctx, handlers, "onKickedOffLine", &onKickedOffLineCallback);
        bindFnProp(isolate, ctx, handlers, "onRichMediaUploadComplete", &onRichMediaUploadCompleteCallback);
        bindFnProp(isolate, ctx, handlers, "onRichMediaDownloadComplete", &onRichMediaDownloadCompleteCallback);
        bindFnProp(isolate, ctx, handlers, "onEmojiDownloadComplete", &onEmojiDownloadCompleteCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupFileInfoUpdate", &onGroupFileInfoUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onSearchGroupFileInfoUpdate", &onSearchGroupFileInfoUpdateCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, msgSvc->As<v8::Object>(), "addKernelMsgListener", args);
        ++attachedServices;
    }

    if (auto buddySvc = callMethod(ctx, sessionObj, "getBuddyService"); buddySvc && (*buddySvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onBuddyReqChange", &onBuddyReqChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onDoubtBuddyReqChange", &onDoubtBuddyReqChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onBuddyDeleted", &onBuddyDeletedCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, buddySvc->As<v8::Object>(), "addKernelBuddyListener", args);
        ++attachedServices;
    }

    if (auto grpSvc = callMethod(ctx, sessionObj, "getGroupService"); grpSvc && (*grpSvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onGroupListUpdate", &onGroupListUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupDetailInfoChange", &onGroupDetailInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupDetailInfoListChange", &onGroupDetailInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupAllInfoChange", &onGroupDetailInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupAllInfoListChange", &onGroupListUpdateCallback);
        bindFnProp(isolate, ctx, handlers, "onMemberInfoChange", &onMemberInfoChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onShutUpMemberListChanged", &onShutUpMemberListChangedCallback);
        bindFnProp(isolate, ctx, handlers, "onSearchMemberChange", &onSearchMemberChangeCallback);
        bindFnProp(isolate, ctx, handlers, "onGetGroupBulletinListResult", &onGetGroupBulletinListResultCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupNotifiesUpdated", &onGroupNotifiesUpdatedCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, grpSvc->As<v8::Object>(), "addKernelGroupListener", args);
        ++attachedServices;
    }

    if (auto rcSvc = callMethod(ctx, sessionObj, "getRecentContactService"); rcSvc && (*rcSvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onRecentContactListChanged", &onRecentContactListChangedCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, rcSvc->As<v8::Object>(), "addKernelRecentContactListener", args);
        ++attachedServices;
    }

    if (const auto guildSvc = resolveKernelService(isolate, ctx, "GuildService"); !guildSvc.IsEmpty()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onGetSelfTinyId", &onGuildSelfTinyIdCallback);
        bindFnProp(
                isolate, ctx, handlers, "onGuildUserAvatarPendantsUpdated", &onGuildUserAvatarPendantsUpdatedCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, guildSvc, "addKernelGuildListener", args);
        ++attachedServices;
    }

    ensureServiceListenersAttached(isolate, ctx);
    routerLogger().debug("Kernel session listeners registered (services={})", attachedServices);
}

} // namespace CloverNT::Core::NtEngine
