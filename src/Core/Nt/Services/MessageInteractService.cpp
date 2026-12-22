#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Services/MessageServiceInternal.hpp>
#include <CloverNT/Core/Utils/HttpClient.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

using namespace Core::Nt;
using namespace Core::Nt::MessageDetail;

namespace {

    [[nodiscard]] auto SendPokeImpl(const std::int64_t targetUin, const std::int64_t groupId) -> Async::Future<> {
        if (targetUin <= 0) {
            co_return Unexpected(ErrorCategory::Nt, CommonErrorCode::InvalidArgument, "Invalid targetUin for sendPoke");
        }
        Peer        peer;
        std::string chatUin;
        if (groupId > 0) {
            chatUin = std::to_string(groupId);
            peer    = Peer::groupPeer(chatUin);
        } else {
            auto uid = co_await Client().user().resolveUid(targetUin);
            if (!uid || uid->empty()) {
                co_return Unexpected(
                        ErrorCategory::Nt, CommonErrorCode::NotFound, "failed to resolve target uid for poke");
            }
            peer    = Peer::privatePeer(*uid);
            chatUin = std::to_string(targetUin);
        }

        co_return co_await CallKernelVoid(
                "MsgService",
                "sendNudge",
                [peer = std::move(peer), targetUin, chatUin = std::move(chatUin)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8Peer(iso, ctx, peer));
                    args.emplace_back(V8Str(iso, std::to_string(targetUin)));
                    args.emplace_back(V8Str(iso, chatUin));
                });
    }

    [[nodiscard]] auto AsciiLower(const std::string_view sv) -> std::string {
        std::string out;
        out.reserve(sv.size());
        for (const unsigned char ch: sv) {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
        return out;
    }

    [[nodiscard]] auto TrimAscii(std::string_view sv) noexcept -> std::string_view {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
            sv.remove_prefix(1);
        }
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
            sv.remove_suffix(1);
        }
        return sv;
    }

    void AppendUtf8CodePoint(std::string& out, const std::uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    [[nodiscard]] auto DecodeHtmlEntities(const std::string_view input) -> std::string {
        std::string out;
        out.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (input[i] != '&') {
                out.push_back(input[i]);
                continue;
            }
            const auto semi = input.find(';', i + 1);
            if (semi == std::string_view::npos || semi - i > 12) {
                out.push_back('&');
                continue;
            }
            const auto ent   = input.substr(i + 1, semi - i - 1);
            const auto lower = AsciiLower(ent);
            if (lower == "amp") {
                out.push_back('&');
            } else if (lower == "lt") {
                out.push_back('<');
            } else if (lower == "gt") {
                out.push_back('>');
            } else if (lower == "quot") {
                out.push_back('"');
            } else if (lower == "apos" || lower == "#39") {
                out.push_back('\'');
            } else if (lower == "nbsp") {
                out.push_back(' ');
            } else if (lower.size() > 2 && lower[0] == '#' && lower[1] == 'x') {
                std::uint32_t cp = 0;
                const auto    hv = std::string_view{lower}.substr(2);
                if (const auto [ptr, ec] = std::from_chars(hv.data(), hv.data() + hv.size(), cp, 16);
                    ec == std::errc{} && ptr == hv.data() + hv.size() && cp > 0) {
                    AppendUtf8CodePoint(out, cp);
                } else {
                    out.append(input.substr(i, semi - i + 1));
                }
            } else if (lower.size() > 1 && lower[0] == '#') {
                std::uint32_t cp = 0;
                const auto    dv = std::string_view{lower}.substr(1);
                if (const auto [ptr, ec] = std::from_chars(dv.data(), dv.data() + dv.size(), cp, 10);
                    ec == std::errc{} && ptr == dv.data() + dv.size() && cp > 0) {
                    AppendUtf8CodePoint(out, cp);
                } else {
                    out.append(input.substr(i, semi - i + 1));
                }
            } else {
                out.append(input.substr(i, semi - i + 1));
            }
            i = semi;
        }
        return std::string{TrimAscii(out)};
    }

    [[nodiscard]] auto ExtractTagAttr(const std::string_view                        tag,
                                      const std::string_view                        tagLower,
                                      const std::initializer_list<std::string_view> attrNames) -> std::string_view {
        for (const auto name: attrNames) {
            std::size_t pos = 0;
            while ((pos = tagLower.find(name, pos)) != std::string_view::npos) {
                if (pos > 0 && (std::isalnum(static_cast<unsigned char>(tagLower[pos - 1])) != 0 ||
                                tagLower[pos - 1] == '-' || tagLower[pos - 1] == '_')) {
                    pos += name.size();
                    continue;
                }
                std::size_t cur = pos + name.size();
                while (cur < tagLower.size() && std::isspace(static_cast<unsigned char>(tagLower[cur])) != 0) {
                    ++cur;
                }
                if (cur >= tagLower.size() || tagLower[cur] != '=') {
                    pos += name.size();
                    continue;
                }
                ++cur;
                while (cur < tag.size() && std::isspace(static_cast<unsigned char>(tag[cur])) != 0) {
                    ++cur;
                }
                if (cur >= tag.size()) {
                    return {};
                }
                if (tag[cur] == '"' || tag[cur] == '\'') {
                    const char quote = tag[cur++];
                    const auto end   = tag.find(quote, cur);
                    if (end != std::string_view::npos) {
                        return tag.substr(cur, end - cur);
                    }
                    return {};
                }
                const auto end = tag.find_first_of(" \t\r\n/>", cur);
                return end == std::string_view::npos ? tag.substr(cur) : tag.substr(cur, end - cur);
            }
        }
        return {};
    }

    [[nodiscard]] auto PickHtmlMeta(const std::string_view                        head,
                                    const std::string_view                        headLower,
                                    const std::initializer_list<std::string_view> keys) -> std::string {
        std::vector<std::pair<std::string_view, std::string_view>> metaTags;
        std::size_t                                                pos = 0;
        while ((pos = headLower.find("<meta", pos)) != std::string_view::npos) {
            if (pos + 5 < headLower.size() && std::isalnum(static_cast<unsigned char>(headLower[pos + 5])) != 0) {
                pos += 5;
                continue;
            }
            const auto gt = head.find('>', pos + 5);
            if (gt == std::string_view::npos) {
                break;
            }
            metaTags.emplace_back(head.substr(pos, gt - pos + 1), headLower.substr(pos, gt - pos + 1));
            pos = gt + 1;
        }
        for (const auto key: keys) {
            for (const auto& [tag, tagLower]: metaTags) {
                const auto prop = ExtractTagAttr(tag, tagLower, {"property", "name", "itemprop"});
                if (AsciiLower(prop) != key) {
                    continue;
                }
                if (const auto content = ExtractTagAttr(tag, tagLower, {"content"}); !content.empty()) {
                    return DecodeHtmlEntities(content);
                }
            }
        }
        return {};
    }

    [[nodiscard]] auto ExtractUrlHost(const std::string_view url) -> std::string {
        const auto schemeEnd = url.find("://");
        if (schemeEnd == std::string_view::npos) {
            return {};
        }
        const auto hostStart = schemeEnd + 3;
        const auto hostEnd   = url.find_first_of("/:?#", hostStart);
        auto       host =
                hostEnd == std::string_view::npos ? url.substr(hostStart) : url.substr(hostStart, hostEnd - hostStart);
        if (const auto atPos = host.rfind('@'); atPos != std::string_view::npos) {
            host = host.substr(atPos + 1);
        }
        return std::string{host};
    }

    [[nodiscard]] auto ResolveRelativeUrl(const std::string_view rawImg, const std::string_view baseUrl)
            -> std::string {
        if (rawImg.empty() || rawImg.starts_with("http://") || rawImg.starts_with("https://") ||
            rawImg.starts_with("data:")) {
            return std::string{rawImg};
        }
        const auto schemeEnd = baseUrl.find("://");
        if (schemeEnd == std::string_view::npos) {
            return std::string{rawImg};
        }
        const auto scheme = baseUrl.substr(0, schemeEnd);
        if (rawImg.starts_with("//")) {
            return std::format("{}:{}", scheme, rawImg);
        }
        const auto authorityEnd = baseUrl.find('/', schemeEnd + 3);
        const auto origin       = authorityEnd == std::string_view::npos ? baseUrl : baseUrl.substr(0, authorityEnd);
        if (rawImg.starts_with('/')) {
            return std::format("{}{}", origin, rawImg);
        }
        const auto lastSlash = baseUrl.rfind('/');
        if (lastSlash != std::string_view::npos && lastSlash > schemeEnd + 2) {
            return std::format("{}{}", baseUrl.substr(0, lastSlash + 1), rawImg);
        }
        return std::format("{}/{}", origin, rawImg);
    }

} // namespace

auto MessageService::setEmojiLike(Peer peer, std::string msgId, std::string emojiId, const bool set) const
        -> Async::Future<> {
    peer               = SanitizePeerForContact(std::move(peer));
    const auto typeRes = ClassifyEmojiType(emojiId);
    if (!typeRes) {
        co_return Unexpected(typeRes.error());
    }
    const int emojiType = *typeRes;

    std::int64_t msgSeq = 0;
    if (const auto stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, msgId)) {
        msgSeq = stored->msgSeq;
        msgId  = stored->msgId;
    } else if (const auto byRaw = NtStore::instance().lookupMessageByRawMsgId(msgId)) {
        msgSeq = byRaw->msgSeq;
        msgId  = byRaw->msgId;
    } else {
        std::int64_t maybeShort = 0;
        if (IsPositiveNumericId(msgId, &maybeShort) && maybeShort <= std::numeric_limits<std::int32_t>::max()) {
            if (const auto byId = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(maybeShort))) {
                msgSeq = byId->msgSeq;
                msgId  = byId->msgId;
            }
        }
    }
    if (msgSeq <= 0 && !msgId.empty()) {
        if (auto rec = co_await getMessage(peer, msgId); rec && *rec && (*rec)->msgSeq > 0) {
            msgSeq = (*rec)->msgSeq;
        }
    }
    if (msgSeq <= 0) {
        co_return Unexpected(ErrorCategory::Nt, CommonErrorCode::NotFound, "msgSeq not found for setEmojiLike");
    }

    co_return co_await CallKernelVoid(
            "MsgService",
            "setMsgEmojiLikes",
            [peer = std::move(peer), msgSeq, emojiId = std::move(emojiId), emojiType, set](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(V8Str(iso, std::to_string(msgSeq)));
                args.emplace_back(V8Str(iso, emojiId));
                args.emplace_back(V8Str(iso, std::to_string(emojiType)));
                args.emplace_back(v8::Boolean::New(iso, set));
            });
}

auto MessageService::setEmojiLikeById(const std::int32_t messageId, std::string emojiId, const bool set) const
        -> Async::Future<> {
    const auto stored = NtStore::instance().lookupMessageById(messageId);
    if (!stored) {
        return Async::Future<>::rejected(MakeError(
                ErrorCategory::General, CommonErrorCode::NotFound, std::format("messageId {} not found", messageId)));
    }
    return setEmojiLike(
            Peer{.chatType = stored->chatType, .peerUid = stored->peerUid}, stored->msgId, std::move(emojiId), set);
}

auto MessageService::getEmojiLikesList(Peer               peer,
                                       const std::int64_t msgSeq,
                                       std::string        emojiId,
                                       const std::int32_t count) const
        -> Async::Future<std::vector<EmojiLikeUserInfo>> {
    if (msgSeq <= 0) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "msgSeq must be positive"));
    }
    const auto typeRes = ClassifyEmojiType(emojiId);
    if (!typeRes) {
        co_return Unexpected(typeRes.error());
    }
    const int  emojiType   = *typeRes;
    const auto targetCount = static_cast<std::size_t>(count > 0 ? count : 50);
    const bool isGuild     = peer.chatType == 4;
    peer                   = SanitizePeerForContact(std::move(peer));

    struct EmojiPage {
        std::vector<EmojiLikeUserInfo> items;
        std::string                    cookie;
        bool                           isLastPage{true};
    };

    std::vector<EmojiLikeUserInfo> all;
    std::string                    cookie;

    for (int pageIdx = 0; pageIdx < 20 && all.size() < targetCount; ++pageIdx) {
        const auto pageSize = static_cast<std::int32_t>(std::min<std::size_t>(targetCount - all.size(), 50));
        auto       pageRes  = co_await CallKernel<EmojiPage>(
                "MsgService",
                "getMsgEmojiLikesList",
                [peer, msgSeq, emojiId, emojiType, cookie, pageSize](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8Peer(iso, ctx, peer));
                    args.emplace_back(V8Str(iso, std::to_string(msgSeq)));
                    args.emplace_back(V8Str(iso, emojiId));
                    args.emplace_back(V8Str(iso, std::to_string(emojiType)));
                    args.emplace_back(V8Str(iso, cookie));
                    args.emplace_back(v8::Boolean::New(iso, false));
                    args.emplace_back(v8::Integer::New(iso, pageSize));
                },
                [emojiId, emojiType, isGuild](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    EmojiPage page{};
                    if (!val->IsObject()) {
                        return page;
                    }
                    const auto root = val.As<v8::Object>();
                    page.cookie     = ToUtf8(iso, GetProperty(ctx, root, "cookie"));
                    page.isLastPage = ToBool(iso, GetProperty(ctx, root, "isLastPage"), true);

                    if (const auto arrVal = GetProperty(ctx, root, "emojiLikesList"); arrVal->IsArray()) {
                        const auto arr = arrVal.As<v8::Array>();
                        page.items.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> item;
                            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                                continue;
                            }
                            const auto   io     = item.As<v8::Object>();
                            const auto   tinyId = ToUtf8(iso, GetProperty(ctx, io, "tinyId"));
                            std::int64_t uin    = 0;
                            std::string  uid;
                            if (isGuild) {
                                uid = tinyId;
                            } else if (IsPositiveNumericId(tinyId, &uin)) {
                                uid = ResolveUidFromKernelSync(iso, ctx, uin);
                            }
                            page.items.push_back(EmojiLikeUserInfo{
                                    .uid       = std::move(uid),
                                    .uin       = uin,
                                    .nickName  = ToUtf8(iso, GetProperty(ctx, io, "nickName")),
                                    .emojiId   = emojiId,
                                    .emojiType = emojiType,
                            });
                        }
                    }
                    return page;
                });
        if (!pageRes) {
            co_return Unexpected(pageRes.error());
        }
        const bool emptyItems = pageRes->items.empty();
        for (auto& entry: pageRes->items) {
            if (all.size() >= targetCount) {
                break;
            }
            all.push_back(std::move(entry));
        }
        if (pageRes->isLastPage || pageRes->cookie.empty() || emptyItems) {
            break;
        }
        cookie = std::move(pageRes->cookie);
    }

    if (!isGuild) {
        std::vector<std::int64_t> missingUins;
        for (const auto& u: all) {
            if (u.uid.empty() && u.uin > 0) {
                missingUins.push_back(u.uin);
            }
        }
        if (!missingUins.empty()) {
            if (auto uidMap = co_await Client().user().resolveUids(missingUins); uidMap) {
                for (auto& u: all) {
                    if (u.uid.empty() && u.uin > 0) {
                        if (const auto it = uidMap->find(std::to_string(u.uin)); it != uidMap->end()) {
                            u.uid = it->second;
                        }
                    }
                }
            }
        }
    }
    co_return all;
}

auto MessageService::markPeerRead(Peer peer) const -> Async::Future<> {
    peer = SanitizePeerForContact(std::move(peer));
    return CallKernelVoid("MsgService",
                          "setMsgRead",
                          [peer = std::move(peer)](v8::Isolate*                       iso,
                                                   const v8::Local<v8::Context>       ctx,
                                                   std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(MakeV8Peer(iso, ctx, peer));
                          });
}

auto MessageService::markAllRead() const -> Async::Future<> {
    return CallKernelVoid("MsgService",
                          "setAllC2CAndGroupMsgRead",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto MessageService::sendFriendPoke(const std::int64_t userUin) const -> Async::Future<> {
    return SendPokeImpl(userUin, 0);
}

auto MessageService::sendGroupPoke(const std::int64_t groupId, const std::int64_t targetUin) const -> Async::Future<> {
    return SendPokeImpl(targetUin, groupId);
}

auto MessageService::recallPoke(Peer peer, std::string msgId) const -> Async::Future<> {
    peer  = SanitizePeerForContact(std::move(peer));
    msgId = ResolveRawMsgId(peer, msgId);
    return CallKernelVoid("MsgService",
                          "recallNudge",
                          [peer = std::move(peer), msgId = std::move(msgId)](v8::Isolate*                       iso,
                                                                             const v8::Local<v8::Context>       ctx,
                                                                             std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(MakeV8Peer(iso, ctx, peer));
                              args.emplace_back(V8Str(iso, msgId));
                          });
}

auto MessageService::sendTypingStatus(const std::int64_t userUin, const bool typing) const -> Async::Future<> {
    if (userUin <= 0) {
        co_return Unexpected(
                ErrorCategory::Nt, CommonErrorCode::InvalidArgument, "Invalid userUin for sendTypingStatus");
    }
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return Unexpected(
                ErrorCategory::Nt, CommonErrorCode::NotFound, "failed to resolve target uid for sendTypingStatus");
    }
    co_return co_await CallKernelVoid(
            "MsgService",
            "sendShowInputStatusReq",
            [uid = *uid, typing](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Integer::New(iso, 1));
                args.emplace_back(v8::Integer::New(iso, typing ? 1 : 2));
                args.emplace_back(V8Str(iso, uid));
            });
}

auto MessageService::translateVoiceToText(Peer peer, std::string msgId) const -> Async::Future<std::string> {
    if (msgId.empty() || msgId == "0") {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid msgId"));
    }
    peer  = SanitizePeerForContact(std::move(peer));
    msgId = ResolveRawMsgId(peer, msgId);

    co_return co_await NtSessionBridge::instance().runAsync<std::string>([peer  = std::move(peer),
                                                                          msgId = std::move(msgId)](
                                                                                 v8::Isolate*                       iso,
                                                                                 const v8::Local<v8::Context>       ctx,
                                                                                 const Async::Promise<std::string>& p) {
        const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
        if (msgSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
            return;
        }
        const std::array     ids        = {msgId};
        v8::Local<v8::Value> getArgs[2] = {MakeV8Peer(iso, ctx, peer), MakeV8StringArray(iso, ctx, ids)};
        auto                 rawRes     = CallMethod(ctx, msgSvc, "getMsgsByMsgId", getArgs);
        if (!rawRes) {
            p.reject(rawRes.error());
            return;
        }
        AttachV8PromiseContinuation(
                iso,
                ctx,
                *rawRes,
                [iso, peer, msgId, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = CheckNtCallResult(iso, c, v, "getMsgsByMsgId"); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    const auto msgSvc2 = NtSessionBridge::instance().getService(iso, c, "getMsgService");
                    if (!v->IsObject() || msgSvc2.IsEmpty()) {
                        p.reject(MakeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "MsgService unavailable"));
                        return;
                    }
                    const auto listVal = GetProperty(c, v.As<v8::Object>(), "msgList");
                    if (!listVal->IsArray() || listVal.As<v8::Array>()->Length() == 0) {
                        p.reject(MakeError(ErrorCategory::General,
                                           CommonErrorCode::NotFound,
                                           "Voice message not found: " + msgId));
                        return;
                    }
                    v8::Local<v8::Value> rawMsgVal;
                    if (!listVal.As<v8::Array>()->Get(c, 0).ToLocal(&rawMsgVal) || !rawMsgVal->IsObject()) {
                        p.reject(MakeError(
                                ErrorCategory::General, CommonErrorCode::NotFound, "Voice message record invalid"));
                        return;
                    }
                    const auto elems = GetProperty(c, rawMsgVal.As<v8::Object>(), "elements");
                    if (!elems->IsArray()) {
                        p.reject(MakeError(
                                ErrorCategory::General, CommonErrorCode::NotFound, "Voice message has no elements"));
                        return;
                    }
                    const auto           elArr = elems.As<v8::Array>();
                    v8::Local<v8::Value> pttElem;
                    for (std::uint32_t i = 0; i < elArr->Length(); ++i) {
                        v8::Local<v8::Value> elVal;
                        if (!elArr->Get(c, i).ToLocal(&elVal) || !elVal->IsObject()) {
                            continue;
                        }
                        if (const auto elObj = elVal.As<v8::Object>();
                            ToInt32(c, GetProperty(c, elObj, "elementType")) == 4) {
                            if (const auto sub = GetProperty(c, elObj, "pttElement"); sub->IsObject()) {
                                if (const auto subObj = sub.As<v8::Object>();
                                    ToInt32(c, GetProperty(c, subObj, "translateStatus"), 0) == 2) {
                                    if (const auto existing = ToUtf8(iso, GetProperty(c, subObj, "text"));
                                        !existing.empty()) {
                                        p.resolve(existing);
                                        return;
                                    }
                                }
                            }
                            pttElem = elVal;
                            break;
                        }
                    }
                    if (pttElem.IsEmpty()) {
                        p.reject(MakeError(ErrorCategory::General,
                                           CommonErrorCode::InvalidArgument,
                                           "Message does not contain a PTT voice element"));
                        return;
                    }

                    auto                 waitFut    = NtEventRouter::instance().awaitPttTextTranslation(iso, c, msgId);
                    v8::Local<v8::Value> sttArgs[3] = {V8Str(iso, msgId), MakeV8Peer(iso, c, peer), pttElem};
                    const auto           sttRes     = CallMethod(c, msgSvc2, "translatePtt2Text", sttArgs);
                    if (!sttRes) {
                        NtEventRouter::instance().cancelPttTextTranslation(msgId, sttRes.error());
                        p.reject(sttRes.error());
                        return;
                    }
                    AttachV8PromiseContinuation(
                            iso,
                            c,
                            *sttRes,
                            [iso, msgId, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c2,
                                                                          const v8::Local<v8::Value>   v2) mutable {
                                if (auto ok2 = CheckNtCallResult(iso, c2, v2, "translatePtt2Text"); !ok2) {
                                    NtEventRouter::instance().cancelPttTextTranslation(msgId, ok2.error());
                                    p.reject(ok2.error());
                                    return;
                                }
                                waitFut.then([p](Expected<std::string> evRes) mutable {
                                    if (evRes) {
                                        p.resolve(std::move(*evRes));
                                    } else {
                                        p.reject(evRes.error());
                                    }
                                });
                            },
                            [msgId, p](const std::string& errStr) mutable {
                                const auto err =
                                        MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                                NtEventRouter::instance().cancelPttTextTranslation(msgId, err);
                                p.reject(err);
                            });
                },
                [p](const std::string& errStr) mutable {
                    p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr));
                });
    });
}

auto MessageService::fetchUrlInfo(std::vector<std::string> urls) const -> Async::Future<std::vector<UrlPreviewInfo>> {
    if (urls.empty()) {
        return Async::Future<std::vector<UrlPreviewInfo>>::resolved({});
    }

    return NtSubsystem::IoPool().submit([urls = std::move(urls)]() -> Expected<std::vector<UrlPreviewInfo>> {
        std::vector<UrlPreviewInfo> out;
        out.reserve(urls.size());
        const std::array<std::pair<std::string, std::string>, 1> headers = {{
                {"Accept", "text/html,application/xhtml+xml"},
        }};

        for (const auto& rawUrl: urls) {
            UrlPreviewInfo item{.url = rawUrl};
            if (item.url.empty()) {
                out.push_back(std::move(item));
                continue;
            }

            Core::Utils::HttpRequestOptions opts{};
            opts.headers          = headers;
            opts.connectTimeoutMs = 8000;
            opts.timeoutMs        = 8000;
            opts.maxResponseBytes = 65536;
            auto res              = Core::Utils::HttpRequest(item.url, opts);
            if (!res) {
                return Unexpected(res.error());
            }
            if (res->statusCode < 200 || res->statusCode >= 300) {
                return Unexpected(MakeError(ErrorCategory::General,
                                            CommonErrorCode::OperationFailed,
                                            std::format("HTTP {} for {}", res->statusCode, item.url)));
            }

            const auto htmlLower = AsciiLower(res->body);
            const auto headEnd   = htmlLower.find("</head>");
            const auto headLen   = headEnd == std::string::npos ? res->body.size() : headEnd + 7;
            const auto head      = std::string_view{res->body}.substr(0, headLen);
            const auto headLower = std::string_view{htmlLower}.substr(0, headLen);

            item.title = PickHtmlMeta(head, headLower, {"og:title", "twitter:title"});
            if (item.title.empty()) {
                if (const auto tStart = headLower.find("<title"); tStart != std::string_view::npos) {
                    if (const auto gt = head.find('>', tStart + 6); gt != std::string_view::npos) {
                        if (const auto tEnd = headLower.find("</title>", gt + 1); tEnd != std::string_view::npos) {
                            item.title = DecodeHtmlEntities(head.substr(gt + 1, tEnd - (gt + 1)));
                        }
                    }
                }
            }
            item.summary = PickHtmlMeta(head, headLower, {"og:description", "twitter:description", "description"});
            if (const auto rawImg = PickHtmlMeta(head, headLower, {"og:image", "twitter:image", "image"});
                !rawImg.empty()) {
                item.imageUrl = ResolveRelativeUrl(rawImg, item.url);
            }
            item.siteName = PickHtmlMeta(head, headLower, {"og:site_name", "application-name"});
            if (item.siteName.empty()) {
                item.siteName = ExtractUrlHost(item.url);
            }
            out.push_back(std::move(item));
        }
        return out;
    });
}

} // namespace CloverNT::Nt
