#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/MessageCodec.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <charconv>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt::Codec {

namespace {

    [[nodiscard]] auto resolveAuthenticMediaUrl(const std::string_view originUrl, const std::string_view localPath)
            -> std::string {
        if (!originUrl.empty()) {
            if (originUrl.starts_with("http://") || originUrl.starts_with("https://")) {
                if (!originUrl.contains("multimedia.nt.qq.com") || originUrl.contains("rkey=")) {
                    return std::string{originUrl};
                }
            } else if (originUrl.starts_with("/download")) {
                if (originUrl.contains("rkey=")) {
                    return "https://multimedia.nt.qq.com.cn" + std::string{originUrl};
                }
            } else if (originUrl.starts_with("/gchatpic_new")) {
                return "https://gchat.qpic.cn" + std::string{originUrl};
            } else if (originUrl.starts_with("/offpic_new")) {
                return "https://c2cpicdw.qpic.cn" + std::string{originUrl};
            }
        }
        if (!localPath.empty()) {
            const auto fsPath = Utf8ToPath(localPath);
            if (std::error_code ec; std::filesystem::exists(fsPath, ec) && !ec) {
                return MakeFileUri(fsPath);
            }
        }
        return {};
    }

    [[nodiscard]] auto copyFileViaWrapperOrFs(v8::Isolate*                 isolate,
                                              v8::Local<v8::Context>       ctx,
                                              const std::filesystem::path& src,
                                              const std::filesystem::path& dst) -> bool {
        std::error_code ec;
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
        }
        if (src == dst) {
            return true;
        }
        if (const auto util = NtSessionBridge::instance().wrapperUtil(isolate, ctx); !util.IsEmpty()) {
            v8::Local<v8::Value> args[2] = {V8Str(isolate, PathToUtf8(src)), V8Str(isolate, PathToUtf8(dst))};
            if (const auto res = CallMethod(ctx, util, "copyFile", args); res && ToBool(isolate, *res, false)) {
                return true;
            }
        }
        std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
        return !ec;
    }

    [[nodiscard]] auto getNtRichMediaCachePath(v8::Isolate*                 isolate,
                                               const v8::Local<v8::Context> ctx,
                                               const std::string_view       md5HexStr,
                                               const std::string_view       fileName,
                                               const int                    elementType,
                                               const int                    elementSubType = 0,
                                               const int                    thumbSize = 0) -> std::filesystem::path {
        if (const auto msgSvc = NtSessionBridge::instance().getService(isolate, ctx, "getMsgService");
            !msgSvc.IsEmpty()) {
            const auto info = v8::Object::New(isolate);
            SetPropertyStr(ctx, info, "md5HexStr", md5HexStr);
            SetPropertyStr(ctx, info, "fileName", fileName);
            SetPropertyInt(ctx, info, "elementType", elementType);
            SetPropertyInt(ctx, info, "elementSubType", elementSubType);
            SetPropertyInt(ctx, info, "thumbSize", thumbSize);
            SetPropertyBool(ctx, info, "needCreate", true);
            SetPropertyInt(ctx, info, "downloadType", 1);
            SetPropertyStr(ctx, info, "file_uuid", "");
            v8::Local<v8::Value> args[1] = {info};
            if (const auto res = CallMethod(ctx, msgSvc, "getRichMediaFilePathForGuild", args);
                res && (*res)->IsString()) {
                if (const auto pathStr = ToUtf8(isolate, *res); !pathStr.empty()) {
                    return Utf8ToPath(pathStr);
                }
            }
        }
        return {};
    }

    [[nodiscard]] auto makeBaseElem(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> ctx,
                                    const int                    elemType,
                                    const std::string_view       fieldKey,
                                    const v8::Local<v8::Value>   subObj) -> v8::Local<v8::Object> {
        const auto elem = v8::Object::New(isolate);
        SetPropertyInt(ctx, elem, "elementType", elemType);
        SetPropertyStr(ctx, elem, "elementId", "");
        SetProperty(ctx, elem, fieldKey, subObj);
        return elem;
    }

    [[nodiscard]] auto
    extractMessageVasInfoV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> rawMsg)
            -> std::optional<CloverNT::Nt::MessageVasInfo> {
        const auto attrsVal = GetProperty(ctx, rawMsg, "msgAttrs");
        if (attrsVal.IsEmpty() || (!attrsVal->IsMap() && !attrsVal->IsObject())) {
            return std::nullopt;
        }
        // kVasMsgInfo = 0
        const auto attrEntry = LookupV8MapOrObject(isolate, ctx, attrsVal, "0");
        if (attrEntry.IsEmpty() || !attrEntry->IsObject()) {
            return std::nullopt;
        }
        const auto vasVal = GetProperty(ctx, attrEntry.As<v8::Object>(), "vasMsgInfo");
        if (vasVal.IsEmpty() || !vasVal->IsObject()) {
            return std::nullopt;
        }
        const auto                   vo = vasVal.As<v8::Object>();
        CloverNT::Nt::MessageVasInfo info{};
        bool                         hasAny      = false;
        const auto                   assignInt32 = [&](std::int32_t& dst, const v8::Local<v8::Value> v) {
            if (!v.IsEmpty() && !v->IsUndefined() && !v->IsNull()) {
                const auto parsed = ToInt32(ctx, v, 0);
                if (parsed != 0) {
                    dst    = parsed;
                    hasAny = true;
                }
            }
        };
        const auto assignInt64 = [&](std::int64_t& dst, const v8::Local<v8::Value> v) {
            if (!v.IsEmpty() && !v->IsUndefined() && !v->IsNull()) {
                const auto parsed = ToInt64(ctx, v, 0);
                if (parsed != 0) {
                    dst    = parsed;
                    hasAny = true;
                }
            }
        };

        if (const auto ap = GetProperty(ctx, vo, "avatarPendantInfo"); !ap.IsEmpty() && ap->IsObject()) {
            const auto apo = ap.As<v8::Object>();
            assignInt32(info.avatarId, GetProperty(ctx, apo, "avatarId"));
            assignInt64(info.pendantId, GetProperty(ctx, apo, "pendantId"));
            assignInt32(info.pendantDiyInfoId, GetProperty(ctx, apo, "pendantDiyInfoId"));
        }
        if (const auto bi = GetProperty(ctx, vo, "bubbleInfo"); !bi.IsEmpty() && bi->IsObject()) {
            const auto bio = bi.As<v8::Object>();
            assignInt32(info.bubbleId, GetProperty(ctx, bio, "bubbleId"));
            assignInt32(info.bubbleDiyTextId, GetProperty(ctx, bio, "bubbleDiyTextId"));
            assignInt32(info.subBubbleId, GetProperty(ctx, bio, "subBubbleId"));
            assignInt32(info.canConvertToText, GetProperty(ctx, bio, "canConvertToText"));
        }
        if (const auto vf = GetProperty(ctx, vo, "vasFont"); !vf.IsEmpty() && vf->IsObject()) {
            const auto vfo = vf.As<v8::Object>();
            assignInt32(info.fontId, GetProperty(ctx, vfo, "fontId"));
            assignInt64(info.subFontId, GetProperty(ctx, vfo, "subFontId"));
            assignInt64(info.diyFontCfgUpdateTime, GetProperty(ctx, vfo, "diyFontCfgUpdateTime"));
            assignInt32(info.diyFontImageId, GetProperty(ctx, vfo, "diyFontImageId"));
            assignInt32(info.magicFontType, GetProperty(ctx, vfo, "magicFontType"));
        }
        if (const auto np = GetProperty(ctx, vo, "msgNamePlateInfo"); !np.IsEmpty() && np->IsObject()) {
            const auto npo = np.As<v8::Object>();
            assignInt32(info.msgVipType, GetProperty(ctx, npo, "msgVipType"));
            assignInt32(info.msgVipLevel, GetProperty(ctx, npo, "msgVipLevel"));
            assignInt32(info.msgBigClubFlag, GetProperty(ctx, npo, "msgBigClubFlag"));
            assignInt32(info.msgBigClubLevel, GetProperty(ctx, npo, "msgBigClubLevel"));
            assignInt32(info.grayNamePlate, GetProperty(ctx, npo, "grayNamePlate"));
            assignInt32(info.namePlateType, GetProperty(ctx, npo, "namePlateType"));
            assignInt32(info.vipStarFlag, GetProperty(ctx, npo, "vipStarFlag"));
            assignInt32(info.namePlateId, GetProperty(ctx, npo, "namePlateId"));
            assignInt32(info.extendNamePlateId, GetProperty(ctx, npo, "extendNamePlateId"));
            assignInt32(info.gameNamePlateId, GetProperty(ctx, npo, "gameNamePlateId"));
            assignInt32(info.aioBadgeShowSwitch, GetProperty(ctx, npo, "aioBadgeShowSwitch"));
            if (const auto arrVal = GetProperty(ctx, npo, "carouselNamePlateIds");
                !arrVal.IsEmpty() && arrVal->IsArray()) {
                const auto arr = arrVal.As<v8::Array>();
                info.carouselNamePlateIds.reserve(arr->Length());
                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (arr->Get(ctx, i).ToLocal(&elem)) {
                        const auto id = ToInt32(ctx, elem, 0);
                        if (id != 0) {
                            info.carouselNamePlateIds.push_back(id);
                            hasAny = true;
                        }
                    }
                }
            }
        }
        if (const auto ib = GetProperty(ctx, vo, "iceBreakInfo"); !ib.IsEmpty() && ib->IsObject()) {
            const auto ibo = ib.As<v8::Object>();
            assignInt32(info.iceBreakTemplateId, GetProperty(ctx, ibo, "templateID"));
            assignInt32(info.isIceBreakMsg, GetProperty(ctx, ibo, "isIceBreakMsg"));
        }
        return hasAny ? std::optional{std::move(info)} : std::nullopt;
    }

} // namespace

auto HydrateMessageRecord(v8::Isolate*           isolate,
                          v8::Local<v8::Context> ctx,
                          v8::Local<v8::Object>  rawMsg,
                          const bool             seedEmojiLikes) -> CloverNT::Nt::MessageRecord {
    CloverNT::Nt::MessageRecord rec;
    if (rawMsg.IsEmpty()) {
        return rec;
    }

    rec.msgId      = ToUtf8(isolate, GetProperty(ctx, rawMsg, "msgId"));
    rec.msgSeq     = ToInt64(ctx, GetProperty(ctx, rawMsg, "msgSeq"));
    rec.msgRandom  = ToInt64(ctx, GetProperty(ctx, rawMsg, "msgRandom"));
    rec.timestamp  = ToInt64(ctx, GetProperty(ctx, rawMsg, "msgTime"));
    rec.chatType   = ToInt32(ctx, GetProperty(ctx, rawMsg, "chatType"), 1);
    rec.peerUid    = ToUtf8(isolate, GetProperty(ctx, rawMsg, "peerUid"));
    rec.peerUin    = ToInt64(ctx, GetProperty(ctx, rawMsg, "peerUin"));
    rec.senderUid  = ToUtf8(isolate, GetProperty(ctx, rawMsg, "senderUid"));
    rec.senderUin  = ToInt64(ctx, GetProperty(ctx, rawMsg, "senderUin"));
    rec.senderName = ToUtf8(isolate, GetProperty(ctx, rawMsg, "sendNickName"));
    rec.senderCard = ToUtf8(isolate, GetProperty(ctx, rawMsg, "sendMemberName"));
    rec.groupName  = ToUtf8(isolate, GetProperty(ctx, rawMsg, "peerName"));

    if (!rec.senderUid.empty() && rec.senderUin > 0) {
        NtStore::instance().recordUidUin(rec.senderUid, rec.senderUin);
    } else if (rec.senderUin == 0 && !rec.senderUid.empty()) {
        rec.senderUin = ResolveUinFromKernelSync(isolate, ctx, rec.senderUid);
    }

    if (const auto prof = QueryCachedBaseProfileSync(isolate, ctx, rec.senderUid)) {
        rec.senderSex = prof->sex;
        rec.senderAge = prof->age;
        if (rec.senderName.empty() && !prof->nickname.empty()) {
            rec.senderName = prof->nickname;
        }
    }

    if (rec.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group)) {
        rec.subType = "group";
        if (rec.peerUin > 0) {
            rec.groupId = rec.peerUin;
        } else {
            (void) std::from_chars(rec.peerUid.data(), rec.peerUid.data() + rec.peerUid.size(), rec.groupId);
        }
        std::optional<CloverNT::Nt::GroupInfo> grp;
        if (rec.groupId > 0) {
            grp = NtStore::instance().getGroup(rec.groupId);
            if (rec.groupName.empty() && grp) {
                rec.groupName = grp->groupName;
            }
        }
        const auto roleNum = ToInt32(ctx, GetProperty(ctx, rawMsg, "roleType"), 0);
        rec.senderRole     = roleNum == 4 ? "owner" : roleNum == 3 ? "admin" : "member";
        if (rec.groupId > 0) {
            std::optional<CloverNT::Nt::GroupMemberInfo> snap;
            if (!rec.senderUid.empty()) {
                snap = NtStore::instance().getGroupMemberSnapshot(rec.groupId, rec.senderUid);
            }
            if (!snap && rec.senderUin > 0) {
                snap = NtStore::instance().getGroupMemberSnapshotByUin(rec.groupId, rec.senderUin);
            }
            if (snap) {
                rec.senderTitle = snap->specialTitle;
                rec.senderLevel = snap->level;
                if (!snap->role.empty()) {
                    rec.senderRole = snap->role;
                }
            }
            if (grp) {
                const bool isGroupOwner = (!grp->ownerUid.empty() && grp->ownerUid == rec.senderUid) ||
                                          (grp->ownerUin > 0 && grp->ownerUin == rec.senderUin);
                if (isGroupOwner) {
                    rec.senderRole = "owner";
                } else if (!snap && roleNum != 4 && roleNum != 3) {
                    const auto self   = NtStore::instance().getSelfAccount();
                    const bool isSelf = (!self.uid.empty() && self.uid == rec.senderUid) ||
                                        (self.uin > 0 && self.uin == rec.senderUin);
                    if (isSelf) {
                        if (grp->isOwner) {
                            rec.senderRole = "owner";
                        } else if (grp->isAdmin) {
                            rec.senderRole = "admin";
                        }
                    }
                }
            }
        }
    } else if (rec.chatType >= 99 && rec.chatType <= 119) {
        rec.subType = "temp";
        if (rec.peerUin == 0) {
            rec.peerUin = ResolveUinFromKernelSync(isolate, ctx, rec.peerUid);
        }
    } else if (rec.chatType == 4) {
        rec.subType = "guild";
    } else {
        const auto self = NtStore::instance().getSelfAccount();
        rec.subType     = (rec.chatType == 8 || (self.uin > 0 && rec.senderUin == self.uin)) ? "self" : "friend";
        if (rec.peerUin == 0) {
            rec.peerUin = ResolveUinFromKernelSync(isolate, ctx, rec.peerUid);
        } else if (!rec.peerUid.empty()) {
            NtStore::instance().recordUidUin(rec.peerUid, rec.peerUin);
        }
    }

    NtStore::instance().cacheMessage(CachedMessageMeta{
            .chatType  = rec.chatType,
            .peerUid   = rec.peerUid,
            .groupId   = rec.groupId,
            .msgId     = rec.msgId,
            .msgSeq    = rec.msgSeq,
            .msgRandom = rec.msgRandom,
            .senderUin = rec.senderUin,
            .senderUid = rec.senderUid,
            .timestamp = rec.timestamp,
    });

    if (seedEmojiLikes && !rec.msgId.empty()) {
        if (const auto likesVal = GetProperty(ctx, rawMsg, "emojiLikesList");
            !likesVal.IsEmpty() && likesVal->IsArray()) {
            const auto                                                       likesArr = likesVal.As<v8::Array>();
            std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> initialLikes;
            initialLikes.reserve(likesArr->Length());
            for (std::uint32_t li = 0; li < likesArr->Length(); ++li) {
                v8::Local<v8::Value> lv;
                if (!likesArr->Get(ctx, li).ToLocal(&lv) || !lv->IsObject())
                    continue;
                const auto lo      = lv.As<v8::Object>();
                const auto emojiId = ToUtf8(isolate, GetProperty(ctx, lo, "emojiId"));
                if (!emojiId.empty()) {
                    initialLikes.emplace_back(emojiId,
                                              ToInt32(ctx, GetProperty(ctx, lo, "emojiType"), 1),
                                              ToInt64(ctx, GetProperty(ctx, lo, "likesCnt"), 0));
                }
            }
            NtStore::instance().seedMessageEmojiLikes(rec.msgId, initialLikes);
        }
    }

    rec.vasInfo = extractMessageVasInfoV8(isolate, ctx, rawMsg);

    const auto elemsVal = GetProperty(ctx, rawMsg, "elements");
    if (elemsVal.IsEmpty() || !elemsVal->IsArray()) {
        return rec;
    }
    const auto elems = elemsVal.As<v8::Array>();
    const auto len   = elems->Length();
    for (std::uint32_t i = 0; i < len; ++i) {
        v8::Local<v8::Value> itemVal;
        if (!elems->Get(ctx, i).ToLocal(&itemVal) || !itemVal->IsObject()) {
            continue;
        }
        const auto el       = itemVal.As<v8::Object>();
        const int  elemType = ToInt32(ctx, GetProperty(ctx, el, "elementType"), 0);
        const auto elemId   = ToUtf8(isolate, GetProperty(ctx, el, "elementId"));

        switch (elemType) {
        case 1: { // textElement
            const auto tVal = GetProperty(ctx, el, "textElement");
            if (!tVal->IsObject())
                break;
            const auto tObj    = tVal.As<v8::Object>();
            const int  atType  = ToInt32(ctx, GetProperty(ctx, tObj, "atType"), 0);
            const auto content = ToUtf8(isolate, GetProperty(ctx, tObj, "content"));
            if (atType == 1) {
                rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::AtAllSeg{}));
                rec.rawText += "@全体成员";
            } else if (atType == 2) {
                const auto atNtUid = ToUtf8(isolate, GetProperty(ctx, tObj, "atNtUid"));
                auto       atUin   = ToInt64(ctx, GetProperty(ctx, tObj, "atUid"));
                if (atUin == 0 && !atNtUid.empty()) {
                    atUin = ResolveUinFromKernelSync(isolate, ctx, atNtUid);
                }
                rec.segments.push_back(
                        CloverNT::Nt::ToSegment(CloverNT::Nt::AtSeg{.uin = atUin, .uid = atNtUid, .name = content}));
                rec.rawText += content.empty() ? std::format("@{}", atUin) : content;
            } else {
                rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::TextSeg{.text = content}));
                rec.rawText += content;
            }
            break;
        }
        case 2: { // picElement
            const auto pVal = GetProperty(ctx, el, "picElement");
            if (!pVal->IsObject())
                break;
            const auto pObj     = pVal.As<v8::Object>();
            const auto md5      = ToUtf8(isolate, GetProperty(ctx, pObj, "md5HexStr"));
            const auto fileUuid = ToUtf8(isolate, GetProperty(ctx, pObj, "fileUuid"));
            const auto fileName = ToUtf8(isolate, GetProperty(ctx, pObj, "fileName"));
            const auto srcPath  = ToUtf8(isolate, GetProperty(ctx, pObj, "sourcePath"));
            const auto origUrl  = ToUtf8(isolate, GetProperty(ctx, pObj, "originImageUrl"));
            const auto summary  = ToUtf8(isolate, GetProperty(ctx, pObj, "summary"));
            const auto width    = ToInt32(ctx, GetProperty(ctx, pObj, "picWidth"));
            const auto height   = ToInt32(ctx, GetProperty(ctx, pObj, "picHeight"));
            const auto size     = ToInt64(ctx, GetProperty(ctx, pObj, "fileSize"));
            const auto subType  = ToInt32(ctx, GetProperty(ctx, pObj, "picSubType"));
            NtStore::instance().recordMediaElement(StoredMediaElement{
                    .chatType       = rec.chatType,
                    .peerUid        = rec.peerUid,
                    .msgId          = rec.msgId,
                    .elementId      = elemId,
                    .elementType    = 2,
                    .subElementType = subType,
                    .fileUuid       = fileUuid,
                    .fileName       = fileName,
                    .sourcePath     = srcPath,
                    .originUrl      = origUrl,
                    .md5            = md5,
                    .fileSize       = size,
                    .width          = width,
                    .height         = height,
            });
            const auto url       = resolveAuthenticMediaUrl(origUrl, srcPath);
            const auto fileToken = !fileName.empty()   ? fileName
                                   : !fileUuid.empty() ? fileUuid
                                                       : (!md5.empty() ? md5 + ".jpg" : srcPath);
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ImageSeg{
                    .file     = fileToken,
                    .url      = url,
                    .path     = srcPath,
                    .md5      = md5,
                    .fileUuid = fileUuid,
                    .width    = width,
                    .height   = height,
                    .size     = size,
                    .subType  = subType,
                    .summary  = summary,
            }));
            rec.rawText += summary.empty() ? "[图片]" : summary;
            break;
        }
        case 3: { // fileElement
            const auto fVal = GetProperty(ctx, el, "fileElement");
            if (!fVal->IsObject())
                break;
            const auto fObj        = fVal.As<v8::Object>();
            const auto fileName    = ToUtf8(isolate, GetProperty(ctx, fObj, "fileName"));
            const auto filePath    = ToUtf8(isolate, GetProperty(ctx, fObj, "filePath"));
            const auto fileUuid    = ToUtf8(isolate, GetProperty(ctx, fObj, "fileUuid"));
            const auto md5         = ToUtf8(isolate, GetProperty(ctx, fObj, "fileMd5"));
            const auto sha1        = ToUtf8(isolate, GetProperty(ctx, fObj, "fileSha"));
            const auto size        = ToInt64(ctx, GetProperty(ctx, fObj, "fileSize"));
            const auto bizId       = ToInt32(ctx, GetProperty(ctx, fObj, "fileBizId"), 102);
            const auto fileModelId = ToUtf8(isolate, GetProperty(ctx, fObj, "fileSubId"));
            NtStore::instance().recordMediaElement(StoredMediaElement{
                    .chatType       = rec.chatType,
                    .peerUid        = rec.peerUid,
                    .msgId          = rec.msgId,
                    .elementId      = elemId,
                    .elementType    = 3,
                    .subElementType = bizId,
                    .fileUuid       = fileUuid,
                    .fileModelId    = fileModelId.empty() ? "0" : fileModelId,
                    .fileName       = fileName,
                    .sourcePath     = filePath,
                    .md5            = md5,
                    .extraKey       = sha1,
                    .fileSize       = size,
            });
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::FileSeg{
                    .file   = !filePath.empty() ? filePath : fileUuid,
                    .name   = fileName,
                    .url    = resolveAuthenticMediaUrl({}, filePath),
                    .path   = filePath,
                    .fileId = fileUuid,
                    .md5    = md5,
                    .size   = size,
            }));
            rec.rawText += std::format("[文件:{}]", fileName);
            break;
        }
        case 4: { // pttElement
            const auto pttVal = GetProperty(ctx, el, "pttElement");
            if (!pttVal->IsObject())
                break;
            const auto pttObj   = pttVal.As<v8::Object>();
            const auto fileName = ToUtf8(isolate, GetProperty(ctx, pttObj, "fileName"));
            const auto filePath = ToUtf8(isolate, GetProperty(ctx, pttObj, "filePath"));
            const auto fileUuid = ToUtf8(isolate, GetProperty(ctx, pttObj, "fileUuid"));
            const auto md5      = ToUtf8(isolate, GetProperty(ctx, pttObj, "md5HexStr"));
            const auto duration = ToInt32(ctx, GetProperty(ctx, pttObj, "duration"));
            const auto size     = ToInt64(ctx, GetProperty(ctx, pttObj, "fileSize"));
            const auto voiceChg = ToInt32(ctx, GetProperty(ctx, pttObj, "voiceChangeType"));
            NtStore::instance().recordMediaElement(StoredMediaElement{
                    .chatType    = rec.chatType,
                    .peerUid     = rec.peerUid,
                    .msgId       = rec.msgId,
                    .elementId   = elemId,
                    .elementType = 4,
                    .fileUuid    = fileUuid,
                    .fileName    = fileName,
                    .sourcePath  = filePath,
                    .md5         = md5,
                    .fileSize    = size,
                    .duration    = duration,
            });
            const auto recToken = !fileUuid.empty() ? fileUuid : (!fileName.empty() ? fileName : filePath);
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::VoiceSeg{
                    .file     = recToken,
                    .url      = resolveAuthenticMediaUrl({}, filePath),
                    .path     = filePath,
                    .md5      = md5,
                    .fileUuid = fileUuid,
                    .duration = duration,
                    .size     = size,
                    .magic    = (voiceChg != 0),
            }));
            rec.rawText += "[语音]";
            break;
        }
        case 5: { // videoElement
            const auto vVal = GetProperty(ctx, el, "videoElement");
            if (!vVal->IsObject())
                break;
            const auto vObj     = vVal.As<v8::Object>();
            const auto fileName = ToUtf8(isolate, GetProperty(ctx, vObj, "fileName"));
            const auto filePath = ToUtf8(isolate, GetProperty(ctx, vObj, "filePath"));
            const auto fileUuid = ToUtf8(isolate, GetProperty(ctx, vObj, "fileUuid"));
            const auto md5      = ToUtf8(isolate, GetProperty(ctx, vObj, "videoMd5"));
            const auto duration = ToInt32(ctx, GetProperty(ctx, vObj, "fileTime"));
            const auto width    = ToInt32(ctx, GetProperty(ctx, vObj, "thumbWidth"));
            const auto height   = ToInt32(ctx, GetProperty(ctx, vObj, "thumbHeight"));
            const auto size     = ToInt64(ctx, GetProperty(ctx, vObj, "fileSize"));
            NtStore::instance().recordMediaElement(StoredMediaElement{
                    .chatType    = rec.chatType,
                    .peerUid     = rec.peerUid,
                    .msgId       = rec.msgId,
                    .elementId   = elemId,
                    .elementType = 5,
                    .fileUuid    = fileUuid,
                    .fileName    = fileName,
                    .sourcePath  = filePath,
                    .md5         = md5,
                    .fileSize    = size,
                    .width       = width,
                    .height      = height,
                    .duration    = duration,
            });
            std::string thumbPathStr;
            if (const auto tpVal = GetProperty(ctx, vObj, "thumbPath"); !tpVal.IsEmpty()) {
                if (tpVal->IsMap()) {
                    const auto pairs = tpVal.As<v8::Map>()->AsArray();
                    for (std::uint32_t ti = 1; ti < pairs->Length(); ti += 2) {
                        v8::Local<v8::Value> pv;
                        if (pairs->Get(ctx, ti).ToLocal(&pv) && pv->IsString()) {
                            if (auto s = ToUtf8(isolate, pv); !s.empty()) {
                                thumbPathStr = std::move(s);
                                break;
                            }
                        }
                    }
                } else if (tpVal->IsObject()) {
                    if (const auto p0 = GetProperty(ctx, tpVal.As<v8::Object>(), "0");
                        !p0.IsEmpty() && p0->IsString()) {
                        thumbPathStr = ToUtf8(isolate, p0);
                    }
                }
            }
            const auto vidToken = !fileUuid.empty() ? fileUuid : (!fileName.empty() ? fileName : filePath);
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::VideoSeg{
                    .file     = vidToken,
                    .thumb    = std::move(thumbPathStr),
                    .url      = resolveAuthenticMediaUrl({}, filePath),
                    .path     = filePath,
                    .md5      = md5,
                    .fileUuid = fileUuid,
                    .duration = duration,
                    .width    = width,
                    .height   = height,
                    .size     = size,
            }));
            rec.rawText += "[视频]";
            break;
        }
        case 6: { // faceElement (normal / super / poke / dice / rps)
            const auto fVal = GetProperty(ctx, el, "faceElement");
            if (!fVal->IsObject())
                break;
            const auto fObj      = fVal.As<v8::Object>();
            const auto faceIndex = ToInt32(ctx, GetProperty(ctx, fObj, "faceIndex"));
            const auto faceType  = ToInt32(ctx, GetProperty(ctx, fObj, "faceType"), 1);
            const auto resultStr = ToUtf8(isolate, GetProperty(ctx, fObj, "resultId"));
            int        resultVal = 0;
            if (!resultStr.empty()) {
                try {
                    resultVal = std::stoi(resultStr);
                } catch (...) {}
            }
            if (faceIndex == 358) {
                rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::DiceSeg{.value = resultVal}));
                rec.rawText += "[骰子]";
            } else if (faceIndex == 359) {
                rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::RpsSeg{.value = resultVal}));
                rec.rawText += "[猜拳]";
            } else if (faceType == 5) {
                const auto pokeType = ToInt32(ctx, GetProperty(ctx, fObj, "pokeType"), 1);
                const auto pokeId   = ToInt32(ctx, GetProperty(ctx, fObj, "vaspokeId"));
                const auto strength = ToInt32(ctx, GetProperty(ctx, fObj, "pokeStrength"));
                const auto pokeName = ToUtf8(isolate, GetProperty(ctx, fObj, "vaspokeName"));
                rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::PokeSeg{
                        .pokeType = pokeType, .pokeId = pokeId, .strength = strength, .name = pokeName}));
                rec.rawText += "[窗口抖动]";
            } else {
                const auto faceText = ToUtf8(isolate, GetProperty(ctx, fObj, "faceText"));
                rec.segments.push_back(CloverNT::Nt::ToSegment(
                        CloverNT::Nt::FaceSeg{.id = faceIndex, .name = faceText, .isLarge = (faceType == 3)}));
                rec.rawText += faceText.empty() ? std::format("[表情:{}]", faceIndex) : faceText;
            }
            break;
        }
        case 7: { // replyElement
            const auto rVal = GetProperty(ctx, el, "replyElement");
            if (!rVal->IsObject())
                break;
            const auto rObj    = rVal.As<v8::Object>();
            auto       replyId = ToUtf8(isolate, GetProperty(ctx, rObj, "replayMsgId"));
            if (replyId == "0") {
                replyId.clear();
            }
            const auto replySeq  = ToInt64(ctx, GetProperty(ctx, rObj, "replayMsgSeq"));
            const auto senderUid = ToUtf8(isolate, GetProperty(ctx, rObj, "senderUidStr"));
            const auto senderUin = ToInt64(ctx, GetProperty(ctx, rObj, "senderUid"));
            if (replyId.empty() && replySeq > 0) {
                if (const auto s = NtStore::instance().lookupMessageBySeq(rec.chatType, rec.peerUid, replySeq)) {
                    replyId = s->msgId;
                }
            }
            const auto resolvedSenderUin =
                    senderUin > 0 ? senderUin : ResolveUinFromKernelSync(isolate, ctx, senderUid);
            std::string senderName;
            if (rec.groupId > 0 && !senderUid.empty()) {
                if (const auto snap = NtStore::instance().getGroupMemberSnapshot(rec.groupId, senderUid)) {
                    senderName = !snap->card.empty() ? snap->card : snap->nickname;
                }
            }
            if (senderName.empty() && !senderUid.empty()) {
                if (const auto base = QueryCachedBaseProfileSync(isolate, ctx, senderUid)) {
                    senderName = base->nickname;
                }
            }
            if (senderName.empty()) {
                senderName = ToUtf8(isolate, GetProperty(ctx, rObj, "anonymousNickName"));
            }
            auto quoteText = ToUtf8(isolate, GetProperty(ctx, rObj, "sourceMsgText"));
            if (quoteText.empty()) {
                if (const auto srcElems = GetProperty(ctx, rObj, "sourceMsgTextElems");
                    !srcElems.IsEmpty() && srcElems->IsArray()) {
                    const auto sArr = srcElems.As<v8::Array>();
                    for (std::uint32_t si = 0; si < sArr->Length(); ++si) {
                        v8::Local<v8::Value> sv;
                        if (!sArr->Get(ctx, si).ToLocal(&sv) || !sv->IsObject())
                            continue;
                        const auto sObj = sv.As<v8::Object>();
                        if (auto txt = ToUtf8(isolate, GetProperty(ctx, sObj, "textElemContent")); !txt.empty()) {
                            quoteText += txt;
                        } else if (const auto fe = GetProperty(ctx, sObj, "faceElem");
                                   !fe.IsEmpty() && fe->IsObject()) {
                            quoteText += ToUtf8(isolate, GetProperty(ctx, fe.As<v8::Object>(), "faceText"));
                        }
                    }
                }
            }
            rec.quote = CloverNT::Nt::QuotedMessage{
                    .msgId      = replyId,
                    .msgSeq     = replySeq,
                    .senderUin  = resolvedSenderUin,
                    .senderUid  = senderUid,
                    .senderName = std::move(senderName),
                    .timestamp  = ToInt64(ctx, GetProperty(ctx, rObj, "replyMsgTime")),
                    .rawText    = std::move(quoteText),
            };
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ReplySeg{
                    .msgId     = replyId,
                    .msgSeq    = replySeq,
                    .senderUin = rec.quote->senderUin,
                    .senderUid = senderUid,
            }));
            break;
        }
        case 10: { // arkElement
            const auto aVal = GetProperty(ctx, el, "arkElement");
            if (!aVal->IsObject())
                break;
            const auto bytesData = ToUtf8(isolate, GetProperty(ctx, aVal.As<v8::Object>(), "bytesData"));
            const auto parsed    = nlohmann::json::parse(bytesData, nullptr, false);
            if (parsed.is_object()) {
                const auto app = parsed.value("app", "");
                if (app == "com.tencent.multimsg" && parsed.contains("meta") && parsed["meta"].contains("detail")) {
                    const auto& detail = parsed["meta"]["detail"];
                    const auto  resId  = detail.value("resid", "");
                    if (!resId.empty()) {
                        NtStore::instance().recordForwardResId(resId,
                                                               StoredForwardRef{
                                                                       .chatType    = rec.chatType,
                                                                       .peerUid     = rec.peerUid,
                                                                       .rootMsgId   = rec.msgId,
                                                                       .parentMsgId = rec.msgId,
                                                                       .senderUid   = rec.senderUid,
                                                               });
                    }
                    rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ForwardSeg{
                            .resId   = resId,
                            .prompt  = parsed.value("prompt", "[聊天记录]"),
                            .summary = detail.value("summary", ""),
                            .source  = detail.value("source", ""),
                            .arkJson = bytesData,
                    }));
                    rec.rawText += "[合并转发]";
                    break;
                }
                if (app == "com.tencent.map" && parsed.contains("meta") && parsed["meta"].contains("Location.Search")) {
                    const auto& loc = parsed["meta"]["Location.Search"];
                    double      lat = 0.0, lon = 0.0;
                    try {
                        lat = std::stod(loc.value("lat", "0"));
                    } catch (...) {}
                    try {
                        lon = std::stod(loc.value("lng", "0"));
                    } catch (...) {}
                    rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::LocationSeg{
                            .lat     = lat,
                            .lon     = lon,
                            .title   = loc.value("name", ""),
                            .address = loc.value("address", ""),
                    }));
                    rec.rawText += "[位置]";
                    break;
                }
                if ((app == "com.tencent.structmsg" || app == "com.tencent.qzone.structmsg") &&
                    parsed.contains("meta") && parsed["meta"].contains("music")) {
                    const auto& m = parsed["meta"]["music"];
                    rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::MusicSeg{
                            .platform = "custom",
                            .id       = {},
                            .url      = m.value("jumpUrl", ""),
                            .audio    = m.value("musicUrl", ""),
                            .title    = m.value("title", ""),
                            .content  = m.value("desc", ""),
                            .image    = m.value("preview", ""),
                    }));
                    rec.rawText += "[音乐]";
                    break;
                }
                if ((app == "com.tencent.contact.lua" || app == "com.tencent.troopsharecard") &&
                    parsed.contains("meta") && parsed["meta"].contains("contact")) {
                    const auto&  c   = parsed["meta"]["contact"];
                    std::int64_t cid = 0;
                    try {
                        cid = std::stoll(c.value("contact", "0"));
                    } catch (...) {}
                    rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ContactSeg{
                            .contactType = (app == "com.tencent.troopsharecard") ? "group" : "qq",
                            .id          = cid,
                            .title       = c.value("nickname", ""),
                    }));
                    rec.rawText += "[推荐名片]";
                    break;
                }
            }
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::JsonSeg{.data = bytesData}));
            rec.rawText += "[卡片消息]";
            break;
        }
        case 11: { // marketFaceElement
            const auto mfVal = GetProperty(ctx, el, "marketFaceElement");
            if (!mfVal->IsObject())
                break;
            const auto mfObj   = mfVal.As<v8::Object>();
            const auto emojiId = ToUtf8(isolate, GetProperty(ctx, mfObj, "emojiId"));
            const auto pkgId   = ToInt32(ctx, GetProperty(ctx, mfObj, "emojiPackageId"));
            const auto key     = ToUtf8(isolate, GetProperty(ctx, mfObj, "key"));
            const auto summary = ToUtf8(isolate, GetProperty(ctx, mfObj, "faceName"));
            NtStore::instance().recordMediaElement(StoredMediaElement{
                    .chatType       = rec.chatType,
                    .peerUid        = rec.peerUid,
                    .msgId          = rec.msgId,
                    .elementId      = elemId,
                    .elementType    = 11,
                    .subElementType = pkgId,
                    .fileUuid       = emojiId,
                    .fileName       = summary,
                    .extraKey       = key,
            });
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::MarketFaceSeg{
                    .emojiId        = emojiId,
                    .emojiPackageId = pkgId,
                    .key            = key,
                    .summary        = summary,
            }));
            rec.rawText += "[商城表情]";
            break;
        }
        case 13: { // structLongMsgElement (kElemTypeStructLongMsg = 13)
            const auto slVal = GetProperty(ctx, el, "structLongMsgElement");
            if (!slVal->IsObject())
                break;
            const auto slObj = slVal.As<v8::Object>();
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::XmlSeg{
                    .data = ToUtf8(isolate, GetProperty(ctx, slObj, "xmlContent")), .serviceId = 60}));
            rec.rawText += "[XML消息]";
            break;
        }
        case 14: { // markdownElement
            const auto mdVal = GetProperty(ctx, el, "markdownElement");
            if (!mdVal->IsObject())
                break;
            const auto content = ToUtf8(isolate, GetProperty(ctx, mdVal.As<v8::Object>(), "content"));
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::MarkdownSeg{.content = content}));
            rec.rawText += content;
            break;
        }
        case 16: { // multiForwardMsgElement
            const auto fwVal = GetProperty(ctx, el, "multiForwardMsgElement");
            if (!fwVal->IsObject())
                break;
            const auto fwObj = fwVal.As<v8::Object>();
            const auto resId = ToUtf8(isolate, GetProperty(ctx, fwObj, "resId"));
            if (!resId.empty()) {
                NtStore::instance().recordForwardResId(resId,
                                                       StoredForwardRef{
                                                               .chatType    = rec.chatType,
                                                               .peerUid     = rec.peerUid,
                                                               .rootMsgId   = rec.msgId,
                                                               .parentMsgId = rec.msgId,
                                                               .senderUid   = rec.senderUid,
                                                       });
            }
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ForwardSeg{
                    .resId  = resId,
                    .prompt = ToUtf8(isolate, GetProperty(ctx, fwObj, "xmlContent")),
            }));
            rec.rawText += "[合并转发]";
            break;
        }
        case 40: { // structMsgElement (kElemTypeStructMsg = 40)
            const auto smVal = GetProperty(ctx, el, "structMsgElement");
            if (!smVal->IsObject())
                break;
            const auto smObj = smVal.As<v8::Object>();
            rec.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::XmlSeg{
                    .data = ToUtf8(isolate, GetProperty(ctx, smObj, "xmlContent")), .serviceId = 60}));
            rec.rawText += "[XML消息]";
            break;
        }
        default:
            break;
        }
    }
    return rec;
}

auto ToMessageEvent(const CloverNT::Nt::MessageRecord& rec) -> Event::MessageEvent {
    const auto self = NtStore::instance().getSelfAccount();
    return Event::MessageEvent{
            .msgId       = rec.msgId,
            .msgSeq      = rec.msgSeq,
            .msgRandom   = rec.msgRandom,
            .timestamp   = rec.timestamp,
            .chatType    = rec.chatType,
            .subType     = rec.subType,
            .peerUid     = rec.peerUid,
            .peerUin     = rec.peerUin,
            .groupId     = rec.groupId,
            .groupName   = rec.groupName,
            .senderUin   = rec.senderUin,
            .senderUid   = rec.senderUid,
            .senderName  = rec.senderName,
            .senderCard  = rec.senderCard,
            .senderRole  = rec.senderRole,
            .senderTitle = rec.senderTitle,
            .senderSex   = rec.senderSex,
            .senderAge   = rec.senderAge,
            .senderLevel = rec.senderLevel,
            .senderArea  = rec.senderArea,
            .rawText     = rec.rawText,
            .segments    = rec.segments,
            .quote       = rec.quote,
            .vasInfo     = rec.vasInfo,
            .selfUin     = self.uin,
            .selfUid     = self.uid,
    };
}

auto CompileOutboundPackets(v8::Isolate*                                        isolate,
                            v8::Local<v8::Context>                              ctx,
                            const CloverNT::Nt::Peer&                           peer,
                            const std::span<const CloverNT::Nt::MessageSegment> segments,
                            PreparedOutboundMedia* const prepared) -> Expected<std::vector<v8::Local<v8::Array>>> {
    std::vector<v8::Local<v8::Array>>    packets;
    std::vector<v8::Local<v8::Object>>   currentRichText;
    std::optional<v8::Local<v8::Object>> pendingReply;

    auto flushRichText = [&]() {
        if (!currentRichText.empty()) {
            if (pendingReply) {
                currentRichText.insert(currentRichText.begin(), *pendingReply);
                pendingReply.reset();
            }
            const auto arr = v8::Array::New(isolate, static_cast<int>(currentRichText.size()));
            for (std::uint32_t i = 0; i < currentRichText.size(); ++i) {
                (void) arr->Set(ctx, i, currentRichText[i]);
            }
            packets.push_back(arr);
            currentRichText.clear();
        }
    };

    auto pushStandalone = [&](v8::Local<v8::Object> elem) {
        flushRichText();
        const auto arr = v8::Array::New(isolate, 1);
        (void) arr->Set(ctx, 0, elem);
        packets.push_back(arr);
    };

    auto ensureOutboundMediaPath = [&](ResolvedResource&      res,
                                       const std::string_view fileName,
                                       const int              elementType,
                                       const int              subType) -> Expected<std::filesystem::path> {
        auto ntDest = getNtRichMediaCachePath(isolate, ctx, res.md5Hex, fileName, elementType, subType);
        if (!ntDest.empty()) {
            if (!copyFileViaWrapperOrFs(isolate, ctx, res.localPath, ntDest)) {
                return Unexpected(MakeError(ErrorCategory::Filesystem,
                                            CommonErrorCode::OperationFailed,
                                            "failed copying media into NT cache directory"));
            }
            return ntDest;
        }
        return StageTempFileForSend(res);
    };

    for (std::size_t segIdx = 0; segIdx < segments.size(); ++segIdx) {
        const auto&               seg = segments[segIdx];
        PreparedMediaEntry* const pre =
                (prepared != nullptr && segIdx < prepared->entries.size() && prepared->entries[segIdx].has_value())
                        ? &*prepared->entries[segIdx]
                        : nullptr;
        Expected<void> stepRes = seg.visit([&]<class SegT>(const SegT& s) -> Expected<void> {
            if constexpr (std::same_as<SegT, CloverNT::Nt::TextSeg>) {
                const auto tObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, tObj, "content", s.text);
                SetPropertyInt(ctx, tObj, "atType", 0);
                SetPropertyStr(ctx, tObj, "atUid", "");
                SetPropertyStr(ctx, tObj, "atTinyId", "");
                SetPropertyStr(ctx, tObj, "atNtUid", "");
                currentRichText.push_back(makeBaseElem(isolate, ctx, 1, "textElement", tObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::AtAllSeg>) {
                const auto tObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, tObj, "content", "@全体成员");
                SetPropertyInt(ctx, tObj, "atType", 1);
                SetPropertyStr(ctx, tObj, "atUid", "0");
                SetPropertyStr(ctx, tObj, "atTinyId", "");
                SetPropertyStr(ctx, tObj, "atNtUid", "all");
                currentRichText.push_back(makeBaseElem(isolate, ctx, 1, "textElement", tObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::AtSeg>) {
                std::string uid = s.uid;
                if (uid.empty() && s.uin > 0) {
                    uid = ResolveUidFromKernelSync(isolate, ctx, s.uin);
                }
                std::string display = !s.name.empty() ? s.name : (s.uin > 0 ? std::to_string(s.uin) : uid);
                if (!display.starts_with('@')) {
                    display.insert(0, 1, '@');
                }
                const auto tObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, tObj, "content", display);
                SetPropertyInt(ctx, tObj, "atType", 2);
                SetPropertyStr(ctx, tObj, "atUid", s.uin > 0 ? std::to_string(s.uin) : "");
                SetPropertyStr(ctx, tObj, "atTinyId", "");
                SetPropertyStr(ctx, tObj, "atNtUid", uid);
                currentRichText.push_back(makeBaseElem(isolate, ctx, 1, "textElement", tObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::FaceSeg>) {
                const auto fObj = v8::Object::New(isolate);
                SetPropertyInt(ctx, fObj, "faceIndex", s.id);
                SetPropertyStr(ctx, fObj, "faceText", s.name);
                SetPropertyInt(ctx, fObj, "faceType", s.isLarge ? 3 : (s.id > 247 ? 2 : 1));
                SetPropertyInt(ctx, fObj, "imageType", 1);
                currentRichText.push_back(makeBaseElem(isolate, ctx, 6, "faceElement", fObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::MarketFaceSeg>) {
                const auto mfObj = v8::Object::New(isolate);
                SetPropertyInt(ctx, mfObj, "itemType", 6);
                SetPropertyInt(ctx, mfObj, "faceInfo", 1);
                SetPropertyInt(ctx, mfObj, "emojiPackageId", s.emojiPackageId);
                SetPropertyInt(ctx, mfObj, "subType", 3);
                SetPropertyStr(ctx, mfObj, "faceName", s.summary.empty() ? "[商城表情]" : s.summary);
                SetPropertyStr(ctx, mfObj, "emojiId", s.emojiId);
                SetPropertyStr(ctx, mfObj, "key", s.key);
                SetPropertyInt(ctx, mfObj, "imageWidth", s.width > 0 ? s.width : 200);
                SetPropertyInt(ctx, mfObj, "imageHeight", s.height > 0 ? s.height : 200);
                SetPropertyInt(ctx, mfObj, "mediaType", 0);
                pushStandalone(makeBaseElem(isolate, ctx, 11, "marketFaceElement", mfObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ReplySeg>) {
                std::string                      replyMsgId   = s.msgId;
                std::int64_t                     replyMsgSeq  = s.msgSeq;
                std::string                      senderUid    = s.senderUid;
                std::int64_t                     senderUin    = s.senderUin;
                std::int64_t                     replyMsgTime = 0;
                std::optional<CachedMessageMeta> stored;
                if (!replyMsgId.empty()) {
                    stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, replyMsgId);
                }
                if (!stored && replyMsgSeq > 0) {
                    stored = NtStore::instance().lookupMessageBySeq(peer.chatType, peer.peerUid, replyMsgSeq);
                }
                if (stored) {
                    if (replyMsgId.empty()) {
                        replyMsgId = stored->msgId;
                    }
                    if (replyMsgSeq <= 0) {
                        replyMsgSeq = stored->msgSeq;
                    }
                    if (senderUid.empty()) {
                        senderUid = stored->senderUid;
                    }
                    if (senderUin <= 0) {
                        senderUin = stored->senderUin;
                    }
                    replyMsgTime = stored->timestamp;
                }
                if (senderUid.empty() && senderUin > 0) {
                    senderUid = ResolveUidFromKernelSync(isolate, ctx, senderUin);
                } else if (senderUin <= 0 && !senderUid.empty()) {
                    senderUin = ResolveUinFromKernelSync(isolate, ctx, senderUid);
                }
                const auto rObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, rObj, "replayMsgId", replyMsgId);
                SetPropertyStr(ctx, rObj, "replayMsgSeq", std::to_string(replyMsgSeq));
                SetPropertyStr(ctx, rObj, "replyMsgClientSeq", "");
                SetPropertyStr(ctx, rObj, "replyMsgTime", replyMsgTime > 0 ? std::to_string(replyMsgTime) : "0");
                SetPropertyInt(ctx, rObj, "replyMsgRevokeType", 0);
                SetPropertyStr(ctx, rObj, "sourceMsgIdInRecords", replyMsgId);
                SetPropertyStr(ctx, rObj, "sourceMsgText", s.text);
                SetProperty(ctx, rObj, "sourceMsgTextElems", v8::Array::New(isolate, 0));
                SetPropertyBool(ctx, rObj, "sourceMsgIsIncPic", false);
                SetPropertyBool(ctx, rObj, "sourceMsgExpired", false);
                SetPropertyStr(ctx, rObj, "senderUid", senderUin > 0 ? std::to_string(senderUin) : "");
                SetPropertyStr(ctx, rObj, "senderUidStr", senderUid);
                pendingReply = makeBaseElem(isolate, ctx, 7, "replyElement", rObj);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ImageSeg>) {
                std::optional<ResolvedResource> inlineRes;
                ResolvedResource*               resPtr = nullptr;
                ImageInspection                 imgMeta{};
                if (pre != nullptr) {
                    resPtr  = &pre->resource;
                    imgMeta = pre->imageMeta;
                } else {
                    const auto& input = !s.file.empty() ? s.file : (!s.path.empty() ? s.path : s.url);
                    auto        res   = ResolveMediaResource(input, "jpg");
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    imgMeta = InspectImageFile(res->localPath);
                    inlineRes.emplace(std::move(*res));
                    resPtr = &*inlineRes;
                }
                const auto fileName = std::format("{}.{}", resPtr->md5Hex, imgMeta.extension);
                auto       ntDest   = ensureOutboundMediaPath(*resPtr, fileName, 2, s.subType);
                if (!ntDest) {
                    return Unexpected(std::move(ntDest).error());
                }
                const auto pObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, pObj, "md5HexStr", resPtr->md5Hex);
                SetPropertyStr(ctx, pObj, "fileSize", std::to_string(resPtr->fileSize));
                SetPropertyInt(ctx, pObj, "picWidth", imgMeta.width > 0 ? imgMeta.width : 100);
                SetPropertyInt(ctx, pObj, "picHeight", imgMeta.height > 0 ? imgMeta.height : 100);
                SetPropertyStr(ctx, pObj, "fileName", fileName);
                SetPropertyStr(ctx, pObj, "sourcePath", PathToUtf8(*ntDest));
                SetPropertyBool(ctx, pObj, "original", true);
                SetPropertyInt(ctx, pObj, "picType", imgMeta.ntPicType);
                SetPropertyInt(ctx, pObj, "picSubType", s.subType);
                SetPropertyStr(ctx, pObj, "fileUuid", "");
                SetPropertyStr(ctx, pObj, "fileSubId", "");
                SetPropertyInt(ctx, pObj, "thumbFileSize", 0);
                SetPropertyStr(ctx, pObj, "summary", s.summary);
                currentRichText.push_back(makeBaseElem(isolate, ctx, 2, "picElement", pObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::VoiceSeg>) {
                std::optional<ResolvedResource> inlineRes;
                ResolvedResource*               resPtr = nullptr;
                AudioInspection                 audMeta{};
                if (pre != nullptr) {
                    resPtr  = &pre->resource;
                    audMeta = pre->audioMeta;
                } else {
                    const auto& input = !s.file.empty() ? s.file : (!s.path.empty() ? s.path : s.url);
                    auto        res   = ResolveMediaResource(input, "silk");
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    audMeta = InspectAudioFile(res->localPath);
                    inlineRes.emplace(std::move(*res));
                    resPtr = &*inlineRes;
                }
                const auto ext      = !audMeta.format.empty() ? audMeta.format : std::string{"amr"};
                const auto fileName = std::format("{}.{}", resPtr->md5Hex, ext);
                auto       ntDest   = ensureOutboundMediaPath(*resPtr, fileName, 4, 0);
                if (!ntDest) {
                    return Unexpected(std::move(ntDest).error());
                }
                const auto pttObj = v8::Object::New(isolate);
                const auto duration =
                        s.duration > 0 ? s.duration : (audMeta.durationSeconds > 0 ? audMeta.durationSeconds : 1);
                const int fmtType = audMeta.format == "amr" ? 0 : (audMeta.format == "mp3" ? 2 : 1);
                SetPropertyStr(ctx, pttObj, "fileName", fileName);
                SetPropertyStr(ctx, pttObj, "filePath", PathToUtf8(*ntDest));
                SetPropertyStr(ctx, pttObj, "md5HexStr", resPtr->md5Hex);
                SetPropertyStr(ctx, pttObj, "fileSize", std::to_string(resPtr->fileSize));
                SetPropertyInt(ctx, pttObj, "duration", duration);
                SetPropertyInt(ctx, pttObj, "formatType", fmtType);
                SetPropertyInt(ctx, pttObj, "voiceType", 1);
                SetPropertyInt(ctx, pttObj, "voiceChangeType", s.magic ? 1 : 0);
                SetPropertyBool(ctx, pttObj, "canConvert2Text", true);
                SetPropertyStr(ctx, pttObj, "fileSubId", "");
                SetPropertyInt(ctx, pttObj, "playState", 1);
                SetPropertyInt(ctx, pttObj, "autoConvertText", 0);
                SetPropertyInt(ctx, pttObj, "storeID", 0);
                const auto otherBiz = v8::Object::New(isolate);
                SetPropertyInt(ctx, otherBiz, "aiVoiceType", 0);
                SetProperty(ctx, pttObj, "otherBusinessInfo", otherBiz);
                const auto wave = v8::Array::New(isolate, audMeta.waveAmplitudes.size());
                for (std::uint32_t w = 0; w < audMeta.waveAmplitudes.size(); ++w) {
                    (void) wave->Set(ctx, w, v8::Integer::New(isolate, audMeta.waveAmplitudes[w]));
                }
                SetProperty(ctx, pttObj, "waveAmplitudes", wave);
                pushStandalone(makeBaseElem(isolate, ctx, 4, "pttElement", pttObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::VideoSeg>) {
                std::optional<ResolvedResource> inlineRes;
                ResolvedResource*               resPtr = nullptr;
                VideoInspection                 vidMeta{};
                if (pre != nullptr) {
                    resPtr  = &pre->resource;
                    vidMeta = pre->videoMeta;
                } else {
                    const auto& input = !s.file.empty() ? s.file : (!s.path.empty() ? s.path : s.url);
                    auto        res   = ResolveMediaResource(input, "mp4");
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    vidMeta = InspectVideoFile(res->localPath);
                    inlineRes.emplace(std::move(*res));
                    resPtr = &*inlineRes;
                }
                const auto fileName = std::format("{}.mp4", resPtr->md5Hex);
                auto       ntDest   = ensureOutboundMediaPath(*resPtr, fileName, 5, 1);
                if (!ntDest) {
                    return Unexpected(std::move(ntDest).error());
                }
                const auto   vObj     = v8::Object::New(isolate);
                auto         thumbMap = v8::Map::New(isolate);
                std::int32_t thumbW   = s.width > 0 ? s.width : vidMeta.width;
                std::int32_t thumbH   = s.height > 0 ? s.height : vidMeta.height;
                std::string  thumbMd5;
                std::int64_t thumbSize = 0;
                if (!s.thumb.empty()) {
                    std::optional<ResolvedResource> inlineThumb;
                    ResolvedResource*               thumbResPtr = nullptr;
                    ImageInspection                 tImg{};
                    if (pre != nullptr) {
                        if (pre->thumbResource.has_value()) {
                            thumbResPtr = &*pre->thumbResource;
                            tImg        = pre->thumbImageMeta;
                        }
                    } else if (auto tRes = ResolveMediaResource(s.thumb, "jpg")) {
                        tImg = InspectImageFile(tRes->localPath);
                        inlineThumb.emplace(std::move(*tRes));
                        thumbResPtr = &*inlineThumb;
                    }
                    if (thumbResPtr != nullptr) {
                        const auto tName = std::format("{}_0.{}", resPtr->md5Hex, tImg.extension);
                        if (auto tDest = ensureOutboundMediaPath(*thumbResPtr, tName, 5, 2)) {
                            thumbMd5  = thumbResPtr->md5Hex;
                            thumbSize = thumbResPtr->fileSize;
                            if (tImg.width > 0) {
                                thumbW = tImg.width;
                            }
                            if (tImg.height > 0) {
                                thumbH = tImg.height;
                            }
                            (void) thumbMap->Set(ctx, v8::Integer::New(isolate, 0), V8Str(isolate, PathToUtf8(*tDest)))
                                    .ToLocal(&thumbMap);
                        }
                    }
                }
                SetPropertyStr(ctx, vObj, "filePath", PathToUtf8(*ntDest));
                SetPropertyStr(ctx, vObj, "fileName", fileName);
                SetPropertyStr(ctx, vObj, "videoMd5", resPtr->md5Hex);
                SetPropertyStr(ctx, vObj, "originVideoMd5", resPtr->md5Hex);
                SetPropertyStr(ctx, vObj, "thumbMd5", thumbMd5);
                SetPropertyInt(ctx, vObj, "thumbSize", thumbSize);
                SetPropertyInt(ctx,
                               vObj,
                               "fileTime",
                               s.duration > 0 ? s.duration
                                              : (vidMeta.durationSeconds > 0 ? vidMeta.durationSeconds : 1));
                SetPropertyInt(ctx, vObj, "thumbWidth", thumbW > 0 ? thumbW : 320);
                SetPropertyInt(ctx, vObj, "thumbHeight", thumbH > 0 ? thumbH : 240);
                SetPropertyStr(ctx, vObj, "fileSize", std::to_string(resPtr->fileSize));
                SetPropertyInt(ctx, vObj, "fileFormat", 2);
                SetPropertyStr(ctx, vObj, "fileUuid", "");
                SetPropertyStr(ctx, vObj, "fileSubId", "");
                SetPropertyInt(ctx, vObj, "busiType", 0);
                SetPropertyInt(ctx, vObj, "subBusiType", 0);
                SetPropertyInt(ctx, vObj, "storeID", 0);
                SetProperty(ctx, vObj, "thumbPath", thumbMap);
                pushStandalone(makeBaseElem(isolate, ctx, 5, "videoElement", vObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::FileSeg>) {
                std::optional<ResolvedResource> inlineRes;
                ResolvedResource*               resPtr = nullptr;
                std::filesystem::path           stagedPath;
                ImageInspection                 imgCheck{};
                if (pre != nullptr) {
                    resPtr     = &pre->resource;
                    stagedPath = pre->stagedPath;
                    imgCheck   = pre->imageMeta;
                } else {
                    const auto& input = !s.file.empty() ? s.file : (!s.path.empty() ? s.path : s.url);
                    auto        res   = ResolveMediaResource(input, "bin");
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    auto staged = StageTempFileForSend(*res);
                    if (!staged) {
                        return Unexpected(std::move(staged).error());
                    }
                    stagedPath = std::move(*staged);
                    imgCheck   = InspectImageFile(stagedPath);
                    inlineRes.emplace(std::move(*res));
                    resPtr = &*inlineRes;
                }
                const auto& fileName = !s.name.empty() ? s.name : resPtr->fileName;
                const auto  fObj     = v8::Object::New(isolate);
                SetPropertyStr(ctx, fObj, "fileMd5", resPtr->md5Hex);
                SetPropertyStr(ctx, fObj, "fileSha", resPtr->sha1Hex);
                SetPropertyStr(ctx, fObj, "fileSha3", "");
                SetPropertyStr(ctx, fObj, "file10MMd5", "");
                SetPropertyStr(ctx, fObj, "fileName", fileName);
                SetPropertyStr(ctx, fObj, "filePath", PathToUtf8(stagedPath));
                SetPropertyStr(ctx, fObj, "fileSize", std::to_string(resPtr->fileSize));
                SetPropertyInt(ctx, fObj, "picWidth", imgCheck.valid ? imgCheck.width : 0);
                SetPropertyInt(ctx, fObj, "picHeight", imgCheck.valid ? imgCheck.height : 0);
                SetProperty(ctx, fObj, "picThumbPath", v8::Map::New(isolate));
                SetPropertyStr(ctx, fObj, "fileUuid", "");
                SetPropertyStr(ctx, fObj, "fileSubId", "");
                SetPropertyInt(ctx, fObj, "thumbFileSize", 750);
                if (!s.folderId.empty() && s.folderId != "/") {
                    SetPropertyStr(ctx, fObj, "folderId", s.folderId);
                }
                SetPropertyInt(ctx, fObj, "subElementType", 0);
                pushStandalone(makeBaseElem(isolate, ctx, 3, "fileElement", fObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::DiceSeg> ||
                                 std::same_as<SegT, CloverNT::Nt::RpsSeg>) {
                std::mt19937   rng{std::random_device{}()};
                constexpr bool isDice = std::same_as<SegT, CloverNT::Nt::DiceSeg>;
                int            val    = s.value;
                if (val <= 0) {
                    val = static_cast<int>(rng() % (isDice ? 6u : 3u) + 1u);
                }
                const auto fObj = v8::Object::New(isolate);
                SetPropertyInt(ctx, fObj, "faceIndex", isDice ? 358 : 359);
                SetPropertyInt(ctx, fObj, "faceType", 2);
                SetPropertyStr(ctx, fObj, "faceText", isDice ? "[骰子]" : "[猜拳]");
                SetPropertyStr(ctx, fObj, "resultId", std::to_string(val));
                pushStandalone(makeBaseElem(isolate, ctx, 6, "faceElement", fObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::PokeSeg>) {
                const auto fObj = v8::Object::New(isolate);
                SetPropertyInt(ctx, fObj, "faceIndex", 0);
                SetPropertyInt(ctx, fObj, "faceType", 5);
                SetPropertyInt(ctx, fObj, "pokeType", s.pokeType);
                SetPropertyInt(ctx, fObj, "vaspokeId", s.pokeId);
                SetPropertyInt(ctx, fObj, "pokeStrength", s.strength);
                pushStandalone(makeBaseElem(isolate, ctx, 6, "faceElement", fObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::MarkdownSeg>) {
                const auto mdObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, mdObj, "content", s.content);
                pushStandalone(makeBaseElem(isolate, ctx, 14, "markdownElement", mdObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::XmlSeg>) {
                const auto slObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, slObj, "xmlContent", s.data);
                SetPropertyStr(ctx, slObj, "resId", "");
                pushStandalone(makeBaseElem(isolate, ctx, 13, "structLongMsgElement", slObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::JsonSeg>) {
                const auto aObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, aObj, "bytesData", s.data.empty() ? "{}" : s.data);
                pushStandalone(makeBaseElem(isolate, ctx, 10, "arkElement", aObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ForwardSeg>) {
                if (!s.arkJson.starts_with('{')) {
                    return Unexpected(MakeError(ErrorCategory::General,
                                                CommonErrorCode::InvalidArgument,
                                                "forward segment requires signed/uploaded Ark JSON payload"));
                }
                const auto aObj = v8::Object::New(isolate);
                SetPropertyStr(ctx, aObj, "bytesData", s.arkJson);
                pushStandalone(makeBaseElem(isolate, ctx, 10, "arkElement", aObj));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ContactSeg> ||
                                 std::same_as<SegT, CloverNT::Nt::LocationSeg> ||
                                 std::same_as<SegT, CloverNT::Nt::MusicSeg>) {
                return Unexpected(
                        MakeError(ErrorCategory::General,
                                  CommonErrorCode::Unsupported,
                                  "segment '" + std::string{CloverNT::Nt::SegmentTypeName<SegT>()} +
                                          "' requires server-signed Ark JSON (cannot fabricate unsigned card)"));
            }
            return {};
        });
        if (!stepRes) {
            return Unexpected(std::move(stepRes).error());
        }
    }

    flushRichText();
    if (pendingReply && packets.empty()) {
        return Unexpected(MakeError(ErrorCategory::General,
                                    CommonErrorCode::InvalidArgument,
                                    "cannot send a bare reply segment without message content"));
    }
    return packets;
}

} // namespace CloverNT::Core::Nt::Codec
