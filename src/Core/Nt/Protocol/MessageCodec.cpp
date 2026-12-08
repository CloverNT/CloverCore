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

namespace CloverNT::Core::NtEngine::Codec {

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
            const auto fsPath = utf8ToPath(localPath);
            if (std::error_code ec; std::filesystem::exists(fsPath, ec) && !ec) {
                return makeFileUri(fsPath);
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
            v8::Local<v8::Value> args[2] = {v8Str(isolate, pathToUtf8(src)), v8Str(isolate, pathToUtf8(dst))};
            if (const auto res = callMethod(ctx, util, "copyFile", args); res && toBool(isolate, *res, false)) {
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
            setPropStr(ctx, info, "md5HexStr", md5HexStr);
            setPropStr(ctx, info, "fileName", fileName);
            setPropInt(ctx, info, "elementType", elementType);
            setPropInt(ctx, info, "elementSubType", elementSubType);
            setPropInt(ctx, info, "thumbSize", thumbSize);
            setPropBool(ctx, info, "needCreate", true);
            setPropInt(ctx, info, "downloadType", 1);
            setPropStr(ctx, info, "file_uuid", "");
            v8::Local<v8::Value> args[1] = {info};
            if (const auto res = callMethod(ctx, msgSvc, "getRichMediaFilePathForGuild", args);
                res && (*res)->IsString()) {
                if (const auto pathStr = toUtf8(isolate, *res); !pathStr.empty()) {
                    return utf8ToPath(pathStr);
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
        setPropInt(ctx, elem, "elementType", elemType);
        setPropStr(ctx, elem, "elementId", "");
        setProp(ctx, elem, fieldKey, subObj);
        return elem;
    }

    [[nodiscard]] auto
    extractMessageVasInfoV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> rawMsg)
            -> std::optional<Nt::MessageVasInfo> {
        const auto attrsVal = getProp(ctx, rawMsg, "msgAttrs");
        if (attrsVal.IsEmpty() || (!attrsVal->IsMap() && !attrsVal->IsObject())) {
            return std::nullopt;
        }
        // kVasMsgInfo = 0
        const auto attrEntry = lookupV8MapOrObject(isolate, ctx, attrsVal, "0");
        if (attrEntry.IsEmpty() || !attrEntry->IsObject()) {
            return std::nullopt;
        }
        const auto vasVal = getProp(ctx, attrEntry.As<v8::Object>(), "vasMsgInfo");
        if (vasVal.IsEmpty() || !vasVal->IsObject()) {
            return std::nullopt;
        }
        const auto         vo = vasVal.As<v8::Object>();
        Nt::MessageVasInfo info{};
        bool               hasAny      = false;
        const auto         assignInt32 = [&](std::int32_t& dst, const v8::Local<v8::Value> v) {
            if (!v.IsEmpty() && !v->IsUndefined() && !v->IsNull()) {
                const auto parsed = toInt32(ctx, v, 0);
                if (parsed != 0) {
                    dst    = parsed;
                    hasAny = true;
                }
            }
        };
        const auto assignInt64 = [&](std::int64_t& dst, const v8::Local<v8::Value> v) {
            if (!v.IsEmpty() && !v->IsUndefined() && !v->IsNull()) {
                const auto parsed = toInt64(ctx, v, 0);
                if (parsed != 0) {
                    dst    = parsed;
                    hasAny = true;
                }
            }
        };

        if (const auto ap = getProp(ctx, vo, "avatarPendantInfo"); !ap.IsEmpty() && ap->IsObject()) {
            const auto apo = ap.As<v8::Object>();
            assignInt32(info.avatarId, getProp(ctx, apo, "avatarId"));
            assignInt64(info.pendantId, getProp(ctx, apo, "pendantId"));
            assignInt32(info.pendantDiyInfoId, getProp(ctx, apo, "pendantDiyInfoId"));
        }
        if (const auto bi = getProp(ctx, vo, "bubbleInfo"); !bi.IsEmpty() && bi->IsObject()) {
            const auto bio = bi.As<v8::Object>();
            assignInt32(info.bubbleId, getProp(ctx, bio, "bubbleId"));
            assignInt32(info.bubbleDiyTextId, getProp(ctx, bio, "bubbleDiyTextId"));
            assignInt32(info.subBubbleId, getProp(ctx, bio, "subBubbleId"));
            assignInt32(info.canConvertToText, getProp(ctx, bio, "canConvertToText"));
        }
        if (const auto vf = getProp(ctx, vo, "vasFont"); !vf.IsEmpty() && vf->IsObject()) {
            const auto vfo = vf.As<v8::Object>();
            assignInt32(info.fontId, getProp(ctx, vfo, "fontId"));
            assignInt64(info.subFontId, getProp(ctx, vfo, "subFontId"));
            assignInt64(info.diyFontCfgUpdateTime, getProp(ctx, vfo, "diyFontCfgUpdateTime"));
            assignInt32(info.diyFontImageId, getProp(ctx, vfo, "diyFontImageId"));
            assignInt32(info.magicFontType, getProp(ctx, vfo, "magicFontType"));
        }
        if (const auto np = getProp(ctx, vo, "msgNamePlateInfo"); !np.IsEmpty() && np->IsObject()) {
            const auto npo = np.As<v8::Object>();
            assignInt32(info.msgVipType, getProp(ctx, npo, "msgVipType"));
            assignInt32(info.msgVipLevel, getProp(ctx, npo, "msgVipLevel"));
            assignInt32(info.msgBigClubFlag, getProp(ctx, npo, "msgBigClubFlag"));
            assignInt32(info.msgBigClubLevel, getProp(ctx, npo, "msgBigClubLevel"));
            assignInt32(info.grayNamePlate, getProp(ctx, npo, "grayNamePlate"));
            assignInt32(info.namePlateType, getProp(ctx, npo, "namePlateType"));
            assignInt32(info.vipStarFlag, getProp(ctx, npo, "vipStarFlag"));
            assignInt32(info.namePlateId, getProp(ctx, npo, "namePlateId"));
            assignInt32(info.extendNamePlateId, getProp(ctx, npo, "extendNamePlateId"));
            assignInt32(info.gameNamePlateId, getProp(ctx, npo, "gameNamePlateId"));
            assignInt32(info.aioBadgeShowSwitch, getProp(ctx, npo, "aioBadgeShowSwitch"));
            if (const auto arrVal = getProp(ctx, npo, "carouselNamePlateIds"); !arrVal.IsEmpty() && arrVal->IsArray()) {
                const auto arr = arrVal.As<v8::Array>();
                info.carouselNamePlateIds.reserve(arr->Length());
                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (arr->Get(ctx, i).ToLocal(&elem)) {
                        const auto id = toInt32(ctx, elem, 0);
                        if (id != 0) {
                            info.carouselNamePlateIds.push_back(id);
                            hasAny = true;
                        }
                    }
                }
            }
        }
        if (const auto ib = getProp(ctx, vo, "iceBreakInfo"); !ib.IsEmpty() && ib->IsObject()) {
            const auto ibo = ib.As<v8::Object>();
            assignInt32(info.iceBreakTemplateId, getProp(ctx, ibo, "templateID"));
            assignInt32(info.isIceBreakMsg, getProp(ctx, ibo, "isIceBreakMsg"));
        }
        return hasAny ? std::optional<Nt::MessageVasInfo>{std::move(info)} : std::nullopt;
    }

} // namespace

auto hydrateMessageRecord(v8::Isolate*           isolate,
                          v8::Local<v8::Context> ctx,
                          v8::Local<v8::Object>  rawMsg,
                          const bool             seedEmojiLikes) -> Nt::MessageRecord {
    Nt::MessageRecord rec;
    if (rawMsg.IsEmpty()) {
        return rec;
    }

    rec.msgId      = toUtf8(isolate, getProp(ctx, rawMsg, "msgId"));
    rec.msgSeq     = toInt64(ctx, getProp(ctx, rawMsg, "msgSeq"));
    rec.msgRandom  = toInt64(ctx, getProp(ctx, rawMsg, "msgRandom"));
    rec.timestamp  = toInt64(ctx, getProp(ctx, rawMsg, "msgTime"));
    rec.chatType   = toInt32(ctx, getProp(ctx, rawMsg, "chatType"), 1);
    rec.peerUid    = toUtf8(isolate, getProp(ctx, rawMsg, "peerUid"));
    rec.peerUin    = toInt64(ctx, getProp(ctx, rawMsg, "peerUin"));
    rec.senderUid  = toUtf8(isolate, getProp(ctx, rawMsg, "senderUid"));
    rec.senderUin  = toInt64(ctx, getProp(ctx, rawMsg, "senderUin"));
    rec.senderName = toUtf8(isolate, getProp(ctx, rawMsg, "sendNickName"));
    rec.senderCard = toUtf8(isolate, getProp(ctx, rawMsg, "sendMemberName"));
    rec.groupName  = toUtf8(isolate, getProp(ctx, rawMsg, "peerName"));

    if (!rec.senderUid.empty() && rec.senderUin > 0) {
        NtStore::instance().recordUidUin(rec.senderUid, rec.senderUin);
    } else if (rec.senderUin == 0 && !rec.senderUid.empty()) {
        rec.senderUin = resolveUinFromKernelSync(isolate, ctx, rec.senderUid);
    }

    if (const auto prof = queryCachedBaseProfileSync(isolate, ctx, rec.senderUid)) {
        rec.senderSex = prof->sex;
        rec.senderAge = prof->age;
        if (rec.senderName.empty() && !prof->nickname.empty()) {
            rec.senderName = prof->nickname;
        }
    }

    if (rec.chatType == static_cast<std::int32_t>(Nt::ChatType::Group)) {
        rec.subType = "group";
        if (rec.peerUin > 0) {
            rec.groupId = rec.peerUin;
        } else {
            (void) std::from_chars(rec.peerUid.data(), rec.peerUid.data() + rec.peerUid.size(), rec.groupId);
        }
        if (rec.groupName.empty() && rec.groupId > 0) {
            if (const auto grp = NtStore::instance().getGroup(rec.groupId)) {
                rec.groupName = grp->groupName;
            }
        }
        const auto roleNum = toInt32(ctx, getProp(ctx, rawMsg, "roleType"), 0);
        rec.senderRole     = roleNum == 4 ? "owner" : roleNum == 3 ? "admin" : "member";
        if (rec.groupId > 0 && !rec.senderUid.empty()) {
            if (const auto snap = NtStore::instance().getGroupMemberSnapshot(rec.groupId, rec.senderUid)) {
                rec.senderTitle = snap->specialTitle;
                rec.senderLevel = snap->level;
            }
        }
    } else if (rec.chatType >= 99 && rec.chatType <= 119) {
        rec.subType = "temp";
        if (rec.peerUin == 0) {
            rec.peerUin = resolveUinFromKernelSync(isolate, ctx, rec.peerUid);
        }
    } else if (rec.chatType == 4) {
        rec.subType = "guild";
    } else {
        const auto self = NtStore::instance().getSelfAccount();
        rec.subType     = (rec.chatType == 8 || (self.uin > 0 && rec.senderUin == self.uin)) ? "self" : "friend";
        if (rec.peerUin == 0) {
            rec.peerUin = resolveUinFromKernelSync(isolate, ctx, rec.peerUid);
        } else if (!rec.peerUid.empty()) {
            NtStore::instance().recordUidUin(rec.peerUid, rec.peerUin);
        }
    }

    rec.messageId = NtStore::instance().internMessage(rec.chatType,
                                                      rec.peerUid,
                                                      rec.groupId,
                                                      rec.msgId,
                                                      rec.msgSeq,
                                                      rec.msgRandom,
                                                      rec.senderUin,
                                                      rec.senderUid,
                                                      rec.timestamp);

    if (seedEmojiLikes && !rec.msgId.empty()) {
        if (const auto likesVal = getProp(ctx, rawMsg, "emojiLikesList"); !likesVal.IsEmpty() && likesVal->IsArray()) {
            const auto                                                       likesArr = likesVal.As<v8::Array>();
            std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> initialLikes;
            initialLikes.reserve(likesArr->Length());
            for (std::uint32_t li = 0; li < likesArr->Length(); ++li) {
                v8::Local<v8::Value> lv;
                if (!likesArr->Get(ctx, li).ToLocal(&lv) || !lv->IsObject())
                    continue;
                const auto lo      = lv.As<v8::Object>();
                const auto emojiId = toUtf8(isolate, getProp(ctx, lo, "emojiId"));
                if (!emojiId.empty()) {
                    initialLikes.emplace_back(emojiId,
                                              toInt32(ctx, getProp(ctx, lo, "emojiType"), 1),
                                              toInt64(ctx, getProp(ctx, lo, "likesCnt"), 0));
                }
            }
            NtStore::instance().seedMessageEmojiLikes(rec.msgId, initialLikes);
        }
    }

    rec.vasInfo = extractMessageVasInfoV8(isolate, ctx, rawMsg);

    const auto elemsVal = getProp(ctx, rawMsg, "elements");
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
        const int  elemType = toInt32(ctx, getProp(ctx, el, "elementType"), 0);
        const auto elemId   = toUtf8(isolate, getProp(ctx, el, "elementId"));

        switch (elemType) {
        case 1: { // textElement
            const auto tVal = getProp(ctx, el, "textElement");
            if (!tVal->IsObject())
                break;
            const auto tObj    = tVal.As<v8::Object>();
            const int  atType  = toInt32(ctx, getProp(ctx, tObj, "atType"), 0);
            const auto content = toUtf8(isolate, getProp(ctx, tObj, "content"));
            if (atType == 1) {
                rec.segments.push_back(Nt::toSegment(Nt::AtAllSeg{}));
                rec.rawText += "@全体成员";
            } else if (atType == 2) {
                const auto atNtUid = toUtf8(isolate, getProp(ctx, tObj, "atNtUid"));
                auto       atUin   = toInt64(ctx, getProp(ctx, tObj, "atUid"));
                if (atUin == 0 && !atNtUid.empty()) {
                    atUin = resolveUinFromKernelSync(isolate, ctx, atNtUid);
                }
                rec.segments.push_back(Nt::toSegment(Nt::AtSeg{.uin = atUin, .uid = atNtUid, .name = content}));
                rec.rawText += content.empty() ? std::format("@{}", atUin) : content;
            } else {
                rec.segments.push_back(Nt::toSegment(Nt::TextSeg{.text = content}));
                rec.rawText += content;
            }
            break;
        }
        case 2: { // picElement
            const auto pVal = getProp(ctx, el, "picElement");
            if (!pVal->IsObject())
                break;
            const auto pObj     = pVal.As<v8::Object>();
            const auto md5      = toUtf8(isolate, getProp(ctx, pObj, "md5HexStr"));
            const auto fileUuid = toUtf8(isolate, getProp(ctx, pObj, "fileUuid"));
            const auto fileName = toUtf8(isolate, getProp(ctx, pObj, "fileName"));
            const auto srcPath  = toUtf8(isolate, getProp(ctx, pObj, "sourcePath"));
            const auto origUrl  = toUtf8(isolate, getProp(ctx, pObj, "originImageUrl"));
            const auto summary  = toUtf8(isolate, getProp(ctx, pObj, "summary"));
            const auto width    = toInt32(ctx, getProp(ctx, pObj, "picWidth"));
            const auto height   = toInt32(ctx, getProp(ctx, pObj, "picHeight"));
            const auto size     = toInt64(ctx, getProp(ctx, pObj, "fileSize"));
            const auto subType  = toInt32(ctx, getProp(ctx, pObj, "picSubType"));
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
            const auto fileToken = !fileName.empty()
                                           ? fileName
                                           : (!fileUuid.empty() ? fileUuid : (!md5.empty() ? (md5 + ".jpg") : srcPath));
            rec.segments.push_back(Nt::toSegment(Nt::ImageSeg{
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
            const auto fVal = getProp(ctx, el, "fileElement");
            if (!fVal->IsObject())
                break;
            const auto fObj        = fVal.As<v8::Object>();
            const auto fileName    = toUtf8(isolate, getProp(ctx, fObj, "fileName"));
            const auto filePath    = toUtf8(isolate, getProp(ctx, fObj, "filePath"));
            const auto fileUuid    = toUtf8(isolate, getProp(ctx, fObj, "fileUuid"));
            const auto md5         = toUtf8(isolate, getProp(ctx, fObj, "fileMd5"));
            const auto sha1        = toUtf8(isolate, getProp(ctx, fObj, "fileSha"));
            const auto size        = toInt64(ctx, getProp(ctx, fObj, "fileSize"));
            const auto bizId       = toInt32(ctx, getProp(ctx, fObj, "fileBizId"), 102);
            const auto fileModelId = toUtf8(isolate, getProp(ctx, fObj, "fileSubId"));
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
            rec.segments.push_back(Nt::toSegment(Nt::FileSeg{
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
            const auto pttVal = getProp(ctx, el, "pttElement");
            if (!pttVal->IsObject())
                break;
            const auto pttObj   = pttVal.As<v8::Object>();
            const auto fileName = toUtf8(isolate, getProp(ctx, pttObj, "fileName"));
            const auto filePath = toUtf8(isolate, getProp(ctx, pttObj, "filePath"));
            const auto fileUuid = toUtf8(isolate, getProp(ctx, pttObj, "fileUuid"));
            const auto md5      = toUtf8(isolate, getProp(ctx, pttObj, "md5HexStr"));
            const auto duration = toInt32(ctx, getProp(ctx, pttObj, "duration"));
            const auto size     = toInt64(ctx, getProp(ctx, pttObj, "fileSize"));
            const auto voiceChg = toInt32(ctx, getProp(ctx, pttObj, "voiceChangeType"));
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
            rec.segments.push_back(Nt::toSegment(Nt::RecordSeg{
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
            const auto vVal = getProp(ctx, el, "videoElement");
            if (!vVal->IsObject())
                break;
            const auto vObj     = vVal.As<v8::Object>();
            const auto fileName = toUtf8(isolate, getProp(ctx, vObj, "fileName"));
            const auto filePath = toUtf8(isolate, getProp(ctx, vObj, "filePath"));
            const auto fileUuid = toUtf8(isolate, getProp(ctx, vObj, "fileUuid"));
            const auto md5      = toUtf8(isolate, getProp(ctx, vObj, "videoMd5"));
            const auto duration = toInt32(ctx, getProp(ctx, vObj, "fileTime"));
            const auto width    = toInt32(ctx, getProp(ctx, vObj, "thumbWidth"));
            const auto height   = toInt32(ctx, getProp(ctx, vObj, "thumbHeight"));
            const auto size     = toInt64(ctx, getProp(ctx, vObj, "fileSize"));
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
            if (const auto tpVal = getProp(ctx, vObj, "thumbPath"); !tpVal.IsEmpty()) {
                if (tpVal->IsMap()) {
                    const auto pairs = tpVal.As<v8::Map>()->AsArray();
                    for (std::uint32_t ti = 1; ti < pairs->Length(); ti += 2) {
                        v8::Local<v8::Value> pv;
                        if (pairs->Get(ctx, ti).ToLocal(&pv) && pv->IsString()) {
                            if (auto s = toUtf8(isolate, pv); !s.empty()) {
                                thumbPathStr = std::move(s);
                                break;
                            }
                        }
                    }
                } else if (tpVal->IsObject()) {
                    if (const auto p0 = getProp(ctx, tpVal.As<v8::Object>(), "0"); !p0.IsEmpty() && p0->IsString()) {
                        thumbPathStr = toUtf8(isolate, p0);
                    }
                }
            }
            const auto vidToken = !fileUuid.empty() ? fileUuid : (!fileName.empty() ? fileName : filePath);
            rec.segments.push_back(Nt::toSegment(Nt::VideoSeg{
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
            const auto fVal = getProp(ctx, el, "faceElement");
            if (!fVal->IsObject())
                break;
            const auto fObj      = fVal.As<v8::Object>();
            const auto faceIndex = toInt32(ctx, getProp(ctx, fObj, "faceIndex"));
            const auto faceType  = toInt32(ctx, getProp(ctx, fObj, "faceType"), 1);
            const auto resultStr = toUtf8(isolate, getProp(ctx, fObj, "resultId"));
            int        resultVal = 0;
            if (!resultStr.empty()) {
                try {
                    resultVal = std::stoi(resultStr);
                } catch (...) {}
            }
            if (faceIndex == 358) {
                rec.segments.push_back(Nt::toSegment(Nt::DiceSeg{.value = resultVal}));
                rec.rawText += "[骰子]";
            } else if (faceIndex == 359) {
                rec.segments.push_back(Nt::toSegment(Nt::RpsSeg{.value = resultVal}));
                rec.rawText += "[猜拳]";
            } else if (faceType == 5) {
                const auto pokeType = toInt32(ctx, getProp(ctx, fObj, "pokeType"), 1);
                const auto pokeId   = toInt32(ctx, getProp(ctx, fObj, "vaspokeId"));
                const auto strength = toInt32(ctx, getProp(ctx, fObj, "pokeStrength"));
                const auto pokeName = toUtf8(isolate, getProp(ctx, fObj, "vaspokeName"));
                rec.segments.push_back(Nt::toSegment(
                        Nt::PokeSeg{.pokeType = pokeType, .pokeId = pokeId, .strength = strength, .name = pokeName}));
                rec.rawText += "[窗口抖动]";
            } else {
                const auto faceText = toUtf8(isolate, getProp(ctx, fObj, "faceText"));
                rec.segments.push_back(
                        Nt::toSegment(Nt::FaceSeg{.id = faceIndex, .name = faceText, .isLarge = (faceType == 3)}));
                rec.rawText += faceText.empty() ? std::format("[表情:{}]", faceIndex) : faceText;
            }
            break;
        }
        case 7: { // replyElement
            const auto rVal = getProp(ctx, el, "replyElement");
            if (!rVal->IsObject())
                break;
            const auto rObj    = rVal.As<v8::Object>();
            auto       replyId = toUtf8(isolate, getProp(ctx, rObj, "replayMsgId"));
            if (replyId == "0") {
                replyId.clear();
            }
            const auto   replySeq  = toInt64(ctx, getProp(ctx, rObj, "replayMsgSeq"));
            const auto   senderUid = toUtf8(isolate, getProp(ctx, rObj, "senderUidStr"));
            const auto   senderUin = toInt64(ctx, getProp(ctx, rObj, "senderUid"));
            std::int32_t shortId   = 0;
            if (!replyId.empty()) {
                if (const auto s = NtStore::instance().lookupMessageByMsgId(rec.chatType, rec.peerUid, replyId)) {
                    shortId = s->messageId;
                } else if (const auto sRaw = NtStore::instance().lookupMessageByRawMsgId(replyId)) {
                    shortId = sRaw->messageId;
                }
            }
            if (shortId == 0 && replySeq > 0) {
                if (const auto s = NtStore::instance().lookupMessageBySeq(rec.chatType, rec.peerUid, replySeq)) {
                    shortId = s->messageId;
                    if (replyId.empty()) {
                        replyId = s->msgId;
                    }
                }
            }
            const auto resolvedSenderUin =
                    senderUin > 0 ? senderUin : resolveUinFromKernelSync(isolate, ctx, senderUid);
            std::string senderName;
            if (rec.groupId > 0 && !senderUid.empty()) {
                if (const auto snap = NtStore::instance().getGroupMemberSnapshot(rec.groupId, senderUid)) {
                    senderName = !snap->card.empty() ? snap->card : snap->nickname;
                }
            }
            if (senderName.empty() && !senderUid.empty()) {
                if (const auto base = queryCachedBaseProfileSync(isolate, ctx, senderUid)) {
                    senderName = base->nickname;
                }
            }
            if (senderName.empty()) {
                senderName = toUtf8(isolate, getProp(ctx, rObj, "anonymousNickName"));
            }
            auto quoteText = toUtf8(isolate, getProp(ctx, rObj, "sourceMsgText"));
            if (quoteText.empty()) {
                if (const auto srcElems = getProp(ctx, rObj, "sourceMsgTextElems");
                    !srcElems.IsEmpty() && srcElems->IsArray()) {
                    const auto sArr = srcElems.As<v8::Array>();
                    for (std::uint32_t si = 0; si < sArr->Length(); ++si) {
                        v8::Local<v8::Value> sv;
                        if (!sArr->Get(ctx, si).ToLocal(&sv) || !sv->IsObject())
                            continue;
                        const auto sObj = sv.As<v8::Object>();
                        if (auto txt = toUtf8(isolate, getProp(ctx, sObj, "textElemContent")); !txt.empty()) {
                            quoteText += txt;
                        } else if (const auto fe = getProp(ctx, sObj, "faceElem"); !fe.IsEmpty() && fe->IsObject()) {
                            quoteText += toUtf8(isolate, getProp(ctx, fe.As<v8::Object>(), "faceText"));
                        }
                    }
                }
            }
            rec.quote = Nt::QuotedMessage{
                    .messageId  = shortId,
                    .msgId      = replyId,
                    .msgSeq     = replySeq,
                    .senderUin  = resolvedSenderUin,
                    .senderUid  = senderUid,
                    .senderName = std::move(senderName),
                    .timestamp  = toInt64(ctx, getProp(ctx, rObj, "replyMsgTime")),
                    .rawText    = std::move(quoteText),
            };
            rec.segments.push_back(Nt::toSegment(Nt::ReplySeg{
                    .messageId = shortId,
                    .msgId     = replyId,
                    .msgSeq    = replySeq,
                    .senderUin = rec.quote->senderUin,
                    .senderUid = senderUid,
            }));
            break;
        }
        case 10: { // arkElement
            const auto aVal = getProp(ctx, el, "arkElement");
            if (!aVal->IsObject())
                break;
            const auto bytesData = toUtf8(isolate, getProp(ctx, aVal.As<v8::Object>(), "bytesData"));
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
                                                                       .messageId   = rec.messageId,
                                                               });
                    }
                    Nt::MessageSegment fwdSeg;
                    fwdSeg.type    = "forward";
                    fwdSeg.id      = resId;
                    fwdSeg.text    = parsed.value("prompt", "[聊天记录]");
                    fwdSeg.summary = detail.value("summary", "");
                    rec.segments.push_back(std::move(fwdSeg));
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
                    rec.segments.push_back(Nt::toSegment(Nt::LocationSeg{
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
                    rec.segments.push_back(Nt::toSegment(Nt::MusicSeg{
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
                    rec.segments.push_back(Nt::toSegment(Nt::ContactSeg{
                            .contactType = (app == "com.tencent.troopsharecard") ? "group" : "qq",
                            .id          = cid,
                            .title       = c.value("nickname", ""),
                    }));
                    rec.rawText += "[推荐名片]";
                    break;
                }
            }
            rec.segments.push_back(Nt::toSegment(Nt::JsonSeg{.data = bytesData}));
            rec.rawText += "[卡片消息]";
            break;
        }
        case 11: { // marketFaceElement
            const auto mfVal = getProp(ctx, el, "marketFaceElement");
            if (!mfVal->IsObject())
                break;
            const auto mfObj   = mfVal.As<v8::Object>();
            const auto emojiId = toUtf8(isolate, getProp(ctx, mfObj, "emojiId"));
            const auto pkgId   = toInt32(ctx, getProp(ctx, mfObj, "emojiPackageId"));
            const auto key     = toUtf8(isolate, getProp(ctx, mfObj, "key"));
            const auto summary = toUtf8(isolate, getProp(ctx, mfObj, "faceName"));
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
            rec.segments.push_back(Nt::toSegment(Nt::MarketFaceSeg{
                    .emojiId        = emojiId,
                    .emojiPackageId = pkgId,
                    .key            = key,
                    .summary        = summary,
            }));
            rec.rawText += "[商城表情]";
            break;
        }
        case 13: { // structLongMsgElement (kElemTypeStructLongMsg = 13)
            const auto slVal = getProp(ctx, el, "structLongMsgElement");
            if (!slVal->IsObject())
                break;
            const auto slObj = slVal.As<v8::Object>();
            rec.segments.push_back(Nt::toSegment(
                    Nt::XmlSeg{.data = toUtf8(isolate, getProp(ctx, slObj, "xmlContent")), .serviceId = 60}));
            rec.rawText += "[XML消息]";
            break;
        }
        case 14: { // markdownElement
            const auto mdVal = getProp(ctx, el, "markdownElement");
            if (!mdVal->IsObject())
                break;
            const auto content = toUtf8(isolate, getProp(ctx, mdVal.As<v8::Object>(), "content"));
            rec.segments.push_back(Nt::toSegment(Nt::MarkdownSeg{.content = content}));
            rec.rawText += content;
            break;
        }
        case 16: { // multiForwardMsgElement
            const auto fwVal = getProp(ctx, el, "multiForwardMsgElement");
            if (!fwVal->IsObject())
                break;
            const auto fwObj = fwVal.As<v8::Object>();
            const auto resId = toUtf8(isolate, getProp(ctx, fwObj, "resId"));
            if (!resId.empty()) {
                NtStore::instance().recordForwardResId(resId,
                                                       StoredForwardRef{
                                                               .chatType    = rec.chatType,
                                                               .peerUid     = rec.peerUid,
                                                               .rootMsgId   = rec.msgId,
                                                               .parentMsgId = rec.msgId,
                                                               .messageId   = rec.messageId,
                                                       });
            }
            Nt::MessageSegment fwdSeg;
            fwdSeg.type = "forward";
            fwdSeg.id   = resId;
            fwdSeg.text = toUtf8(isolate, getProp(ctx, fwObj, "xmlContent"));
            rec.segments.push_back(std::move(fwdSeg));
            rec.rawText += "[合并转发]";
            break;
        }
        case 40: { // structMsgElement (kElemTypeStructMsg = 40)
            const auto smVal = getProp(ctx, el, "structMsgElement");
            if (!smVal->IsObject())
                break;
            const auto smObj = smVal.As<v8::Object>();
            rec.segments.push_back(Nt::toSegment(
                    Nt::XmlSeg{.data = toUtf8(isolate, getProp(ctx, smObj, "xmlContent")), .serviceId = 60}));
            rec.rawText += "[XML消息]";
            break;
        }
        default:
            break;
        }
    }
    return rec;
}

auto toMessageEvent(const Nt::MessageRecord& rec) -> ::CloverNT::Event::MessageEvent {
    const auto self = NtStore::instance().getSelfAccount();
    return ::CloverNT::Event::MessageEvent{
            .messageId   = rec.messageId,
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

auto compileOutboundPackets(v8::Isolate*                              isolate,
                            v8::Local<v8::Context>                    ctx,
                            [[maybe_unused]] const Nt::Peer&          peer,
                            const std::span<const Nt::MessageSegment> segments)
        -> Expected<std::vector<v8::Local<v8::Array>>> {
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
                return unexpected(makeError(ErrorCategory::Filesystem,
                                            CommonErrorCode::OperationFailed,
                                            "failed copying media into NT cache directory"));
            }
            return ntDest;
        }
        return stageTempFileForSend(res);
    };

    for (const auto& seg: segments) {
        if (seg.type == "text") {
            const auto tObj = v8::Object::New(isolate);
            setPropStr(ctx, tObj, "content", seg.text.value_or(""));
            setPropInt(ctx, tObj, "atType", 0);
            setPropStr(ctx, tObj, "atUid", "");
            setPropStr(ctx, tObj, "atTinyId", "");
            setPropStr(ctx, tObj, "atNtUid", "");
            currentRichText.push_back(makeBaseElem(isolate, ctx, 1, "textElement", tObj));
        } else if (seg.type == "atAll") {
            const auto tObj = v8::Object::New(isolate);
            setPropStr(ctx, tObj, "content", "@全体成员");
            setPropInt(ctx, tObj, "atType", 1);
            setPropStr(ctx, tObj, "atUid", "0");
            setPropStr(ctx, tObj, "atTinyId", "");
            setPropStr(ctx, tObj, "atNtUid", "all");
            currentRichText.push_back(makeBaseElem(isolate, ctx, 1, "textElement", tObj));
        } else if (seg.type == "at") {
            const auto  uin = seg.uin.value_or(0);
            std::string uid = seg.uid.value_or("");
            if (uid.empty() && uin > 0) {
                uid = resolveUidFromKernelSync(isolate, ctx, uin);
            }
            std::string display = seg.name.value_or(uin > 0 ? std::to_string(uin) : uid);
            if (!display.starts_with('@')) {
                display = "@" + display;
            }
            const auto tObj = v8::Object::New(isolate);
            setPropStr(ctx, tObj, "content", display);
            setPropInt(ctx, tObj, "atType", 2);
            setPropStr(ctx, tObj, "atUid", uin > 0 ? std::to_string(uin) : "");
            setPropStr(ctx, tObj, "atTinyId", "");
            setPropStr(ctx, tObj, "atNtUid", uid);
            currentRichText.push_back(makeBaseElem(isolate, ctx, 1, "textElement", tObj));
        } else if (seg.type == "face") {
            std::int32_t faceId = 0;
            if (seg.id) {
                (void) std::from_chars(seg.id->data(), seg.id->data() + seg.id->size(), faceId);
            }
            const auto fObj = v8::Object::New(isolate);
            setPropInt(ctx, fObj, "faceIndex", faceId);
            setPropStr(ctx, fObj, "faceText", seg.name.value_or(""));
            setPropInt(ctx, fObj, "faceType", seg.subType.value_or(0) == 1 ? 3 : (faceId > 247 ? 2 : 1));
            setPropInt(ctx, fObj, "imageType", 1);
            currentRichText.push_back(makeBaseElem(isolate, ctx, 6, "faceElement", fObj));
        } else if (seg.type == "marketFace") {
            const auto   mfObj = v8::Object::New(isolate);
            std::int32_t pkgId = seg.width.value_or(0);
            std::int32_t imgW  = 200;
            std::int32_t imgH  = seg.height.value_or(200);
            if (seg.extra) {
                if (const auto it = seg.extra->find("emojiPackageId"); it != seg.extra->end()) {
                    (void) std::from_chars(it->second.data(), it->second.data() + it->second.size(), pkgId);
                }
                if (const auto it = seg.extra->find("imageWidth"); it != seg.extra->end()) {
                    (void) std::from_chars(it->second.data(), it->second.data() + it->second.size(), imgW);
                }
                if (const auto it = seg.extra->find("imageHeight"); it != seg.extra->end()) {
                    (void) std::from_chars(it->second.data(), it->second.data() + it->second.size(), imgH);
                }
            }
            setPropInt(ctx, mfObj, "itemType", 6);
            setPropInt(ctx, mfObj, "faceInfo", 1);
            setPropInt(ctx, mfObj, "emojiPackageId", pkgId);
            setPropInt(ctx, mfObj, "subType", 3);
            setPropStr(ctx, mfObj, "faceName", seg.summary.value_or("[商城表情]"));
            setPropStr(ctx, mfObj, "emojiId", seg.id.value_or(""));
            setPropStr(ctx, mfObj, "key", seg.md5.value_or(""));
            setPropInt(ctx, mfObj, "imageWidth", imgW);
            setPropInt(ctx, mfObj, "imageHeight", imgH);
            setPropInt(ctx, mfObj, "mediaType", 0);
            pushStandalone(makeBaseElem(isolate, ctx, 11, "marketFaceElement", mfObj));
        } else if (seg.type == "reply") {
            std::string  replyMsgId;
            std::int64_t replyMsgSeq  = seg.size.value_or(0);
            std::string  senderUid    = seg.uid.value_or("");
            std::int64_t senderUin    = seg.uin.value_or(0);
            std::int64_t replyMsgTime = 0;
            if (seg.id) {
                std::int64_t parsed  = 0;
                const auto [ptr, ec] = std::from_chars(seg.id->data(), seg.id->data() + seg.id->size(), parsed);
                if (ec == std::errc{} && ptr == seg.id->data() + seg.id->size() && parsed > 0 && parsed <= INT32_MAX) {
                    if (const auto stored = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(parsed))) {
                        replyMsgId   = stored->msgId;
                        replyMsgSeq  = stored->msgSeq;
                        senderUid    = stored->senderUid;
                        senderUin    = stored->senderUin;
                        replyMsgTime = stored->timestamp;
                    }
                }
                if (replyMsgId.empty()) {
                    if (const auto storedRaw = NtStore::instance().lookupMessageByRawMsgId(*seg.id)) {
                        replyMsgId   = storedRaw->msgId;
                        replyMsgSeq  = storedRaw->msgSeq;
                        senderUid    = storedRaw->senderUid;
                        senderUin    = storedRaw->senderUin;
                        replyMsgTime = storedRaw->timestamp;
                    } else {
                        replyMsgId = *seg.id;
                    }
                }
            }
            if (seg.extra) {
                if (const auto it = seg.extra->find("msgId"); it != seg.extra->end()) {
                    replyMsgId = it->second;
                }
            }
            if (senderUid.empty() && senderUin > 0) {
                senderUid = resolveUidFromKernelSync(isolate, ctx, senderUin);
            } else if (senderUin <= 0 && !senderUid.empty()) {
                senderUin = resolveUinFromKernelSync(isolate, ctx, senderUid);
            }
            const auto rObj = v8::Object::New(isolate);
            setPropStr(ctx, rObj, "replayMsgId", replyMsgId);
            setPropStr(ctx, rObj, "replayMsgSeq", std::to_string(replyMsgSeq));
            setPropStr(ctx, rObj, "replyMsgClientSeq", "");
            setPropStr(ctx, rObj, "replyMsgTime", replyMsgTime > 0 ? std::to_string(replyMsgTime) : "0");
            setPropInt(ctx, rObj, "replyMsgRevokeType", 0);
            setPropStr(ctx, rObj, "sourceMsgIdInRecords", replyMsgId);
            setPropStr(ctx, rObj, "sourceMsgText", seg.text.value_or(""));
            setProp(ctx, rObj, "sourceMsgTextElems", v8::Array::New(isolate, 0));
            setPropBool(ctx, rObj, "sourceMsgIsIncPic", false);
            setPropBool(ctx, rObj, "sourceMsgExpired", false);
            setPropStr(ctx, rObj, "senderUid", senderUin > 0 ? std::to_string(senderUin) : "");
            setPropStr(ctx, rObj, "senderUidStr", senderUid);
            pendingReply = makeBaseElem(isolate, ctx, 7, "replyElement", rObj);
        } else if (seg.type == "image") {
            const auto input = seg.file.value_or(seg.url.value_or(""));
            auto       res   = resolveMediaResource(input, "jpg");
            if (!res) {
                return unexpected(std::move(res).error());
            }
            const auto imgMeta  = inspectImageFile(res->localPath);
            const auto fileName = std::format("{}.{}", res->md5Hex, imgMeta.extension);
            auto       ntDest   = ensureOutboundMediaPath(*res, fileName, 2, seg.subType.value_or(0));
            if (!ntDest) {
                return unexpected(std::move(ntDest).error());
            }
            const auto pObj = v8::Object::New(isolate);
            setPropStr(ctx, pObj, "md5HexStr", res->md5Hex);
            setPropStr(ctx, pObj, "fileSize", std::to_string(res->fileSize));
            setPropInt(ctx, pObj, "picWidth", imgMeta.width > 0 ? imgMeta.width : 100);
            setPropInt(ctx, pObj, "picHeight", imgMeta.height > 0 ? imgMeta.height : 100);
            setPropStr(ctx, pObj, "fileName", fileName);
            setPropStr(ctx, pObj, "sourcePath", pathToUtf8(*ntDest));
            setPropBool(ctx, pObj, "original", true);
            setPropInt(ctx, pObj, "picType", imgMeta.ntPicType);
            setPropInt(ctx, pObj, "picSubType", seg.subType.value_or(0));
            setPropStr(ctx, pObj, "fileUuid", "");
            setPropStr(ctx, pObj, "fileSubId", "");
            setPropInt(ctx, pObj, "thumbFileSize", 0);
            setPropStr(ctx, pObj, "summary", seg.summary.value_or(""));
            currentRichText.push_back(makeBaseElem(isolate, ctx, 2, "picElement", pObj));
        } else if (seg.type == "record") {
            const auto input = seg.file.value_or(seg.url.value_or(""));
            auto       res   = resolveMediaResource(input, "silk");
            if (!res) {
                return unexpected(std::move(res).error());
            }
            const auto audMeta  = inspectAudioFile(res->localPath);
            const auto ext      = !audMeta.format.empty() ? audMeta.format : std::string{"amr"};
            const auto fileName = std::format("{}.{}", res->md5Hex, ext);
            auto       ntDest   = ensureOutboundMediaPath(*res, fileName, 4, 0);
            if (!ntDest) {
                return unexpected(std::move(ntDest).error());
            }
            const auto pttObj   = v8::Object::New(isolate);
            const auto duration = seg.duration.value_or(audMeta.durationSeconds > 0 ? audMeta.durationSeconds : 1);
            const int  fmtType  = audMeta.format == "amr" ? 0 : (audMeta.format == "mp3" ? 2 : 1);
            setPropStr(ctx, pttObj, "fileName", fileName);
            setPropStr(ctx, pttObj, "filePath", pathToUtf8(*ntDest));
            setPropStr(ctx, pttObj, "md5HexStr", res->md5Hex);
            setPropStr(ctx, pttObj, "fileSize", std::to_string(res->fileSize));
            setPropInt(ctx, pttObj, "duration", duration);
            setPropInt(ctx, pttObj, "formatType", fmtType);
            setPropInt(ctx, pttObj, "voiceType", 1);
            setPropInt(ctx, pttObj, "voiceChangeType", seg.subType.value_or(0) == 1 ? 1 : 0);
            setPropBool(ctx, pttObj, "canConvert2Text", true);
            setPropStr(ctx, pttObj, "fileSubId", "");
            setPropInt(ctx, pttObj, "playState", 1);
            setPropInt(ctx, pttObj, "autoConvertText", 0);
            setPropInt(ctx, pttObj, "storeID", 0);
            const auto otherBiz = v8::Object::New(isolate);
            setPropInt(ctx, otherBiz, "aiVoiceType", 0);
            setProp(ctx, pttObj, "otherBusinessInfo", otherBiz);
            const auto wave = v8::Array::New(isolate, audMeta.waveAmplitudes.size());
            for (std::uint32_t w = 0; w < audMeta.waveAmplitudes.size(); ++w) {
                (void) wave->Set(ctx, w, v8::Integer::New(isolate, audMeta.waveAmplitudes[w]));
            }
            setProp(ctx, pttObj, "waveAmplitudes", wave);
            pushStandalone(makeBaseElem(isolate, ctx, 4, "pttElement", pttObj));
        } else if (seg.type == "video") {
            const auto input = seg.file.value_or(seg.url.value_or(""));
            auto       res   = resolveMediaResource(input, "mp4");
            if (!res) {
                return unexpected(std::move(res).error());
            }
            const auto vidMeta  = inspectVideoFile(res->localPath);
            const auto fileName = std::format("{}.mp4", res->md5Hex);
            auto       ntDest   = ensureOutboundMediaPath(*res, fileName, 5, 1);
            if (!ntDest) {
                return unexpected(std::move(ntDest).error());
            }
            const auto   vObj     = v8::Object::New(isolate);
            auto         thumbMap = v8::Map::New(isolate);
            std::int32_t thumbW   = seg.width.value_or(vidMeta.width);
            std::int32_t thumbH   = seg.height.value_or(vidMeta.height);
            std::string  thumbMd5;
            std::int64_t thumbSize = 0;
            if (seg.extra) {
                if (const auto tIt = seg.extra->find("thumb"); tIt != seg.extra->end() && !tIt->second.empty()) {
                    if (auto tRes = resolveMediaResource(tIt->second, "jpg")) {
                        const auto tImg  = inspectImageFile(tRes->localPath);
                        const auto tName = std::format("{}_0.{}", res->md5Hex, tImg.extension);
                        if (auto tDest = ensureOutboundMediaPath(*tRes, tName, 5, 2)) {
                            thumbMd5  = tRes->md5Hex;
                            thumbSize = tRes->fileSize;
                            if (tImg.width > 0)
                                thumbW = tImg.width;
                            if (tImg.height > 0)
                                thumbH = tImg.height;
                            (void) thumbMap->Set(ctx, v8::Integer::New(isolate, 0), v8Str(isolate, pathToUtf8(*tDest)))
                                    .ToLocal(&thumbMap);
                        }
                    }
                }
            }
            setPropStr(ctx, vObj, "filePath", pathToUtf8(*ntDest));
            setPropStr(ctx, vObj, "fileName", fileName);
            setPropStr(ctx, vObj, "videoMd5", res->md5Hex);
            setPropStr(ctx, vObj, "originVideoMd5", res->md5Hex);
            setPropStr(ctx, vObj, "thumbMd5", thumbMd5);
            setPropInt(ctx, vObj, "thumbSize", thumbSize);
            setPropInt(ctx,
                       vObj,
                       "fileTime",
                       seg.duration.value_or(vidMeta.durationSeconds > 0 ? vidMeta.durationSeconds : 1));
            setPropInt(ctx, vObj, "thumbWidth", thumbW > 0 ? thumbW : 320);
            setPropInt(ctx, vObj, "thumbHeight", thumbH > 0 ? thumbH : 240);
            setPropStr(ctx, vObj, "fileSize", std::to_string(res->fileSize));
            setPropInt(ctx, vObj, "fileFormat", 2);
            setPropStr(ctx, vObj, "fileUuid", "");
            setPropStr(ctx, vObj, "fileSubId", "");
            setPropInt(ctx, vObj, "busiType", 0);
            setPropInt(ctx, vObj, "subBusiType", 0);
            setPropInt(ctx, vObj, "storeID", 0);
            setProp(ctx, vObj, "thumbPath", thumbMap);
            pushStandalone(makeBaseElem(isolate, ctx, 5, "videoElement", vObj));
        } else if (seg.type == "file") {
            const auto input = seg.file.value_or(seg.url.value_or(""));
            auto       res   = resolveMediaResource(input, "bin");
            if (!res) {
                return unexpected(std::move(res).error());
            }
            auto stagedPath = stageTempFileForSend(*res);
            if (!stagedPath) {
                return unexpected(std::move(stagedPath).error());
            }
            const auto fileName = seg.name.value_or(res->fileName);
            const auto imgCheck = inspectImageFile(*stagedPath);
            const auto fObj     = v8::Object::New(isolate);
            setPropStr(ctx, fObj, "fileMd5", res->md5Hex);
            setPropStr(ctx, fObj, "fileSha", res->sha1Hex);
            setPropStr(ctx, fObj, "fileSha3", "");
            setPropStr(ctx, fObj, "file10MMd5", "");
            setPropStr(ctx, fObj, "fileName", fileName);
            setPropStr(ctx, fObj, "filePath", pathToUtf8(*stagedPath));
            setPropStr(ctx, fObj, "fileSize", std::to_string(res->fileSize));
            setPropInt(ctx, fObj, "picWidth", imgCheck.valid ? imgCheck.width : 0);
            setPropInt(ctx, fObj, "picHeight", imgCheck.valid ? imgCheck.height : 0);
            setProp(ctx, fObj, "picThumbPath", v8::Map::New(isolate));
            setPropStr(ctx, fObj, "fileUuid", "");
            setPropStr(ctx, fObj, "fileSubId", "");
            setPropInt(ctx, fObj, "thumbFileSize", 750);
            if (seg.extra) {
                if (const auto it = seg.extra->find("folderId");
                    it != seg.extra->end() && !it->second.empty() && it->second != "/") {
                    setPropStr(ctx, fObj, "folderId", it->second);
                }
            }
            setPropInt(ctx, fObj, "subElementType", 0);
            pushStandalone(makeBaseElem(isolate, ctx, 3, "fileElement", fObj));
        } else if (seg.type == "dice" || seg.type == "rps") {
            std::mt19937 rng{std::random_device{}()};
            const bool   isDice = (seg.type == "dice");
            int          val    = seg.duration.value_or(0);
            if (val <= 0) {
                val = static_cast<int>(rng() % (isDice ? 6u : 3u) + 1u);
            }
            const auto fObj = v8::Object::New(isolate);
            setPropInt(ctx, fObj, "faceIndex", isDice ? 358 : 359);
            setPropInt(ctx, fObj, "faceType", 2);
            setPropStr(ctx, fObj, "faceText", isDice ? "[骰子]" : "[猜拳]");
            setPropStr(ctx, fObj, "resultId", std::to_string(val));
            pushStandalone(makeBaseElem(isolate, ctx, 6, "faceElement", fObj));
        } else if (seg.type == "poke") {
            const auto fObj = v8::Object::New(isolate);
            setPropInt(ctx, fObj, "faceIndex", 0);
            setPropInt(ctx, fObj, "faceType", 5);
            setPropInt(ctx, fObj, "pokeType", seg.width.value_or(1));
            setPropInt(ctx, fObj, "vaspokeId", seg.height.value_or(0));
            setPropInt(ctx, fObj, "pokeStrength", seg.duration.value_or(0));
            pushStandalone(makeBaseElem(isolate, ctx, 6, "faceElement", fObj));
        } else if (seg.type == "markdown") {
            const auto mdObj = v8::Object::New(isolate);
            setPropStr(ctx, mdObj, "content", seg.text.value_or(""));
            pushStandalone(makeBaseElem(isolate, ctx, 14, "markdownElement", mdObj));
        } else if (seg.type == "xml") {
            const auto slObj = v8::Object::New(isolate);
            setPropStr(ctx, slObj, "xmlContent", seg.text.value_or(""));
            setPropStr(ctx, slObj, "resId", "");
            pushStandalone(makeBaseElem(isolate, ctx, 13, "structLongMsgElement", slObj));
        } else if (seg.type == "json") {
            const auto aObj = v8::Object::New(isolate);
            setPropStr(ctx, aObj, "bytesData", seg.text.value_or("{}"));
            pushStandalone(makeBaseElem(isolate, ctx, 10, "arkElement", aObj));
        } else if (seg.type == "forward") {
            if (!seg.text || !seg.text->starts_with('{')) {
                return unexpected(makeError(ErrorCategory::General,
                                            CommonErrorCode::InvalidArgument,
                                            "forward segment requires signed/uploaded Ark JSON payload"));
            }
            const auto aObj = v8::Object::New(isolate);
            setPropStr(ctx, aObj, "bytesData", *seg.text);
            pushStandalone(makeBaseElem(isolate, ctx, 10, "arkElement", aObj));
        } else if (seg.type == "contact" || seg.type == "location" || seg.type == "music") {
            return unexpected(makeError(ErrorCategory::General,
                                        CommonErrorCode::Unsupported,
                                        "segment '" + seg.type +
                                                "' requires server-signed Ark JSON (cannot fabricate unsigned card)"));
        }
    }

    flushRichText();
    if (pendingReply && packets.empty()) {
        return unexpected(makeError(ErrorCategory::General,
                                    CommonErrorCode::InvalidArgument,
                                    "cannot send a bare reply segment without message content"));
    }
    return packets;
}

} // namespace CloverNT::Core::NtEngine::Codec
