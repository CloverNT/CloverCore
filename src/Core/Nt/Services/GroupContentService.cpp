#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Core/Utils/HttpClient.hpp>
#include <CloverNT/Nt/Services/GroupService.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] auto UriEncodeComponent(const std::string_view input) -> std::string {
        static constexpr char kHex[] = "0123456789ABCDEF";
        std::string           out;
        out.reserve(input.size() * 3 / 2 + 8);
        for (const unsigned char c: input) {
            const bool unescaped = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                   c == '-' || c == '_' || c == '.' || c == '!' || c == '~' || c == '*' || c == '\'' ||
                                   c == '(' || c == ')';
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

    [[nodiscard]] auto ParseGroupRequestFlag(const std::string_view flag) -> ParsedGroupFlag {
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
        out.seq           = std::string{rest.substr(p1 + 1, p2 - (p1 + 1))};
        const auto p3     = rest.find(':', p2 + 1);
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

    [[nodiscard]] auto ExtractHonorStateJson(const std::string_view html) -> std::string_view {
        for (const std::string_view marker: {"window.__INITIAL_STATE__", "__SSR_DATA__"}) {
            const auto pos = html.find(marker);
            if (pos == std::string_view::npos) {
                continue;
            }
            const auto eqPos = html.find('=', pos + marker.size());
            if (eqPos == std::string_view::npos) {
                continue;
            }
            const auto bracePos = html.find('{', eqPos + 1);
            if (bracePos == std::string_view::npos) {
                continue;
            }
            const auto scriptEnd = html.find("</script>", bracePos);
            if (scriptEnd == std::string_view::npos) {
                continue;
            }
            std::size_t end = scriptEnd;
            while (end > bracePos && (html[end - 1] == ' ' || html[end - 1] == '\t' || html[end - 1] == '\r' ||
                                      html[end - 1] == '\n' || html[end - 1] == ';')) {
                --end;
            }
            if (end > bracePos && html[end - 1] == '}') {
                return html.substr(bracePos, end - bracePos);
            }
        }
        return html;
    }

    [[nodiscard]] auto ParseHonorMemberJson(const nlohmann::json& item) -> std::optional<GroupHonorMember> {
        if (!item.is_object()) {
            return std::nullopt;
        }
        const auto uin = ParseJsonInt64(item, "uin");
        if (uin <= 0) {
            return std::nullopt;
        }
        auto nick = item.value("nick", std::string{});
        if (nick.empty()) {
            nick = item.value("name", std::string{});
        }
        auto avatar = item.value("avatar", std::string{});
        if (avatar.empty()) {
            avatar = FormatUserAvatarUrl(uin);
        }
        auto desc = item.value("desc", std::string{});
        if (desc.empty()) {
            desc = item.value("description", std::string{});
        }
        const auto dayCountRaw = ParseJsonInt64(item, "day_count");
        const auto dayCount =
                static_cast<std::int32_t>(dayCountRaw != 0 ? dayCountRaw : ParseJsonInt64(item, "dayCount"));
        return GroupHonorMember{
                .uin         = uin,
                .nickname    = std::move(nick),
                .avatarUrl   = std::move(avatar),
                .description = std::move(desc),
                .dayCount    = dayCount,
        };
    }

    [[nodiscard]] auto SetGroupEssenceMessageBySeqImpl(const std::int64_t groupId,
                                                       const std::int64_t msgSeq,
                                                       const std::int64_t msgRandom,
                                                       const bool         add) -> Async::Future<> {
        if (groupId <= 0 || msgSeq <= 0) {
            co_return Unexpected(ErrorCategory::Nt,
                                 CommonErrorCode::InvalidArgument,
                                 "Invalid groupId or msgSeq for setGroupEssenceMessage");
        }
        co_return co_await CallKernelVoid("GroupService",
                                          add ? "addGroupEssence" : "removeGroupEssence",
                                          [groupId, msgSeq, msgRandom](v8::Isolate*                       iso,
                                                                       const v8::Local<v8::Context>       ctx,
                                                                       std::vector<v8::Local<v8::Value>>& args) {
                                              const auto param = v8::Object::New(iso);
                                              SetPropertyStr(ctx, param, "groupCode", std::to_string(groupId));
                                              SetPropertyInt(ctx, param, "msgSeq", msgSeq);
                                              SetPropertyInt(ctx, param, "msgRandom", msgRandom);
                                              args.emplace_back(param);
                                          });
    }

    [[nodiscard]] auto SetGroupEssenceMessageImpl(const std::int64_t groupId, const std::string& msgId, const bool add)
            -> Async::Future<> {
        if (groupId <= 0 || msgId.empty() || msgId == "0") {
            co_return Unexpected(ErrorCategory::Nt,
                                 CommonErrorCode::InvalidArgument,
                                 "Invalid groupId or msgId for setGroupEssenceMessage");
        }
        const auto   grpCode   = std::to_string(groupId);
        std::int64_t msgSeq    = 0;
        std::int64_t msgRandom = 0;

        if (const auto stored = NtStore::instance().lookupMessageByMsgId(2, grpCode, msgId)) {
            msgSeq    = stored->msgSeq;
            msgRandom = stored->msgRandom;
        }
        if (msgSeq == 0 || msgRandom == 0) {
            if (auto rec = co_await Client().message().getMessage(Peer::groupPeer(grpCode), msgId); rec && *rec) {
                msgSeq    = (*rec)->msgSeq;
                msgRandom = (*rec)->msgRandom;
            }
        }
        if (msgSeq == 0 && !add) {
            if (auto essList = co_await Client().group().getEssenceMessages(groupId); essList) {
                for (const auto& e: *essList) {
                    if (!e.msgId.empty() && e.msgId == msgId) {
                        msgSeq    = e.msgSeq;
                        msgRandom = e.msgRandom;
                        break;
                    }
                }
            }
        }
        if (msgSeq == 0) {
            co_return Unexpected(ErrorCategory::Nt,
                                 CommonErrorCode::NotFound,
                                 std::format("msgId '{}' not found for group {}", msgId, groupId));
        }

        co_return co_await SetGroupEssenceMessageBySeqImpl(groupId, msgSeq, msgRandom, add);
    }

} // namespace

auto GroupService::getAnnouncements(const std::int64_t groupId) const
        -> Async::Future<std::vector<GroupAnnouncementInfo>> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto psKeyRes = co_await Client().ticket().getPskey("qun.qq.com");
    if (!psKeyRes) {
        co_return Unexpected(psKeyRes.error());
    }
    if (psKeyRes->empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       "Empty qun.qq.com p_skey for group bulletin"));
    }

    co_return co_await NtSessionBridge::instance().runAsync<std::vector<GroupAnnouncementInfo>>(
            [groupId, psKey = std::move(*psKeyRes)](v8::Isolate*                                              iso,
                                                    const v8::Local<v8::Context>                              ctx,
                                                    const Async::Promise<std::vector<GroupAnnouncementInfo>>& p) {
                const auto grpSvc = NtSessionBridge::instance().getService(iso, ctx, "getGroupService");
                if (grpSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "GroupService unavailable"));
                    return;
                }
                auto [waitFut, cancelWait] = NtEventRouter::instance().awaitGroupAnnouncements(iso, ctx, groupId, 8000);

                const auto req = v8::Object::New(iso);
                SetPropertyInt(ctx, req, "startIndex", -1);
                SetPropertyInt(ctx, req, "num", 20);
                SetPropertyInt(ctx, req, "needInstructionsForJoinGroup", 1);
                SetPropertyInt(ctx, req, "needPublisherInfo", 1);
                v8::Local<v8::Value> listArgs[4] = {
                        V8Str(iso, std::to_string(groupId)),
                        V8Str(iso, psKey),
                        V8Str(iso, ""),
                        req,
                };
                const auto res = CallMethod(ctx, grpSvc, "getGroupBulletinList", listArgs);
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, cancelWait, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                           const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "getGroupBulletinList"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<GroupAnnouncementInfo>> evRes) mutable {
                                p.settle(std::move(evRes));
                            });
                        },
                        [cancelWait, p](const std::string& errStr) mutable {
                            const auto err =
                                    MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            cancelWait(err);
                            p.reject(err);
                        });
            });
}

auto GroupService::sendAnnouncement(const std::int64_t groupId,
                                    std::string        content,
                                    std::string        imageFile,
                                    const bool         pinned) const -> Async::Future<std::string> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto psKeyRes = co_await Client().ticket().getPskey("qun.qq.com");
    if (!psKeyRes) {
        co_return Unexpected(psKeyRes.error());
    }
    if (psKeyRes->empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       "Empty qun.qq.com p_skey for group bulletin"));
    }
    const auto& psKey = *psKeyRes;

    std::string  picId;
    std::int32_t picW = 0;
    std::int32_t picH = 0;
    if (!imageFile.empty()) {
        auto resolved = co_await ResolveMediaResourceAsync(std::move(imageFile), "jpg");
        if (!resolved) {
            co_return Unexpected(resolved.error());
        }
        const auto localPath = PathToUtf8(resolved->localPath);
        auto       uploaded  = co_await CallKernel<std::tuple<std::string, std::int32_t, std::int32_t>>(
                "GroupService",
                "uploadGroupBulletinPic",
                [groupId, psKey, localPath](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, std::to_string(groupId)));
                    args.emplace_back(V8Str(iso, psKey));
                    args.emplace_back(V8Str(iso, localPath));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        if (const auto pi = GetProperty(c, v.As<v8::Object>(), "picInfo"); pi->IsObject()) {
                            const auto pObj = pi.As<v8::Object>();
                            return std::make_tuple(ToUtf8(iso, GetProperty(c, pObj, "id")),
                                                   ToInt32(c, GetProperty(c, pObj, "width")),
                                                   ToInt32(c, GetProperty(c, pObj, "height")));
                        }
                    }
                    return std::make_tuple(std::string{}, 0, 0);
                });
        if (!uploaded) {
            co_return Unexpected(uploaded.error());
        }
        std::tie(picId, picW, picH) = *uploaded;
        if (picId.empty()) {
            co_return Unexpected(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "uploadGroupBulletinPic returned empty picInfo.id"));
        }
    }

    const auto encodedText = UriEncodeComponent(content);
    auto       pubRes      = co_await CallKernelVoid(
            "GroupService",
            "publishGroupBulletin",
            [groupId, psKey, encodedText, pinned, picId = std::move(picId), picW, picH](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto info = v8::Object::New(iso);
                SetPropertyStr(ctx, info, "text", encodedText);
                SetPropertyStr(ctx, info, "oldFeedsId", "");
                SetPropertyInt(ctx, info, "pinned", pinned ? 1 : 0);
                SetPropertyInt(ctx, info, "confirmRequired", 0);
                if (!picId.empty()) {
                    const auto picObj = v8::Object::New(iso);
                    SetPropertyStr(ctx, picObj, "id", picId);
                    SetPropertyInt(ctx, picObj, "width", picW);
                    SetPropertyInt(ctx, picObj, "height", picH);
                    SetProperty(ctx, info, "picInfo", picObj);
                }
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(V8Str(iso, psKey));
                args.emplace_back(info);
            });
    if (!pubRes) {
        co_return Unexpected(pubRes.error());
    }

    if (auto feeds = co_await getAnnouncements(groupId); feeds && !feeds->empty()) {
        const auto                   selfUin = NtStore::instance().getSelfAccount().uin;
        const GroupAnnouncementInfo* best    = nullptr;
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

auto GroupService::deleteAnnouncement(const std::int64_t groupId, std::string noticeId) const -> Async::Future<> {
    if (groupId <= 0 || noticeId.empty()) {
        co_return Unexpected(ErrorCategory::Nt,
                             CommonErrorCode::InvalidArgument,
                             "Invalid groupId or noticeId for deleteGroupAnnouncement");
    }
    auto psKeyRes = co_await Client().ticket().getPskey("qun.qq.com");
    if (!psKeyRes) {
        co_return Unexpected(psKeyRes.error());
    }
    if (psKeyRes->empty()) {
        co_return Unexpected(ErrorCategory::Nt,
                             CommonErrorCode::InvalidState,
                             "Empty qun.qq.com p_skey for deleteGroupAnnouncement");
    }
    co_return co_await CallKernelVoid(
            "GroupService",
            "deleteGroupBulletin",
            [groupId, psKey = std::move(*psKeyRes), noticeId = std::move(noticeId)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
                args.emplace_back(V8Str(iso, psKey));
                args.emplace_back(V8Str(iso, noticeId));
            });
}

auto GroupService::getEssenceMessages(const std::int64_t groupId) const
        -> Async::Future<std::vector<GroupEssenceMessage>> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }

    auto credsRes = co_await Client().ticket().getWebCredentials("qun.qq.com");
    if (!credsRes) {
        co_return Unexpected(credsRes.error());
    }

    std::vector<GroupEssenceMessage> items;
    const auto                       grpCode = std::to_string(groupId);

    for (std::int32_t pageStart = 0; pageStart < 20; ++pageStart) {
        const auto url = std::format(
                "https://qun.qq.com/cgi-bin/group_digest/digest_list?bkn={}&group_code={}&page_start={}&page_limit=50",
                credsRes->bkn,
                groupId,
                pageStart);
        auto jsonTextRes =
                co_await NtSubsystem::IoPool().submit([url, cookies = credsRes->cookies]() -> Expected<std::string> {
                    const std::array<std::pair<std::string, std::string>, 2> headers = {{
                            {"Cookie", cookies},
                            {"X-CROSS-ORIGIN", "fetch"},
                    }};
                    Core::Utils::HttpRequestOptions                          opts{};
                    opts.headers          = headers;
                    opts.maxResponseBytes = 4ULL * 1024ULL * 1024ULL;
                    auto res              = Core::Utils::HttpRequest(url, opts);
                    if (!res) {
                        return Unexpected(res.error());
                    }
                    if (res->statusCode < 200 || res->statusCode >= 300) {
                        return Unexpected(MakeError(ErrorCategory::General,
                                                    CommonErrorCode::OperationFailed,
                                                    std::format("HTTP {}", res->statusCode)));
                    }
                    return std::move(res->body);
                });
        if (!jsonTextRes) {
            if (pageStart == 0) {
                co_return Unexpected(jsonTextRes.error());
            }
            break;
        }
        const auto parsed = nlohmann::json::parse(*jsonTextRes, nullptr, false);
        if (!parsed.is_object()) {
            if (pageStart == 0) {
                co_return Unexpected(MakeError(
                        ErrorCategory::General, CommonErrorCode::ParseFailed, "Invalid JSON from digest_list"));
            }
            break;
        }
        if (const auto retcode = parsed.value("retcode", -1); retcode != 0) {
            if (pageStart == 0) {
                const auto msg = parsed.value("retmsg", std::string{});
                co_return Unexpected(MakeError(ErrorCategory::General,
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
            const auto  msgSeq = ParseJsonInt64(item, "msg_seq");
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
            std::string msgId;
            if (msgSeq > 0) {
                if (const auto stored = NtStore::instance().lookupMessageBySeq(2, grpCode, msgSeq)) {
                    msgId = stored->msgId;
                }
            }
            items.push_back(GroupEssenceMessage{
                    .groupId        = groupId,
                    .msgId          = std::move(msgId),
                    .msgSeq         = msgSeq,
                    .msgRandom      = ParseJsonInt64(item, "msg_random"),
                    .senderUin      = ParseJsonInt64(item, "sender_uin"),
                    .senderName     = item.value("sender_nick", std::string{}),
                    .operatorUin    = ParseJsonInt64(item, "add_digest_uin"),
                    .operatorName   = item.value("add_digest_nick", std::string{}),
                    .addTime        = ParseJsonInt64(item, "add_digest_time"),
                    .contentSummary = std::move(summary),
            });
        }
        if (isEnd) {
            break;
        }
    }
    co_return items;
}

auto GroupService::addEssenceMessage(const std::int64_t groupId, std::string msgId) const -> Async::Future<> {
    return SetGroupEssenceMessageImpl(groupId, msgId, true);
}

auto GroupService::removeEssenceMessage(const std::int64_t groupId, std::string msgId) const -> Async::Future<> {
    return SetGroupEssenceMessageImpl(groupId, msgId, false);
}

auto GroupService::addEssenceMessageBySeq(const std::int64_t groupId,
                                          const std::int64_t msgSeq,
                                          const std::int64_t msgRandom) const -> Async::Future<> {
    return SetGroupEssenceMessageBySeqImpl(groupId, msgSeq, msgRandom, true);
}

auto GroupService::removeEssenceMessageBySeq(const std::int64_t groupId,
                                             const std::int64_t msgSeq,
                                             const std::int64_t msgRandom) const -> Async::Future<> {
    return SetGroupEssenceMessageBySeqImpl(groupId, msgSeq, msgRandom, false);
}

auto GroupService::getHonorInfo(const std::int64_t groupId, std::string type) const -> Async::Future<GroupHonorInfo> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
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
        co_return Unexpected(MakeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Unknown group honor type: " + type));
    }

    auto credsRes = co_await Client().ticket().getWebCredentials("qun.qq.com");
    if (!credsRes) {
        co_return Unexpected(credsRes.error());
    }

    GroupHonorInfo info{};
    info.groupId = groupId;

    for (const int t: honorTypes) {
        const auto url = std::format("https://qun.qq.com/interactive/honorlist?gc={}&type={}", groupId, t);
        auto       jsonTextRes =
                co_await NtSubsystem::IoPool().submit([url, cookies = credsRes->cookies]() -> Expected<std::string> {
                    const std::array<std::pair<std::string, std::string>, 1> headers = {{
                            {"Cookie", cookies},
                    }};
                    Core::Utils::HttpRequestOptions                          opts{};
                    opts.headers          = headers;
                    opts.maxResponseBytes = 4ULL * 1024ULL * 1024ULL;
                    auto res              = Core::Utils::HttpRequest(url, opts);
                    if (!res) {
                        return Unexpected(res.error());
                    }
                    if (res->statusCode < 200 || res->statusCode >= 300) {
                        return Unexpected(MakeError(ErrorCategory::General,
                                                    CommonErrorCode::OperationFailed,
                                                    std::format("HTTP {}", res->statusCode)));
                    }
                    return std::string{ExtractHonorStateJson(res->body)};
                });
        if (!jsonTextRes) {
            co_return Unexpected(jsonTextRes.error());
        }
        const auto parsed = nlohmann::json::parse(*jsonTextRes, nullptr, false);
        if (!parsed.is_object()) {
            continue;
        }
        const auto& data = (parsed.contains("data") && parsed["data"].is_object()) ? parsed["data"] : parsed;

        auto appendArray = [](const nlohmann::json& obj, const char* key, std::vector<GroupHonorMember>& dst) {
            if (!obj.contains(key) || !obj[key].is_array()) {
                return;
            }
            for (const auto& entry: obj[key]) {
                if (auto mem = ParseHonorMemberJson(entry)) {
                    dst.push_back(std::move(*mem));
                }
            }
        };

        if (t == 1) {
            if (data.contains("current_talkative")) {
                if (auto cur = ParseHonorMemberJson(data["current_talkative"])) {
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

auto GroupService::signIn(const std::int64_t groupId) const -> Async::Future<> {
    if (groupId <= 0) {
        co_return Unexpected(ErrorCategory::Nt, CommonErrorCode::InvalidArgument, "Invalid groupId for groupSignIn");
    }
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await Client().auth().getSelfInfo();
        if (!selfRes || selfRes->uin <= 0) {
            co_return Unexpected(
                    ErrorCategory::Nt, CommonErrorCode::InvalidState, "Self UIN unavailable for groupSignIn");
        }
        self = *selfRes;
    }
    const auto env = Host::GetEnvironment();
    co_return co_await Protocol::GroupSignIn0xeb7_1(self.uin, groupId, env.qqVersion);
}

auto GroupService::requestJoinGroup(const std::int64_t groupId, std::string comment) const -> Async::Future<> {
    if (groupId <= 0) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    return CallKernelVoid(
            "GroupService",
            "reqToJoinGroup",
            [groupId, comment = std::move(comment)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto reqInfo = v8::Object::New(iso);
                SetPropertyStr(ctx, reqInfo, "groupCode", std::to_string(groupId));
                SetPropertyStr(ctx, reqInfo, "applyMsg", comment);
                SetPropertyStr(ctx, reqInfo, "auth", "");
                SetPropertyInt(ctx, reqInfo, "sourceId", 30010);
                SetPropertyInt(ctx, reqInfo, "sourceSubId", 3);
                SetProperty(ctx, reqInfo, "richMsg", MakeV8Uint8Array(iso, {}));
                SetPropertyStr(ctx, reqInfo, "token", "");
                SetPropertyStr(ctx, reqInfo, "noVerifyAuth", "");
                SetProperty(ctx, reqInfo, "transInfo", MakeV8Uint8Array(iso, {}));
                args.emplace_back(reqInfo);
            },
            NtCallOptions{.policy = NtPolicy::okCodes<0, 1>});
}

auto GroupService::getShareCardArkJson(const std::int64_t groupId) const -> Async::Future<std::string> {
    if (groupId <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    auto ark = co_await CallKernel<std::string>(
            "GroupService",
            "getGroupRecommendContactArkJson",
            [groupId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(groupId)));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? ToUtf8(iso, GetProperty(c, v.As<v8::Object>(), "arkJson")) : std::string{};
            });
    if (!ark) {
        co_return Unexpected(ark.error());
    }
    co_return std::move(*ark);
}

auto GroupService::getPendingRequests() const -> Async::Future<std::vector<GroupRequestInfo>> {
    auto fetchScreen = [](const bool doubt) -> Async::Future<int> {
        return CallKernel<int>(
                "GroupService",
                "getSingleScreenNotifiesV2",
                [doubt](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8::Boolean::New(iso, doubt));
                    args.emplace_back(V8Str(iso, ""));
                    args.emplace_back(v8::Integer::New(iso, 50));
                    args.emplace_back(v8::Integer::New(iso, 0));
                },
                [doubt](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        const auto notifies = GetProperty(c, v.As<v8::Object>(), "notifies");
                        if (notifies->IsArray()) {
                            const auto arr = notifies.As<v8::Array>();
                            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                v8::Local<v8::Value> nv;
                                if (!arr->Get(c, i).ToLocal(&nv) || !nv->IsObject()) {
                                    continue;
                                }
                                const auto n      = nv.As<v8::Object>();
                                const auto seq    = ToUtf8(iso, GetProperty(c, n, "seq"));
                                const int  type   = ToInt32(c, GetProperty(c, n, "type"));
                                const int  status = ToInt32(c, GetProperty(c, n, "status"));
                                if (type != 1 && type != 5 && type != 7 && type != 17) {
                                    continue;
                                }
                                std::int64_t groupId = 0;
                                std::string  groupName;
                                if (const auto grp = GetProperty(c, n, "group"); grp->IsObject()) {
                                    const auto gObj    = grp.As<v8::Object>();
                                    const auto grpCode = ToUtf8(iso, GetProperty(c, gObj, "groupCode"));
                                    (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), groupId);
                                    groupName = ToUtf8(iso, GetProperty(c, gObj, "groupName"));
                                }
                                std::string  u1Uid, u1Nick, u2Uid, u2Nick, actUid;
                                std::int64_t u1Uin = 0, u2Uin = 0, actUin = 0;
                                auto         readNotifyUser = [&](const std::string_view prop,
                                                                  std::string&           uid,
                                                                  std::string*           nick,
                                                                  std::int64_t&          uin) {
                                    if (const auto userVal = GetProperty(c, n, prop); userVal->IsObject()) {
                                        const auto uObj = userVal.As<v8::Object>();
                                        uid             = ToUtf8(iso, GetProperty(c, uObj, "uid"));
                                        if (nick != nullptr) {
                                            *nick = ToUtf8(iso, GetProperty(c, uObj, "nickName"));
                                        }
                                        uin = ToInt64(c, GetProperty(c, uObj, "uin"), 0);
                                        if (uin > 0 && !uid.empty()) {
                                            NtStore::instance().recordUidUin(uid, uin);
                                        } else if (uin <= 0 && !uid.empty()) {
                                            uin = ResolveUinFromKernelSync(iso, c, uid);
                                        }
                                    }
                                };
                                readNotifyUser("user1", u1Uid, &u1Nick, u1Uin);
                                readNotifyUser("user2", u2Uid, &u2Nick, u2Uin);
                                readNotifyUser("actionUser", actUid, nullptr, actUin);
                                auto ts = ToInt64(c, GetProperty(c, n, "actionTime"), 0);
                                if (ts <= 0 && !seq.empty()) {
                                    if (std::int64_t seqVal = 0;
                                        std::from_chars(seq.data(), seq.data() + seq.size(), seqVal).ec ==
                                                std::errc{} &&
                                        seqVal > 0) {
                                        ts = seqVal > 10'000'000'000'000LL ? (seqVal / 1'000'000LL)
                                             : seqVal > 10'000'000'000LL   ? (seqVal / 1'000LL)
                                                                           : seqVal;
                                    }
                                }
                                NtStore::instance().upsertGroupRequest(GroupRequestInfo{
                                        .flag    = std::format("group:{}:{}:{}:{}", groupId, seq, type, doubt ? 1 : 0),
                                        .seq     = seq,
                                        .groupId = groupId,
                                        .groupName     = std::move(groupName),
                                        .subType       = type == 7 || type == 17 ? "add" : "invite",
                                        .initiatorUid  = u1Uid,
                                        .initiatorUin  = u1Uin,
                                        .initiatorName = std::move(u1Nick),
                                        .invitorUid    = u2Uid,
                                        .invitorUin    = u2Uin,
                                        .invitorName   = std::move(u2Nick),
                                        .actorUin      = actUin,
                                        .comment       = ToUtf8(iso, GetProperty(c, n, "postscript")),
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
        co_return Unexpected(normalRes.error());
    }
    (void) co_await fetchScreen(true);

    std::vector<GroupRequestInfo> pending;
    std::vector<std::string>      missingUids;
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
        if (auto uinMap = co_await Client().user().resolveUins(missingUids); uinMap) {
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

auto GroupService::handleRequest(std::string flag, const bool approve, std::string reason) const -> Async::Future<> {
    const auto stored     = NtStore::instance().getGroupRequest(flag);
    const auto parsedFlag = ParseGroupRequestFlag(flag);
    if (!stored && !parsedFlag.valid) {
        throw std::runtime_error("group request flag not found: " + flag);
    }

    const std::int64_t groupId    = stored ? stored->groupId : parsedFlag.groupId;
    const std::string  seq        = stored ? stored->seq : parsedFlag.seq;
    const int          notifyType = parsedFlag.valid ? parsedFlag.type : (stored && stored->subType == "add" ? 7 : 5);
    const bool         doubt      = parsedFlag.valid ? parsedFlag.doubt : false;

    auto ok = co_await CallKernelVoid(
            "GroupService",
            "operateSysNotify",
            [groupId, seq, notifyType, doubt, approve, reason = std::move(reason)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto targetMsg = v8::Object::New(iso);
                SetPropertyStr(ctx, targetMsg, "seq", seq);
                SetPropertyInt(ctx, targetMsg, "type", notifyType);
                SetPropertyStr(ctx, targetMsg, "groupCode", std::to_string(groupId));
                SetPropertyStr(ctx, targetMsg, "postscript", reason);
                SetPropertyBool(ctx, targetMsg, "setBlackList", false);
                SetPropertyStr(ctx, targetMsg, "operateData", "");
                SetProperty(ctx, targetMsg, "operateTransInfo", MakeV8Uint8Array(iso, {}));

                const auto msg = v8::Object::New(iso);
                SetPropertyInt(ctx, msg, "operateType", approve ? 1 : 2);
                SetProperty(ctx, msg, "targetMsg", targetMsg);
                SetPropertyInt(ctx, msg, "operateSource", 2);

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
    co_return {};
}

} // namespace CloverNT::Nt
