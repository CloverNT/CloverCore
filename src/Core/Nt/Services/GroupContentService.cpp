#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto uriEncodeComponent(const std::string_view input) -> std::string {
        static constexpr char kHex[] = "0123456789ABCDEF";
        std::string           out;
        out.reserve(input.size() * 3 / 2 + 8);
        for (const unsigned char c: input) {
            const bool unescaped = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                   c == '-' || c == '_' || c == '.' || c == '!' || c == '~' || c == '*' ||
                                   c == '\'' || c == '(' || c == ')';
            if (unescaped) {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('%');
                out.push_back(kHex[(c >> 4) & 0x0F]);
                out.push_back(kHex[c & 0x0F]);
            }
        }
        return out;
    }

    struct ParsedGroupFlag {
        std::int64_t groupId{};
        std::string  seq;
        int          type{};
        bool         doubt{false};
        bool         valid{false};
    };

    [[nodiscard]] auto parseGroupRequestFlag(const std::string_view flag) -> ParsedGroupFlag {
        ParsedGroupFlag out{};
        if (!flag.starts_with("group:")) {
            return out;
        }
        const auto rest = flag.substr(6);
        const auto p1   = rest.find(':');
        if (p1 == std::string_view::npos) {
            return out;
        }
        const auto p2 = rest.find(':', p1 + 1);
        if (p2 == std::string_view::npos) {
            return out;
        }
        const auto gidSv = rest.substr(0, p1);
        if (std::from_chars(gidSv.data(), gidSv.data() + gidSv.size(), out.groupId).ec != std::errc{} ||
            out.groupId <= 0) {
            return out;
        }
        out.seq       = std::string{rest.substr(p1 + 1, p2 - (p1 + 1))};
        const auto p3 = rest.find(':', p2 + 1);
        const auto typeSv = p3 == std::string_view::npos ? rest.substr(p2 + 1) : rest.substr(p2 + 1, p3 - (p2 + 1));
        if (std::from_chars(typeSv.data(), typeSv.data() + typeSv.size(), out.type).ec != std::errc{} ||
            out.type <= 0 || out.seq.empty()) {
            return out;
        }
        if (p3 != std::string_view::npos) {
            const auto doubtSv = rest.substr(p3 + 1);
            out.doubt          = (doubtSv == "1" || doubtSv == "true");
        }
        out.valid = true;
        return out;
    }

    [[nodiscard]] auto parseJsonInt64(const nlohmann::json& j, const char* key) -> std::int64_t {
        if (!j.is_object() || !j.contains(key)) {
            return 0;
        }
        const auto& v = j[key];
        if (v.is_number_integer()) {
            return v.get<std::int64_t>();
        }
        if (v.is_string()) {
            const auto   s       = v.get<std::string>();
            std::int64_t parsed  = 0;
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
            if (ec == std::errc{} && ptr == s.data() + s.size()) {
                return parsed;
            }
        }
        return 0;
    }

    [[nodiscard]] auto parseHonorMemberJson(const nlohmann::json& item) -> std::optional<Nt::GroupHonorMember> {
        if (!item.is_object()) {
            return std::nullopt;
        }
        const auto uin = parseJsonInt64(item, "uin");
        if (uin <= 0) {
            return std::nullopt;
        }
        auto nick = item.value("nick", std::string{});
        if (nick.empty()) {
            nick = item.value("name", std::string{});
        }
        auto avatar = item.value("avatar", std::string{});
        if (avatar.empty()) {
            avatar = formatUserAvatarUrl(uin);
        }
        auto desc = item.value("desc", std::string{});
        if (desc.empty()) {
            desc = item.value("description", std::string{});
        }
        const auto dayCount = static_cast<std::int32_t>(
                parseJsonInt64(item, "day_count") != 0 ? parseJsonInt64(item, "day_count")
                                                       : parseJsonInt64(item, "dayCount"));
        return Nt::GroupHonorMember{
                .uin         = uin,
                .nickname    = std::move(nick),
                .avatarUrl   = std::move(avatar),
                .description = std::move(desc),
                .dayCount    = dayCount,
        };
    }

} // namespace

auto NtEngineServiceBackend::getGroupAnnouncements(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto psKeyRes = co_await getPskey("qun.qq.com");
    if (!psKeyRes) {
        co_return unexpected(psKeyRes.error());
    }
    if (psKeyRes->empty()) {
        co_return unexpected(makeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "Empty qun.qq.com p_skey for group bulletin"));
    }

    co_return co_await NtSessionBridge::instance().runAsync<std::vector<Nt::GroupAnnouncementInfo>>(
            [groupId, psKey = std::move(*psKeyRes)](
                    v8::Isolate*                                                  iso,
                    const v8::Local<v8::Context>                                  ctx,
                    const Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitGroupAnnouncements(iso, ctx, groupId, 8000);

                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "startIndex", -1);
                setPropInt(ctx, req, "num", 20);
                setPropInt(ctx, req, "needInstructionsForJoinGroup", 1);
                setPropInt(ctx, req, "needPublisherInfo", 1);
                v8::Local<v8::Value> listArgs[4] = {
                        v8Str(iso, std::to_string(groupId)),
                        v8Str(iso, psKey),
                        v8Str(iso, ""),
                        req,
                };
                const auto res = callMethod(ctx, grpSvc, "getGroupBulletinList", listArgs);
                if (!res) {
                    NtEventRouter::instance().cancelGroupAnnouncements(groupId, res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, groupId, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                        const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getGroupBulletinList"); !ok) {
                                NtEventRouter::instance().cancelGroupAnnouncements(groupId, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<Nt::GroupAnnouncementInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [groupId, p](const std::string& errStr) mutable {
                            const auto err = makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelGroupAnnouncements(groupId, err);
                            p.reject(err);
                        });
            });
}

auto NtEngineServiceBackend::sendGroupAnnouncement(const std::int64_t groupId,
                                                   std::string        content,
                                                   std::string        imageFile,
                                                   const bool         pinned) -> Async::Future<std::string> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto psKeyRes = co_await getPskey("qun.qq.com");
    if (!psKeyRes) {
        co_return unexpected(psKeyRes.error());
    }
    if (psKeyRes->empty()) {
        co_return unexpected(makeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "Empty qun.qq.com p_skey for group bulletin"));
    }
    const auto& psKey = *psKeyRes;

    std::string  picId;
    std::int32_t picW = 0;
    std::int32_t picH = 0;
    if (!imageFile.empty()) {
        auto resolved = resolveMediaResource(imageFile, "jpg");
        if (!resolved) {
            co_return unexpected(resolved.error());
        }
        const auto localPath = pathToUtf8(resolved->localPath);
        auto       uploaded  = co_await callKernel<std::tuple<std::string, std::int32_t, std::int32_t>>(
                "GroupService",
                "uploadGroupBulletinPic",
                [groupId, psKey, localPath](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8Str(iso, psKey));
                    args.emplace_back(v8Str(iso, localPath));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        if (const auto pi = getProp(c, v.As<v8::Object>(), "picInfo"); pi->IsObject()) {
                            const auto pObj = pi.As<v8::Object>();
                            return std::make_tuple(toUtf8(iso, getProp(c, pObj, "id")),
                                                   toInt32(c, getProp(c, pObj, "width")),
                                                   toInt32(c, getProp(c, pObj, "height")));
                        }
                    }
                    return std::make_tuple(std::string{}, 0, 0);
                });
        if (!uploaded) {
            co_return unexpected(uploaded.error());
        }
        std::tie(picId, picW, picH) = *uploaded;
        if (picId.empty()) {
            co_return unexpected(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "uploadGroupBulletinPic returned empty picInfo.id"));
        }
    }

    const auto encodedText = uriEncodeComponent(content);
    auto       pubRes      = co_await callKernelVoid(
            "GroupService",
            "publishGroupBulletin",
            [groupId, psKey, encodedText, pinned, picId = std::move(picId), picW, picH](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto info = v8::Object::New(iso);
                setPropStr(ctx, info, "text", encodedText);
                setPropStr(ctx, info, "oldFeedsId", "");
                setPropInt(ctx, info, "pinned", pinned ? 1 : 0);
                setPropInt(ctx, info, "confirmRequired", 0);
                if (!picId.empty()) {
                    const auto picObj = v8::Object::New(iso);
                    setPropStr(ctx, picObj, "id", picId);
                    setPropInt(ctx, picObj, "width", picW);
                    setPropInt(ctx, picObj, "height", picH);
                    setProp(ctx, info, "picInfo", picObj);
                }
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
                args.emplace_back(v8Str(iso, psKey));
                args.emplace_back(info);
            });
    if (!pubRes) {
        co_return unexpected(pubRes.error());
    }

    if (auto feeds = co_await getGroupAnnouncements(groupId); feeds && !feeds->empty()) {
        const auto               selfUin = NtStore::instance().getSelfAccount().uin;
        const Nt::GroupAnnouncementInfo* best    = nullptr;
        for (const auto& f: *feeds) {
            if (selfUin > 0 && f.senderUin != 0 && f.senderUin != selfUin) {
                continue;
            }
            if (best == nullptr || f.publishTime > best->publishTime) {
                best = &f;
            }
        }
        if (best != nullptr && !best->noticeId.empty()) {
            co_return best->noticeId;
        }
        co_return (*feeds)[0].noticeId;
    }
    co_return std::string{};
}

auto NtEngineServiceBackend::deleteGroupAnnouncement(const std::int64_t groupId, std::string noticeId)
        -> Async::Future<void> {
    if (groupId <= 0 || noticeId.empty()) {
        throw std::runtime_error("Invalid groupId or noticeId for deleteGroupAnnouncement");
    }
    auto psKeyRes = co_await getPskey("qun.qq.com");
    if (!psKeyRes) {
        throw std::runtime_error(psKeyRes.error().message);
    }
    if (psKeyRes->empty()) {
        throw std::runtime_error("Empty qun.qq.com p_skey for deleteGroupAnnouncement");
    }
    if (auto r = co_await callKernelVoid(
                "GroupService",
                "deleteGroupBulletin",
                [groupId, psKey = std::move(*psKeyRes), noticeId = std::move(noticeId)](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, std::to_string(groupId)));
                    args.emplace_back(v8Str(iso, psKey));
                    args.emplace_back(v8Str(iso, noticeId));
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::getGroupEssenceMessages(const std::int64_t groupId)
        -> Async::Future<std::vector<Nt::GroupEssenceMessage>> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }

    auto credsRes = co_await getWebCredentials("qun.qq.com");
    if (!credsRes) {
        co_return unexpected(credsRes.error());
    }

    const auto parseJsonInt64 = [](const nlohmann::json& obj, const char* key) -> std::int64_t {
        if (!obj.contains(key)) {
            return 0;
        }
        const auto& v = obj[key];
        if (v.is_number_integer()) {
            return v.get<std::int64_t>();
        }
        if (v.is_string()) {
            const auto&  s       = v.get_ref<const std::string&>();
            std::int64_t parsed  = 0;
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
            if (ec == std::errc{} && ptr == s.data() + s.size()) {
                return parsed;
            }
        }
        return 0;
    };

    std::vector<Nt::GroupEssenceMessage> items;
    const auto                           grpCode = std::to_string(groupId);

    for (std::int32_t pageStart = 0; pageStart < 20; ++pageStart) {
        const auto url = std::format(
                "https://qun.qq.com/cgi-bin/group_digest/digest_list?bkn={}&group_code={}&page_start={}&page_limit=50",
                credsRes->bkn,
                groupId,
                pageStart);
        auto jsonTextRes = co_await NtSessionBridge::instance().runAsync<std::string>(
                [url, cookies = credsRes->cookies](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                    static constexpr auto kFetchDigestSrc =
                            "(async function(url, cookies) {\n"
                            "  if (typeof globalThis.fetch !== 'function') throw new Error('globalThis.fetch unavailable');\n"
                            "  const res = await globalThis.fetch(url, { headers: { Cookie: cookies, 'X-CROSS-ORIGIN': 'fetch' } });\n"
                            "  if (!res.ok) throw new Error('HTTP ' + res.status);\n"
                            "  return await res.text();\n"
                            "})";
                    v8::Local<v8::Script> script;
                    v8::Local<v8::Value>  fnVal;
                    if (!v8::Script::Compile(ctx, v8Str(iso, kFetchDigestSrc)).ToLocal(&script) ||
                        !script->Run(ctx).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                        p.reject(makeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "Failed to compile digest_list helper"));
                        return;
                    }
                    v8::Local<v8::Value> args[2] = {v8Str(iso, url), v8Str(iso, cookies)};
                    v8::Local<v8::Value> promVal;
                    if (!fnVal.As<v8::Function>()->Call(ctx, ctx->Global(), 2, args).ToLocal(&promVal)) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to fetch digest_list"));
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            promVal,
                            [iso, p](const v8::Local<v8::Context>, const v8::Local<v8::Value> v) mutable {
                                p.resolve(toUtf8(iso, v));
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                });
        if (!jsonTextRes) {
            if (pageStart == 0) {
                co_return unexpected(jsonTextRes.error());
            }
            break;
        }
        const auto parsed = nlohmann::json::parse(*jsonTextRes, nullptr, false);
        if (!parsed.is_object()) {
            if (pageStart == 0) {
                co_return unexpected(makeError(
                        ErrorCategory::General, CommonErrorCode::ParseFailed, "Invalid JSON from digest_list"));
            }
            break;
        }
        if (const auto retcode = parsed.value("retcode", -1); retcode != 0) {
            if (pageStart == 0) {
                const auto msg = parsed.value("retmsg", std::string{});
                co_return unexpected(makeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               std::format("digest_list failed (retcode={}): {}", retcode, msg)));
            }
            break;
        }
        if (!parsed.contains("data") || !parsed["data"].is_object()) {
            break;
        }
        const auto& data  = parsed["data"];
        const bool  isEnd = data.value("is_end", true);
        if (!data.contains("msg_list") || !data["msg_list"].is_array() || data["msg_list"].empty()) {
            break;
        }
        for (const auto& item: data["msg_list"]) {
            if (!item.is_object()) {
                continue;
            }
            const auto  msgSeq = parseJsonInt64(item, "msg_seq");
            std::string summary;
            if (item.contains("msg_content") && item["msg_content"].is_array()) {
                for (const auto& segObj: item["msg_content"]) {
                    if (!segObj.is_object()) {
                        continue;
                    }
                    auto seg = segObj.value("text", std::string{});
                    if (seg.empty()) {
                        seg = segObj.value("face_text", std::string{});
                    }
                    if (seg.empty()) {
                        if (!segObj.value("image_url", std::string{}).empty()) {
                            seg = "[图片]";
                        } else if (const auto fn = segObj.value("file_name", std::string{}); !fn.empty()) {
                            seg = "[文件]" + fn;
                        } else {
                            seg = segObj.value("title", std::string{});
                        }
                    }
                    summary += seg;
                }
            }
            std::int32_t shortId = 0;
            std::string  msgId;
            if (msgSeq > 0) {
                if (const auto stored = NtStore::instance().lookupMessageBySeq(2, grpCode, msgSeq)) {
                    shortId = stored->messageId;
                    msgId   = stored->msgId;
                }
            }
            items.push_back(Nt::GroupEssenceMessage{
                    .groupId        = groupId,
                    .messageId      = shortId,
                    .msgId          = std::move(msgId),
                    .msgSeq         = msgSeq,
                    .msgRandom      = parseJsonInt64(item, "msg_random"),
                    .senderUin      = parseJsonInt64(item, "sender_uin"),
                    .senderName     = item.value("sender_nick", std::string{}),
                    .operatorUin    = parseJsonInt64(item, "add_digest_uin"),
                    .operatorName   = item.value("add_digest_nick", std::string{}),
                    .addTime        = parseJsonInt64(item, "add_digest_time"),
                    .contentSummary = std::move(summary),
            });
        }
        if (isEnd) {
            break;
        }
    }
    co_return items;
}

auto NtEngineServiceBackend::setGroupEssenceMessage(const std::int64_t groupId,
                                                    const std::int32_t messageId,
                                                    const bool         add) -> Async::Future<void> {
    if (groupId <= 0 || messageId <= 0) {
        throw std::runtime_error("Invalid groupId or messageId for setGroupEssenceMessage");
    }
    std::int64_t msgSeq    = 0;
    std::int64_t msgRandom = 0;

    if (const auto stored = NtStore::instance().lookupMessageById(messageId)) {
        msgSeq    = stored->msgSeq;
        msgRandom = stored->msgRandom;
        if ((msgSeq == 0 || msgRandom == 0) && !stored->msgId.empty()) {
            if (auto rec = co_await getMessage(Nt::Peer{.chatType = stored->chatType, .peerUid = stored->peerUid},
                                               stored->msgId);
                rec && *rec) {
                msgSeq    = (*rec)->msgSeq;
                msgRandom = (*rec)->msgRandom;
            }
        }
    }
    if (msgSeq == 0 && !add) {
        if (auto essList = co_await getGroupEssenceMessages(groupId); essList) {
            for (const auto& e: *essList) {
                if (e.messageId == messageId) {
                    msgSeq    = e.msgSeq;
                    msgRandom = e.msgRandom;
                    break;
                }
            }
        }
    }
    if (msgSeq == 0) {
        throw std::runtime_error(std::format("messageId {} not found for group {}", messageId, groupId));
    }

    auto callRes = co_await callKernelVoid("GroupService",
                                           add ? "addGroupEssence" : "removeGroupEssence",
                                           [groupId, msgSeq, msgRandom](v8::Isolate*                       iso,
                                                                        const v8::Local<v8::Context>       ctx,
                                                                        std::vector<v8::Local<v8::Value>>& args) {
                                               const auto param = v8::Object::New(iso);
                                               setPropStr(ctx, param, "groupCode", std::to_string(groupId));
                                               setPropInt(ctx, param, "msgSeq", msgSeq);
                                               setPropInt(ctx, param, "msgRandom", msgRandom);
                                               args.emplace_back(param);
                                           });
    if (!callRes) {
        throw std::runtime_error(callRes.error().message);
    }
}

auto NtEngineServiceBackend::getGroupHonorInfo(const std::int64_t groupId, std::string type)
        -> Async::Future<Nt::GroupHonorInfo> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }

    std::vector<int> honorTypes;
    if (type.empty() || type == "all") {
        honorTypes = {1, 2, 3, 6, 7};
    } else if (type == "talkative") {
        honorTypes = {1};
    } else if (type == "performer") {
        honorTypes = {2};
    } else if (type == "legend") {
        honorTypes = {3};
    } else if (type == "strong_newbie") {
        honorTypes = {6};
    } else if (type == "emotion") {
        honorTypes = {7};
    } else {
        co_return unexpected(makeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Unknown group honor type: " + type));
    }

    auto credsRes = co_await getWebCredentials("qun.qq.com");
    if (!credsRes) {
        co_return unexpected(credsRes.error());
    }

    Nt::GroupHonorInfo info{};
    info.groupId = groupId;

    for (const int t: honorTypes) {
        const auto url = std::format("https://qun.qq.com/interactive/honorlist?gc={}&type={}", groupId, t);
        auto       jsonTextRes = co_await NtSessionBridge::instance().runAsync<std::string>(
                [url, cookies = credsRes->cookies](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                    static constexpr auto kFetchHonorSrc =
                            "(async function(url, cookies) {\n"
                            "  if (typeof globalThis.fetch !== 'function') throw new Error('globalThis.fetch unavailable');\n"
                            "  const res = await globalThis.fetch(url, { headers: { Cookie: cookies } });\n"
                            "  if (!res.ok) throw new Error('HTTP ' + res.status);\n"
                            "  const html = await res.text();\n"
                            "  const m = /window\\.__INITIAL_STATE__\\s*=\\s*(\\{[\\s\\S]*?\\});\\s*<\\/script>/.exec(html)\n"
                            "         || /__SSR_DATA__\\s*=\\s*(\\{[\\s\\S]*?\\});\\s*<\\/script>/.exec(html);\n"
                            "  return m ? m[1] : html;\n"
                            "})";
                    v8::Local<v8::Script> script;
                    v8::Local<v8::Value>  fnVal;
                    if (!v8::Script::Compile(ctx, v8Str(iso, kFetchHonorSrc)).ToLocal(&script) ||
                        !script->Run(ctx).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to compile honor helper"));
                        return;
                    }
                    v8::Local<v8::Value> args[2] = {v8Str(iso, url), v8Str(iso, cookies)};
                    v8::Local<v8::Value> promVal;
                    if (!fnVal.As<v8::Function>()->Call(ctx, ctx->Global(), 2, args).ToLocal(&promVal)) {
                        p.reject(makeError(
                                ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to fetch honor list"));
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            promVal,
                            [iso, p](const v8::Local<v8::Context>, const v8::Local<v8::Value> v) mutable {
                                p.resolve(toUtf8(iso, v));
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                });
        if (!jsonTextRes) {
            co_return unexpected(jsonTextRes.error());
        }
        const auto parsed = nlohmann::json::parse(*jsonTextRes, nullptr, false);
        if (!parsed.is_object()) {
            continue;
        }
        const auto& data = (parsed.contains("data") && parsed["data"].is_object()) ? parsed["data"] : parsed;

        auto appendArray = [](const nlohmann::json& obj, const char* key, std::vector<Nt::GroupHonorMember>& dst) {
            if (!obj.contains(key) || !obj[key].is_array()) {
                return;
            }
            for (const auto& entry: obj[key]) {
                if (auto mem = parseHonorMemberJson(entry)) {
                    dst.push_back(std::move(*mem));
                }
            }
        };

        if (t == 1) {
            if (data.contains("current_talkative")) {
                if (auto cur = parseHonorMemberJson(data["current_talkative"])) {
                    info.currentTalkative = std::move(*cur);
                }
            }
            appendArray(data, "talkative_list", info.talkativeList);
        } else if (t == 2) {
            appendArray(data, "actor_list", info.performerList);
            if (info.performerList.empty()) {
                appendArray(data, "performer_list", info.performerList);
            }
        } else if (t == 3) {
            appendArray(data, "legend_list", info.legendList);
        } else if (t == 6) {
            appendArray(data, "strong_newbie_list", info.strongNewbieList);
        } else if (t == 7) {
            appendArray(data, "emotion_list", info.emotionList);
        }
    }

    co_return info;
}

auto NtEngineServiceBackend::groupSignIn(const std::int64_t groupId) -> Async::Future<void> {
    if (groupId <= 0) {
        throw std::runtime_error("Invalid groupId for groupSignIn");
    }
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await getSelfInfo();
        if (!selfRes || selfRes->uin <= 0) {
            throw std::runtime_error("Self UIN unavailable for groupSignIn");
        }
        self = *selfRes;
    }
    const auto env = Host::environment();
    if (auto res = co_await PacketFallback::groupSignIn0xeb7_1(self.uin, groupId, env.qqVersion); !res) {
        throw std::runtime_error(res.error().message);
    }
}

auto NtEngineServiceBackend::requestJoinGroup(const std::int64_t groupId, std::string comment) -> Async::Future<void> {
    if (groupId <= 0) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    return callKernelVoid("GroupService",
                          "reqToJoinGroup",
                          [groupId, comment = std::move(comment)](v8::Isolate*                       iso,
                                                                  const v8::Local<v8::Context>       ctx,
                                                                  std::vector<v8::Local<v8::Value>>& args) {
                              const auto reqInfo = v8::Object::New(iso);
                              setPropStr(ctx, reqInfo, "groupCode", std::to_string(groupId));
                              setPropStr(ctx, reqInfo, "applyMsg", comment);
                              setPropStr(ctx, reqInfo, "auth", "");
                              setPropInt(ctx, reqInfo, "sourceId", 30010);
                              setPropInt(ctx, reqInfo, "sourceSubId", 3);
                              setProp(ctx, reqInfo, "richMsg", makeV8Uint8Array(iso, {}));
                              setPropStr(ctx, reqInfo, "token", "");
                              setPropStr(ctx, reqInfo, "noVerifyAuth", "");
                              setProp(ctx, reqInfo, "transInfo", makeV8Uint8Array(iso, {}));
                              args.emplace_back(reqInfo);
                          });
}

auto NtEngineServiceBackend::getGroupShareCardArkJson(const std::int64_t groupId) -> Async::Future<std::string> {
    if (groupId <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto ark = co_await callKernel<std::string>(
            "GroupService",
            "getGroupRecommendContactArkJson",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? toUtf8(iso, getProp(c, v.As<v8::Object>(), "arkJson")) : std::string{};
            });
    if (!ark) {
        co_return unexpected(ark.error());
    }
    co_return std::move(*ark);
}

auto NtEngineServiceBackend::getGroupPendingRequests() -> Async::Future<std::vector<Nt::GroupRequestInfo>> {
    auto fetchScreen = [](const bool doubt) -> Async::Future<int> {
        return callKernel<int>(
                "GroupService",
                "getSingleScreenNotifiesV2",
                [doubt](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, doubt));
                    args.emplace_back(v8Str(iso, ""));
                    args.emplace_back(v8::Integer::New(iso, 50));
                    args.emplace_back(v8::Integer::New(iso, 0));
                },
                [doubt](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        const auto notifies = getProp(c, v.As<v8::Object>(), "notifies");
                        if (notifies->IsArray()) {
                            const auto arr = notifies.As<v8::Array>();
                            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                v8::Local<v8::Value> nv;
                                if (!arr->Get(c, i).ToLocal(&nv) || !nv->IsObject()) {
                                    continue;
                                }
                                const auto n      = nv.As<v8::Object>();
                                const auto seq    = toUtf8(iso, getProp(c, n, "seq"));
                                const int  type   = toInt32(c, getProp(c, n, "type"));
                                const int  status = toInt32(c, getProp(c, n, "status"));
                                if (type != 1 && type != 5 && type != 7 && type != 17) {
                                    continue;
                                }
                                std::int64_t groupId = 0;
                                std::string  groupName;
                                if (const auto grp = getProp(c, n, "group"); grp->IsObject()) {
                                    const auto gObj    = grp.As<v8::Object>();
                                    const auto grpCode = toUtf8(iso, getProp(c, gObj, "groupCode"));
                                    (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), groupId);
                                    groupName = toUtf8(iso, getProp(c, gObj, "groupName"));
                                }
                                std::string u1Uid, u1Nick, u2Uid, u2Nick, actUid;
                                if (const auto u1 = getProp(c, n, "user1"); u1->IsObject()) {
                                    u1Uid  = toUtf8(iso, getProp(c, u1.As<v8::Object>(), "uid"));
                                    u1Nick = toUtf8(iso, getProp(c, u1.As<v8::Object>(), "nickName"));
                                }
                                if (const auto u2 = getProp(c, n, "user2"); u2->IsObject()) {
                                    u2Uid  = toUtf8(iso, getProp(c, u2.As<v8::Object>(), "uid"));
                                    u2Nick = toUtf8(iso, getProp(c, u2.As<v8::Object>(), "nickName"));
                                }
                                if (const auto act = getProp(c, n, "actionUser"); act->IsObject()) {
                                    actUid = toUtf8(iso, getProp(c, act.As<v8::Object>(), "uid"));
                                }
                                auto ts = toInt64(c, getProp(c, n, "actionTime"), 0);
                                if (ts <= 0 && !seq.empty()) {
                                    if (std::int64_t seqVal = 0;
                                        std::from_chars(seq.data(), seq.data() + seq.size(), seqVal).ec == std::errc{} &&
                                        seqVal > 0) {
                                        ts = seqVal > 10'000'000'000'000LL ? (seqVal / 1'000'000LL)
                                           : seqVal > 10'000'000'000LL     ? (seqVal / 1'000LL)
                                                                           : seqVal;
                                    }
                                }
                                NtStore::instance().upsertGroupRequest(Nt::GroupRequestInfo{
                                        .flag          = std::format("group:{}:{}:{}:{}", groupId, seq, type, doubt ? 1 : 0),
                                        .seq           = seq,
                                        .groupId       = groupId,
                                        .groupName     = std::move(groupName),
                                        .subType       = type == 7 || type == 17 ? "add" : "invite",
                                        .initiatorUid  = u1Uid,
                                        .initiatorUin  = resolveUinFromKernelSync(iso, c, u1Uid),
                                        .initiatorName = std::move(u1Nick),
                                        .invitorUid    = u2Uid,
                                        .invitorUin    = resolveUinFromKernelSync(iso, c, u2Uid),
                                        .invitorName   = std::move(u2Nick),
                                        .actorUin      = resolveUinFromKernelSync(iso, c, actUid),
                                        .comment       = toUtf8(iso, getProp(c, n, "postscript")),
                                        .timestamp     = ts,
                                        .state         = status,
                                });
                            }
                        }
                    }
                    return 0;
                });
    };

    auto normalRes = co_await fetchScreen(false);
    if (!normalRes) {
        co_return unexpected(normalRes.error());
    }
    (void) co_await fetchScreen(true);

    std::vector<Nt::GroupRequestInfo> pending;
    std::vector<std::string>          missingUids;
    for (auto& r: NtStore::instance().listGroupRequests()) {
        if (r.state != 1) { // GroupNotifyMsgStatus.kUnhandle == 1
            continue;
        }
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
        if (r.invitorUin == 0 && !r.invitorUid.empty()) {
            missingUids.push_back(r.invitorUid);
        }
        pending.push_back(std::move(r));
    }

    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
            for (auto& r: pending) {
                bool changed = false;
                if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
                    if (const auto it = uinMap->find(r.initiatorUid); it != uinMap->end() && it->second > 0) {
                        r.initiatorUin = it->second;
                        changed        = true;
                    }
                }
                if (r.invitorUin == 0 && !r.invitorUid.empty()) {
                    if (const auto it = uinMap->find(r.invitorUid); it != uinMap->end() && it->second > 0) {
                        r.invitorUin = it->second;
                        changed      = true;
                    }
                }
                if (changed) {
                    NtStore::instance().upsertGroupRequest(r);
                }
            }
        }
    }
    co_return pending;
}

auto NtEngineServiceBackend::handleGroupRequest(const std::string flag, const bool approve, std::string reason)
        -> Async::Future<void> {
    const auto stored     = NtStore::instance().getGroupRequest(flag);
    const auto parsedFlag = parseGroupRequestFlag(flag);
    if (!stored && !parsedFlag.valid) {
        throw std::runtime_error("group request flag not found: " + flag);
    }

    const std::int64_t groupId    = stored ? stored->groupId : parsedFlag.groupId;
    const std::string  seq        = stored ? stored->seq : parsedFlag.seq;
    const int          notifyType = parsedFlag.valid ? parsedFlag.type
                                                     : (stored && stored->subType == "add" ? 7 : 5);
    const bool         doubt      = parsedFlag.valid ? parsedFlag.doubt : false;

    auto ok = co_await callKernelVoid("GroupService",
                                      "operateSysNotify",
                                      [groupId, seq, notifyType, doubt, approve, reason = std::move(reason)](
                                              v8::Isolate*                       iso,
                                              const v8::Local<v8::Context>       ctx,
                                              std::vector<v8::Local<v8::Value>>& args) {
                                          const auto targetMsg = v8::Object::New(iso);
                                          setPropStr(ctx, targetMsg, "seq", seq);
                                          setPropInt(ctx, targetMsg, "type", notifyType);
                                          setPropStr(ctx, targetMsg, "groupCode", std::to_string(groupId));
                                          setPropStr(ctx, targetMsg, "postscript", reason);
                                          setPropBool(ctx, targetMsg, "setBlackList", false);
                                          setPropStr(ctx, targetMsg, "operateData", "");
                                          setProp(ctx, targetMsg, "operateTransInfo", makeV8Uint8Array(iso, {}));

                                          const auto msg = v8::Object::New(iso);
                                          setPropInt(ctx, msg, "operateType", approve ? 1 : 2);
                                          setProp(ctx, msg, "targetMsg", targetMsg);
                                          setPropInt(ctx, msg, "operateSource", 2);

                                          args.emplace_back(v8::Boolean::New(iso, doubt));
                                          args.emplace_back(msg);
                                      });
    if (!ok) {
        throw std::runtime_error(ok.error().message);
    }
    if (stored) {
        auto updated  = *stored;
        updated.state = approve ? 2 : 3;
        NtStore::instance().upsertGroupRequest(std::move(updated));
    }
    co_return;
}

} // namespace CloverNT::Core::NtEngine
