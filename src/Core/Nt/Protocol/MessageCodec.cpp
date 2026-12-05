#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/MessageCodec.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <format>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::NtEngine::Codec {

namespace {

    [[nodiscard]] bool isStandaloneSegmentType(const std::string_view type) noexcept {
        return type == "file" || type == "record" || type == "video" || type == "forward" || type == "json" ||
               type == "xml" || type == "markdown" || type == "dice" || type == "rps" || type == "poke" ||
               type == "location" || type == "music" || type == "contact";
    }

    [[nodiscard]] auto resolveAuthenticMediaUrl(const std::string_view originUrl, const std::string_view localPath)
            -> std::string {
        if (!originUrl.empty() && (originUrl.starts_with("http://") || originUrl.starts_with("https://"))) {
            if (!originUrl.contains("multimedia.nt.qq.com") || originUrl.contains("rkey=")) {
                return std::string{originUrl};
            }
        }
        if (!localPath.empty()) {
            std::error_code ec;
            if (std::filesystem::exists(std::filesystem::path{std::string{localPath}}, ec) && !ec) {
                return makeFileUri(std::filesystem::path{std::string{localPath}});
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
            v8::Local<v8::Value> args[2] = {v8Str(isolate, src.string()), v8Str(isolate, dst.string())};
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
                                               const int elementSubType = 0) -> std::filesystem::path {
        if (const auto msgSvc = NtSessionBridge::instance().getService(isolate, ctx, "getMsgService");
            !msgSvc.IsEmpty()) {
            const auto info = v8::Object::New(isolate);
            setPropStr(ctx, info, "md5HexStr", md5HexStr);
            setPropStr(ctx, info, "fileName", fileName);
            setPropInt(ctx, info, "elementType", elementType);
            setPropInt(ctx, info, "elementSubType", elementSubType);
            setPropInt(ctx, info, "thumbSize", 0);
            setPropBool(ctx, info, "needCreate", true);
            setPropInt(ctx, info, "downloadType", 1);
            setPropInt(ctx, info, "fileType", 1);
            v8::Local<v8::Value> args[1] = {info};
            if (const auto res = callMethod(ctx, msgSvc, "getRichMediaFilePathForGuild", args);
                res && (*res)->IsString()) {
                if (const auto pathStr = toUtf8(isolate, *res); !pathStr.empty()) {
                    return std::filesystem::path{pathStr};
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
        static constexpr const char* kAllFields[] = {
                "textElement",
                "faceElement",
                "marketFaceElement",
                "replyElement",
                "picElement",
                "pttElement",
                "videoElement",
                "grayTipElement",
                "arkElement",
                "fileElement",
                "liveGiftElement",
                "markdownElement",
                "structLongMsgElement",
                "multiForwardMsgElement",
                "inlineKeyboardElement",
        };
        for (const char* k: kAllFields) {
            if (fieldKey == k) {
                setProp(ctx, elem, k, subObj);
            } else {
                setProp(ctx, elem, k, v8::Null(isolate));
            }
        }
        return elem;
    }

    [[nodiscard]] auto buildMusicArkJson(const Nt::MessageSegment& seg) -> std::string {
        std::string platform = "custom";
        std::string audio;
        std::string image;
        if (seg.extra) {
            if (const auto it = seg.extra->find("platform"); it != seg.extra->end())
                platform = it->second;
            if (const auto it = seg.extra->find("audio"); it != seg.extra->end())
                audio = it->second;
            if (const auto it = seg.extra->find("image"); it != seg.extra->end())
                image = it->second;
        }
        const std::string jumpUrl = seg.url.value_or("");
        const std::string title   = seg.name.value_or("音乐分享");
        const std::string desc    = seg.summary.value_or("");

        std::string  tag   = "音乐";
        std::int64_t appid = 100497308;
        if (platform == "163") {
            tag   = "网易云音乐";
            appid = 100495085;
        } else if (platform == "qq") {
            tag   = "QQ音乐";
            appid = 100497308;
        }
        nlohmann::json ark{
                {"app", "com.tencent.structmsg"},
                {"config", {{"autosize", 1}, {"ctime", 0}, {"forward", 1}, {"type", "normal"}}},
                {"desc", "音乐"},
                {"meta",
                 {{"music",
                   {
                           {"action", ""},
                           {"android_pkg_name", ""},
                           {"app_type", 1},
                           {"appid", appid},
                           {"desc", desc},
                           {"jumpUrl", jumpUrl},
                           {"musicUrl", audio},
                           {"preview", image},
                           {"sourceMsgId", "0"},
                           {"source_icon", ""},
                           {"source_url", ""},
                           {"tag", tag},
                           {"title", title},
                   }}}},
                {"prompt", std::format("[分享]{}", title)},
                {"ver", "0.0.0.1"},
                {"view", "music"},
        };
        return ark.dump();
    }

    [[nodiscard]] auto buildLocationArkJson(const Nt::MessageSegment& seg) -> std::string {
        double lat = 0.0;
        double lon = 0.0;
        if (seg.extra) {
            if (const auto it = seg.extra->find("lat"); it != seg.extra->end()) {
                try {
                    lat = std::stod(it->second);
                } catch (...) {}
            }
            if (const auto it = seg.extra->find("lon"); it != seg.extra->end()) {
                try {
                    lon = std::stod(it->second);
                } catch (...) {}
            }
        }
        const std::string name    = seg.name.value_or("位置分享");
        const std::string address = seg.summary.value_or("");
        nlohmann::json    ark{
                {"app", "com.tencent.map"},
                {"config", {{"autosize", 1}, {"forward", 1}, {"type", "normal"}}},
                {"desc", "地图"},
                {"meta",
                 {{"Location.Search",
                   {
                           {"address", address},
                           {"enum_relation_type", 1},
                           {"from", "plusPanel"},
                           {"id", ""},
                           {"lat", std::to_string(lat)},
                           {"lng", std::to_string(lon)},
                           {"name", name},
                   }}}},
                {"prompt", std::format("[位置]{}", name)},
                {"ver", "1.1.2.21"},
                {"view", "LocationShare"},
        };
        return ark.dump();
    }

    [[nodiscard]] auto buildContactArkJson(const Nt::MessageSegment& seg) -> std::string {
        std::string contactType = "qq";
        if (seg.extra) {
            if (const auto it = seg.extra->find("contactType"); it != seg.extra->end()) {
                contactType = it->second;
            }
        }
        const auto idNum = seg.uin.value_or(0);
        const auto id    = std::to_string(idNum);
        const auto title = seg.name.value_or(id);
        if (contactType == "group") {
            nlohmann::json ark{
                    {"app", "com.tencent.troopsharecard"},
                    {"config", {{"autosize", 1}, {"forward", 1}, {"type", "normal"}}},
                    {"desc", "推荐群聊"},
                    {"meta",
                     {{"contact",
                       {
                               {"avatar", formatGroupAvatarUrl(idNum, 100)},
                               {"contact", id},
                               {"jumpUrl",
                                std::format(
                                        "mqqapi://card/"
                                        "show_pslcard?src_type=internal&version=1&uin={}&card_type=group&source=qrcode",
                                        id)},
                               {"nickname", title},
                               {"tag", "推荐群聊"},
                       }}}},
                    {"prompt", std::format("[推荐群聊]{}", title)},
                    {"ver", "0.0.0.1"},
                    {"view", "contact"},
            };
            return ark.dump();
        }
        nlohmann::json ark{
                {"app", "com.tencent.contact.lua"},
                {"config", {{"autosize", 1}, {"forward", 1}, {"type", "normal"}}},
                {"desc", "推荐联系人"},
                {"meta",
                 {{"contact",
                   {
                           {"avatar", formatUserAvatarUrl(idNum, 100)},
                           {"contact", id},
                           {"jumpUrl",
                            std::format(
                                    "mqqapi://card/show_pslcard?src_type=internal&source=sharecard&version=1&uin={}",
                                    id)},
                           {"nickname", title},
                           {"tag", "推荐联系人"},
                   }}}},
                {"prompt", std::format("[推荐联系人]{}", title)},
                {"ver", "0.0.0.2"},
                {"view", "contact"},
        };
        return ark.dump();
    }

} // namespace

auto hydrateMessageRecord(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> rawMsg)
        -> Nt::MessageRecord {
    Nt::MessageRecord rec;
    if (rawMsg.IsEmpty()) {
        return rec;
    }

    rec.msgId       = toUtf8(isolate, getProp(ctx, rawMsg, "msgId"));
    rec.msgSeq      = toInt64(ctx, getProp(ctx, rawMsg, "msgSeq"));
    rec.msgRandom   = toInt64(ctx, getProp(ctx, rawMsg, "msgRandom"));
    rec.timestamp   = toInt64(ctx, getProp(ctx, rawMsg, "msgTime"));
    rec.chatType    = toInt32(ctx, getProp(ctx, rawMsg, "chatType"), 1);
    rec.peerUid     = toUtf8(isolate, getProp(ctx, rawMsg, "peerUid"));
    rec.peerUin     = toInt64(ctx, getProp(ctx, rawMsg, "peerUin"));
    rec.senderUid   = toUtf8(isolate, getProp(ctx, rawMsg, "senderUid"));
    rec.senderUin   = toInt64(ctx, getProp(ctx, rawMsg, "senderUin"));
    rec.senderName  = toUtf8(isolate, getProp(ctx, rawMsg, "sendNickName"));
    rec.senderCard  = toUtf8(isolate, getProp(ctx, rawMsg, "sendMemberName"));
    rec.senderTitle = toUtf8(isolate, getProp(ctx, rawMsg, "memberSpecialTitle"));
    if (rec.senderTitle.empty()) {
        rec.senderTitle = toUtf8(isolate, getProp(ctx, rawMsg, "specialTitle"));
    }
    rec.senderLevel = toInt32(ctx,
                              getProp(ctx, rawMsg, "sendMemberLevel"),
                              toInt32(ctx,
                                      getProp(ctx, rawMsg, "memberRealLevel"),
                                      toInt32(ctx, getProp(ctx, rawMsg, "memberLevel"), 0)));
    rec.groupName   = toUtf8(isolate, getProp(ctx, rawMsg, "peerName"));

    if (!rec.senderUid.empty() && rec.senderUin > 0) {
        NtStore::instance().recordUidUin(rec.senderUid, rec.senderUin);
    } else if (rec.senderUin == 0 && !rec.senderUid.empty()) {
        rec.senderUin = resolveUinFromKernelSync(isolate, ctx, rec.senderUid);
    }

    if (const auto prof = queryCachedBaseProfileSync(isolate, ctx, rec.senderUid)) {
        rec.senderSex  = prof->sex;
        rec.senderAge  = prof->age;
        rec.senderArea = prof->area;
        if (rec.senderName.empty() && !prof->nickname.empty()) {
            rec.senderName = prof->nickname;
        }
        if (rec.senderLevel == 0 && prof->level > 0) {
            rec.senderLevel = prof->level;
        }
    }

    const bool isGroup = (rec.chatType == static_cast<std::int32_t>(Nt::ChatType::Group));
    if (isGroup) {
        rec.subType = "group";
        if (rec.peerUin > 0) {
            rec.groupId = rec.peerUin;
        } else {
            try {
                rec.groupId = std::stoll(rec.peerUid);
            } catch (...) {}
        }
        if (rec.groupName.empty() && rec.groupId > 0) {
            if (const auto grp = NtStore::instance().getGroup(rec.groupId)) {
                rec.groupName = grp->groupName;
            }
        }
        const auto roleNum = toInt32(ctx, getProp(ctx, rawMsg, "roleType"), 0);
        rec.senderRole     = (roleNum == 4) ? "owner" : (roleNum == 3 ? "admin" : "member");
    } else if (rec.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp)) {
        rec.subType = "temp";
        if (rec.peerUin == 0) {
            rec.peerUin = resolveUinFromKernelSync(isolate, ctx, rec.peerUid);
        }
    } else {
        const auto self = NtStore::instance().getSelfAccount();
        rec.subType     = (self.uin > 0 && rec.senderUin == self.uin) ? "self" : "friend";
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
            const auto fObj     = fVal.As<v8::Object>();
            const auto fileName = toUtf8(isolate, getProp(ctx, fObj, "fileName"));
            const auto filePath = toUtf8(isolate, getProp(ctx, fObj, "filePath"));
            const auto fileUuid = toUtf8(isolate, getProp(ctx, fObj, "fileUuid"));
            const auto md5      = toUtf8(isolate, getProp(ctx, fObj, "fileMd5"));
            const auto sha1     = toUtf8(isolate, getProp(ctx, fObj, "fileSha"));
            const auto size     = toInt64(ctx, getProp(ctx, fObj, "fileSize"));
            const auto bizId    = toInt32(ctx, getProp(ctx, fObj, "fileBizId"), 102);
            NtStore::instance().recordMediaElement(StoredMediaElement{
                    .chatType       = rec.chatType,
                    .peerUid        = rec.peerUid,
                    .msgId          = rec.msgId,
                    .elementId      = elemId,
                    .elementType    = 3,
                    .subElementType = bizId,
                    .fileUuid       = fileUuid,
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
            const auto vidToken = !fileUuid.empty() ? fileUuid : (!fileName.empty() ? fileName : filePath);
            rec.segments.push_back(Nt::toSegment(Nt::VideoSeg{
                    .file     = vidToken,
                    .thumb    = {},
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
            const auto   rObj      = rVal.As<v8::Object>();
            const auto   replyId   = toUtf8(isolate, getProp(ctx, rObj, "replayMsgId"));
            const auto   replySeq  = toInt64(ctx, getProp(ctx, rObj, "replayMsgSeq"));
            const auto   senderUid = toUtf8(isolate, getProp(ctx, rObj, "senderUidStr"));
            const auto   senderUin = toInt64(ctx, getProp(ctx, rObj, "senderUid"));
            std::int32_t shortId   = 0;
            if (!replyId.empty() && replyId != "0") {
                if (const auto s = NtStore::instance().lookupMessageByMsgId(rec.chatType, rec.peerUid, replyId)) {
                    shortId = s->messageId;
                } else if (const auto sRaw = NtStore::instance().lookupMessageByRawMsgId(replyId)) {
                    shortId = sRaw->messageId;
                }
            }
            if (shortId == 0 && replySeq > 0) {
                if (const auto s = NtStore::instance().lookupMessageBySeq(rec.chatType, rec.peerUid, replySeq)) {
                    shortId = s->messageId;
                }
            }
            const auto resolvedSenderUin =
                    senderUin > 0 ? senderUin : resolveUinFromKernelSync(isolate, ctx, senderUid);
            rec.quote = Nt::QuotedMessage{
                    .messageId  = shortId,
                    .msgId      = replyId,
                    .msgSeq     = replySeq,
                    .senderUin  = resolvedSenderUin,
                    .senderUid  = senderUid,
                    .senderName = toUtf8(isolate, getProp(ctx, rObj, "senderNickName")),
                    .timestamp  = toInt64(ctx, getProp(ctx, rObj, "replyMsgTime")),
                    .rawText    = toUtf8(isolate, getProp(ctx, rObj, "sourceMsgText")),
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
                        NtStore::instance().recordForwardResId(resId, rec.messageId);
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
                NtStore::instance().recordForwardResId(resId, rec.messageId);
            }
            Nt::MessageSegment fwdSeg;
            fwdSeg.type = "forward";
            fwdSeg.id   = resId;
            fwdSeg.text = toUtf8(isolate, getProp(ctx, fwObj, "xmlContent"));
            rec.segments.push_back(std::move(fwdSeg));
            rec.rawText += "[合并转发]";
            break;
        }
        case 21: { // structLongMsgElement
            const auto slVal = getProp(ctx, el, "structLongMsgElement");
            if (!slVal->IsObject())
                break;
            const auto slObj = slVal.As<v8::Object>();
            rec.segments.push_back(Nt::toSegment(
                    Nt::XmlSeg{.data = toUtf8(isolate, getProp(ctx, slObj, "xmlContent")), .serviceId = 60}));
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
            .selfUin     = self.uin,
            .selfUid     = self.uid,
    };
}

auto compileOutboundPackets(v8::Isolate*                              isolate,
                            v8::Local<v8::Context>                    ctx,
                            const Nt::Peer&                           peer,
                            const std::span<const Nt::MessageSegment> segments)
        -> Expected<std::vector<v8::Local<v8::Array>>> {
    std::vector<v8::Local<v8::Array>>  packets;
    std::vector<v8::Local<v8::Object>> currentRichText;

    auto flushRichText = [&]() {
        if (!currentRichText.empty()) {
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
            setPropStr(ctx, tObj, "atUid", "all");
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
                try {
                    faceId = std::stoi(*seg.id);
                } catch (...) {}
            }
            const auto fObj = v8::Object::New(isolate);
            setPropInt(ctx, fObj, "faceIndex", faceId);
            setPropStr(ctx, fObj, "faceText", seg.name.value_or(""));
            setPropInt(ctx, fObj, "faceType", seg.subType.value_or(0) == 1 ? 3 : 1);
            currentRichText.push_back(makeBaseElem(isolate, ctx, 6, "faceElement", fObj));
        } else if (seg.type == "marketFace") {
            const auto mfObj = v8::Object::New(isolate);
            setPropInt(ctx, mfObj, "itemType", 6);
            setPropInt(ctx, mfObj, "faceInfo", 1);
            setPropInt(ctx, mfObj, "emojiPackageId", seg.width.value_or(0));
            setPropInt(ctx, mfObj, "subType", 3);
            setPropStr(ctx, mfObj, "faceName", seg.summary.value_or("[商城表情]"));
            setPropStr(ctx, mfObj, "emojiId", seg.id.value_or(""));
            setPropStr(ctx, mfObj, "key", seg.md5.value_or(""));
            setPropInt(ctx, mfObj, "imageWidth", 200);
            setPropInt(ctx, mfObj, "imageHeight", 200);
            currentRichText.push_back(makeBaseElem(isolate, ctx, 11, "marketFaceElement", mfObj));
        } else if (seg.type == "reply") {
            std::string  replyMsgId;
            std::int64_t replyMsgSeq = seg.size.value_or(0);
            std::string  senderUid   = seg.uid.value_or("");
            std::int64_t senderUin   = seg.uin.value_or(0);
            if (seg.id) {
                std::int32_t shortId = 0;
                try {
                    const auto parsed = std::stoll(*seg.id);
                    if (parsed > 0 && parsed <= INT32_MAX) {
                        shortId = static_cast<std::int32_t>(parsed);
                    }
                } catch (...) {}
                if (shortId > 0) {
                    if (const auto stored = NtStore::instance().lookupMessageById(shortId)) {
                        replyMsgId  = stored->msgId;
                        replyMsgSeq = stored->msgSeq;
                        senderUid   = stored->senderUid;
                        senderUin   = stored->senderUin;
                    }
                }
                if (replyMsgId.empty()) {
                    if (const auto storedRaw = NtStore::instance().lookupMessageByRawMsgId(*seg.id)) {
                        replyMsgId  = storedRaw->msgId;
                        replyMsgSeq = storedRaw->msgSeq;
                        senderUid   = storedRaw->senderUid;
                        senderUin   = storedRaw->senderUin;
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
            setPropStr(ctx, rObj, "sourceMsgIdInRecords", replyMsgId);
            setPropStr(ctx, rObj, "sourceMsgText", seg.text.value_or(""));
            setPropStr(ctx, rObj, "senderUid", senderUin > 0 ? std::to_string(senderUin) : "");
            setPropStr(ctx, rObj, "senderUidStr", senderUid);
            currentRichText.insert(currentRichText.begin(), makeBaseElem(isolate, ctx, 7, "replyElement", rObj));
        } else if (seg.type == "image") {
            const auto input = seg.file.value_or(seg.url.value_or(""));
            auto       res   = resolveMediaResource(input, "jpg");
            if (!res) {
                return unexpected(std::move(res).error());
            }
            const auto imgMeta  = inspectImageFile(res->localPath);
            const auto fileName = std::format("{}.{}", res->md5Hex, imgMeta.extension);
            auto ntDest = getNtRichMediaCachePath(isolate, ctx, res->md5Hex, fileName, 2, seg.subType.value_or(0));
            if (ntDest.empty()) {
                ntDest = res->localPath;
            } else {
                (void) copyFileViaWrapperOrFs(isolate, ctx, res->localPath, ntDest);
            }
            const auto pObj = v8::Object::New(isolate);
            setPropStr(ctx, pObj, "md5HexStr", res->md5Hex);
            setPropStr(ctx, pObj, "fileSize", std::to_string(res->fileSize));
            setPropInt(ctx, pObj, "picWidth", imgMeta.width);
            setPropInt(ctx, pObj, "picHeight", imgMeta.height);
            setPropStr(ctx, pObj, "fileName", fileName);
            setPropStr(ctx, pObj, "sourcePath", ntDest.string());
            setPropBool(ctx, pObj, "original", true);
            setPropInt(ctx, pObj, "picType", imgMeta.ntPicType);
            setPropInt(ctx, pObj, "picSubType", seg.subType.value_or(0));
            setPropStr(ctx, pObj, "summary", seg.summary.value_or(""));
            currentRichText.push_back(makeBaseElem(isolate, ctx, 2, "picElement", pObj));
        } else if (seg.type == "record") {
            const auto input = seg.file.value_or(seg.url.value_or(""));
            auto       res   = resolveMediaResource(input, "silk");
            if (!res) {
                return unexpected(std::move(res).error());
            }
            const auto audMeta  = inspectAudioFile(res->localPath);
            const auto fileName = std::format("{}.amr", res->md5Hex);
            auto       ntDest   = getNtRichMediaCachePath(isolate, ctx, res->md5Hex, fileName, 4, 0);
            if (ntDest.empty()) {
                ntDest = res->localPath;
            } else {
                (void) copyFileViaWrapperOrFs(isolate, ctx, res->localPath, ntDest);
            }
            const auto pttObj   = v8::Object::New(isolate);
            const auto duration = seg.duration.value_or(audMeta.durationSeconds);
            setPropStr(ctx, pttObj, "fileName", fileName);
            setPropStr(ctx, pttObj, "filePath", ntDest.string());
            setPropStr(ctx, pttObj, "md5HexStr", res->md5Hex);
            setPropStr(ctx, pttObj, "fileSize", std::to_string(res->fileSize));
            setPropInt(ctx, pttObj, "duration", duration);
            setPropInt(ctx, pttObj, "formatType", audMeta.format == "amr" ? 0 : 1);
            setPropInt(ctx, pttObj, "voiceType", 1);
            setPropInt(ctx, pttObj, "voiceChangeType", seg.subType.value_or(0) == 1 ? 1 : 0);
            setPropBool(ctx, pttObj, "canConvert2Text", true);
            const auto wave = v8::Array::New(isolate, static_cast<int>(audMeta.waveAmplitudes.size()));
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
            auto       ntDest   = getNtRichMediaCachePath(isolate, ctx, res->md5Hex, fileName, 5, 1);
            if (ntDest.empty()) {
                ntDest = res->localPath;
            } else {
                (void) copyFileViaWrapperOrFs(isolate, ctx, res->localPath, ntDest);
            }
            const auto vObj = v8::Object::New(isolate);
            setPropStr(ctx, vObj, "filePath", ntDest.string());
            setPropStr(ctx, vObj, "fileName", fileName);
            setPropStr(ctx, vObj, "videoMd5", res->md5Hex);
            setPropInt(ctx, vObj, "fileTime", seg.duration.value_or(vidMeta.durationSeconds));
            if (const auto w = seg.width.value_or(vidMeta.width); w > 0) {
                setPropInt(ctx, vObj, "thumbWidth", w);
            }
            if (const auto h = seg.height.value_or(vidMeta.height); h > 0) {
                setPropInt(ctx, vObj, "thumbHeight", h);
            }
            setPropStr(ctx, vObj, "fileSize", std::to_string(res->fileSize));
            setPropInt(ctx, vObj, "fileFormat", 2);
            setPropInt(ctx, vObj, "busiType", 0);
            setPropInt(ctx, vObj, "subBusiType", 0);
            pushStandalone(makeBaseElem(isolate, ctx, 5, "videoElement", vObj));
        } else if (seg.type == "file") {
            const auto input = seg.file.value_or(seg.url.value_or(""));
            auto       res   = resolveMediaResource(input, "bin");
            if (!res) {
                return unexpected(std::move(res).error());
            }
            const auto fileName = seg.name.value_or(res->fileName);
            const auto fObj     = v8::Object::New(isolate);
            setPropStr(ctx, fObj, "fileMd5", res->md5Hex);
            setPropStr(ctx, fObj, "fileSha", res->sha1Hex);
            setPropStr(ctx, fObj, "fileName", fileName);
            setPropStr(ctx, fObj, "filePath", res->localPath.string());
            setPropStr(ctx, fObj, "fileSize", std::to_string(res->fileSize));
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
            pushStandalone(makeBaseElem(isolate, ctx, 21, "structLongMsgElement", slObj));
        } else if (seg.type == "json" || seg.type == "location" || seg.type == "music" || seg.type == "contact" ||
                   seg.type == "forward") {
            std::string arkJson;
            if (seg.type == "json") {
                arkJson = seg.text.value_or("{}");
            } else if (seg.type == "location") {
                arkJson = buildLocationArkJson(seg);
            } else if (seg.type == "music") {
                arkJson = buildMusicArkJson(seg);
            } else if (seg.type == "contact") {
                arkJson = buildContactArkJson(seg);
            } else if (seg.type == "forward") {
                if (seg.text && seg.text->starts_with("{")) {
                    arkJson = *seg.text;
                } else {
                    const std::string resId = seg.id.value_or("");
                    nlohmann::json    ark{
                            {"app", "com.tencent.multimsg"},
                            {"config",
                             {{"autosize", 1}, {"forward", 1}, {"round", 1}, {"type", "normal"}, {"width", 300}}},
                            {"desc", "[聊天记录]"},
                            {"meta",
                             {{"detail",
                               {
                                       {"news", nlohmann::json::array({{{"text", "[合并转发消息]"}}})},
                                       {"resid", resId},
                                       {"source", "聊天记录"},
                                       {"summary", seg.summary.value_or("查看转发消息")},
                                       {"uniseq", resId},
                               }}}},
                            {"prompt", seg.text.value_or("[聊天记录]")},
                            {"ver", "0.0.0.5"},
                            {"view", "contact"},
                    };
                    arkJson = ark.dump();
                }
            }
            const auto aObj = v8::Object::New(isolate);
            setPropStr(ctx, aObj, "bytesData", arkJson);
            pushStandalone(makeBaseElem(isolate, ctx, 10, "arkElement", aObj));
        }
        (void) peer;
        (void) &isStandaloneSegmentType;
    }

    flushRichText();
    return packets;
}

} // namespace CloverNT::Core::NtEngine::Codec
