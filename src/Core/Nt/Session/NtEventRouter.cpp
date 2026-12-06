#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/MessageCodec.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace CloverNT::Core::NtEngine {

namespace {

    auto routerLogger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("NtEventRouter");
        return *inst;
    }

    auto msgLogger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("Message");
        return *inst;
    }

    auto noticeLogger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("Notice");
        return *inst;
    }

    auto requestLogger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("Request");
        return *inst;
    }

    [[nodiscard]] bool markBoundedSeen(std::mutex& mtx, std::deque<std::string>& ring, const std::string_view key) {
        if (key.empty()) {
            return true;
        }
        std::lock_guard lock(mtx);
        for (const auto& item: ring) {
            if (item == key) {
                return false;
            }
        }
        if (ring.size() >= 256U) {
            ring.pop_front();
        }
        ring.emplace_back(key);
        return true;
    }

    [[nodiscard]] bool markSentMsgSeen(const std::string_view msgId) {
        static auto* const sMutex  = new std::mutex{};
        static auto* const sRecent = new std::deque<std::string>{};
        return markBoundedSeen(*sMutex, *sRecent, msgId);
    }

    [[nodiscard]] bool markRecallSeen(const std::int32_t     chatType,
                                      const std::string_view peerUid,
                                      const std::int64_t     msgSeq,
                                      const std::string_view msgId) {
        static auto* const sMutex  = new std::mutex{};
        static auto* const sRecent = new std::deque<std::string>{};
        const auto         key     = msgSeq > 0 ? std::format("{}:{}:seq:{}", chatType, peerUid, msgSeq)
                                                : std::format("{}:{}:id:{}", chatType, peerUid, msgId);
        return markBoundedSeen(*sMutex, *sRecent, key);
    }

    [[nodiscard]] bool markFileUploadSeen(const std::int32_t     chatType,
                                          const std::string_view peerUid,
                                          const std::string_view msgId,
                                          const std::string_view fileUuid) {
        static auto* const sMutex  = new std::mutex{};
        static auto* const sRecent = new std::deque<std::string>{};
        return markBoundedSeen(*sMutex, *sRecent, std::format("{}:{}:{}:{}", chatType, peerUid, msgId, fileUuid));
    }

    [[nodiscard]] bool
    markGroupNotifySeen(const std::int64_t groupId, const std::string_view seq, const int type, const int status) {
        static auto* const sMutex  = new std::mutex{};
        static auto* const sRecent = new std::deque<std::string>{};
        return markBoundedSeen(*sMutex, *sRecent, std::format("{}:{}:{}:{}", groupId, seq, type, status));
    }

    [[nodiscard]] bool markFriendReqSeen(const std::string_view flag) {
        static auto* const sMutex  = new std::mutex{};
        static auto* const sRecent = new std::deque<std::string>{};
        return markBoundedSeen(*sMutex, *sRecent, flag);
    }

    [[nodiscard]] bool markGroupMuteSeen(const std::int64_t groupId, const std::string_view uid, const bool muted) {
        static auto* const sMutex  = new std::mutex{};
        static auto* const sRecent = new std::deque<std::string>{};
        const auto         bucket  = nowUnixSeconds() / 2;
        return markBoundedSeen(*sMutex, *sRecent, std::format("{}:{}:{}:{}", groupId, uid, muted ? 1 : 0, bucket));
    }

    [[nodiscard]] auto normalizePathKey(const std::string_view raw) -> std::string {
        std::string out;
        out.reserve(raw.size());
        for (const char ch: raw) {
            out.push_back(ch == '\\' ? '/' : ch);
        }
        return out;
    }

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

    [[nodiscard]] auto sanitizeEventText(const std::string_view text, const std::size_t maxLen = 512) -> std::string {
        std::string out;
        out.reserve((std::min) (text.size(), maxLen));
        for (const char ch: text) {
            if (out.size() >= maxLen) {
                out.append("...");
                break;
            }
            if (ch == '\r') {
                continue;
            }
            if (ch == '\n') {
                out.append("\\n");
            } else {
                out.push_back(ch);
            }
        }
        return out;
    }

    [[nodiscard]] auto fmtNamedId(const std::string_view name, const std::int64_t id) -> std::string {
        if (!name.empty()) {
            return std::format("{}({})", sanitizeEventText(name, 48), id);
        }
        return std::to_string(id);
    }

    [[nodiscard]] auto fmtGroupTag(const std::string_view groupName, const std::int64_t groupId) -> std::string {
        if (!groupName.empty()) {
            return std::format("[Group: {}({})]", sanitizeEventText(groupName, 48), groupId);
        }
        return std::format("[Group: {}]", groupId);
    }

    [[nodiscard]] auto summarizeSegments(const CloverNT::Event::MessageEvent& ev) -> std::string {
        std::string buf;
        if (ev.quote && ev.quote->messageId != 0) {
            buf.append(std::format("[reply:{}] ", ev.quote->messageId));
        }
        for (const auto& seg: ev.segments) {
            if (seg.type == "text") {
                buf.append(seg.text.value_or(""));
            } else if (seg.type == "atAll") {
                buf.append("[@all]");
            } else if (seg.type == "at") {
                buf.append(std::format("[@{}]", seg.uin.value_or(0)));
            } else if (seg.type == "reply") {
                buf.append(std::format("[reply:{}]", seg.id.value_or("")));
            } else if (seg.type == "face") {
                buf.append(std::format("[face:{}]", seg.id.value_or("")));
            } else if (seg.type == "image" || seg.type == "mface" || seg.type == "marketFace") {
                buf.append("[image]");
            } else if (seg.type == "record") {
                buf.append("[record]");
            } else if (seg.type == "video") {
                buf.append("[video]");
            } else if (seg.type == "file") {
                buf.append(std::format("[file:{}]", seg.name.value_or("")));
            } else {
                buf.append(std::format("[{}]", seg.type));
            }
        }
        if (buf.empty()) {
            buf = ev.rawText;
        }
        return sanitizeEventText(buf);
    }

    template <CloverNT::Event::Detail::IsEventTopic Topic>
    void logRoutedEvent(const typename Topic::Payload& ev) {
        if (!Host::eventLogEnabled()) {
            return;
        }
        namespace Evs = CloverNT::Event::Events;

        if constexpr (std::same_as<Topic, Evs::Message>) {
            const auto sender = fmtNamedId(!ev.senderCard.empty() ? ev.senderCard : ev.senderName, ev.senderUin);
            if (ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Group)) {
                msgLogger().info("{} {} -> {} ({})",
                                 fmtGroupTag(ev.groupName, ev.groupId),
                                 sender,
                                 summarizeSegments(ev),
                                 ev.messageId);
            } else {
                const auto tag = ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp) ? "Temp" : "Private";
                msgLogger().info("[{}: {}] -> {} ({})", tag, sender, summarizeSegments(ev), ev.messageId);
            }
        } else if constexpr (std::same_as<Topic, Evs::MessageSent>) {
            if (ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Group)) {
                msgLogger().info(
                        "{} <- {} ({})", fmtGroupTag(ev.groupName, ev.groupId), summarizeSegments(ev), ev.messageId);
            } else {
                const auto tag  = ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp) ? "Temp" : "Private";
                const auto peer = fmtNamedId(ev.groupName, ev.peerUin > 0 ? ev.peerUin : ev.senderUin);
                msgLogger().info("[{}: {}] <- {} ({})", tag, peer, summarizeSegments(ev), ev.messageId);
            }
        } else if constexpr (std::same_as<Topic, Evs::MessageRecalled>) {
            if (ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Group) || ev.groupId > 0) {
                if (ev.operatorUin > 0 && ev.operatorUin != ev.senderUin) {
                    noticeLogger().info("[Group: {}] Recall: {} (by {}, id={})",
                                        ev.groupId,
                                        ev.senderUin,
                                        ev.operatorUin,
                                        ev.messageId);
                } else {
                    noticeLogger().info("[Group: {}] Recall: {} (id={})", ev.groupId, ev.senderUin, ev.messageId);
                }
            } else {
                noticeLogger().info("[Private: {}] Recall (id={})", ev.senderUin, ev.messageId);
            }
        } else if constexpr (std::same_as<Topic, Evs::GroupMemberIncrease>) {
            if (ev.operatorUin > 0) {
                noticeLogger().info("[Group: {}] +{} ({}, by {})", ev.groupId, ev.userUin, ev.subType, ev.operatorUin);
            } else {
                noticeLogger().info("[Group: {}] +{} ({})", ev.groupId, ev.userUin, ev.subType);
            }
        } else if constexpr (std::same_as<Topic, Evs::GroupMemberDecrease>) {
            if (ev.operatorUin > 0 && ev.operatorUin != ev.userUin) {
                noticeLogger().info("[Group: {}] -{} ({}, by {})", ev.groupId, ev.userUin, ev.subType, ev.operatorUin);
            } else {
                noticeLogger().info("[Group: {}] -{} ({})", ev.groupId, ev.userUin, ev.subType);
            }
        } else if constexpr (std::same_as<Topic, Evs::GroupAdminChange>) {
            noticeLogger().info("[Group: {}] Admin: {}{}", ev.groupId, ev.enabled ? '+' : '-', ev.userUin);
        } else if constexpr (std::same_as<Topic, Evs::GroupMute>) {
            if (ev.durationSeconds > 0) {
                noticeLogger().info(
                        "[Group: {}] Mute: {} {}s (by {})", ev.groupId, ev.userUin, ev.durationSeconds, ev.operatorUin);
            } else {
                noticeLogger().info("[Group: {}] Unmute: {} (by {})", ev.groupId, ev.userUin, ev.operatorUin);
            }
        } else if constexpr (std::same_as<Topic, Evs::GroupWholeMute>) {
            noticeLogger().info(
                    "[Group: {}] WholeMute: {} (by {})", ev.groupId, ev.enabled ? "on" : "off", ev.operatorUin);
        } else if constexpr (std::same_as<Topic, Evs::GroupNameChange>) {
            noticeLogger().info("[Group: {}] Rename -> \"{}\" (by {})",
                                ev.groupId,
                                sanitizeEventText(ev.newName, 64),
                                ev.operatorUin);
        } else if constexpr (std::same_as<Topic, Evs::GroupCardChange>) {
            noticeLogger().info(R"([Group: {}] Card: {} "{}" -> "{}")",
                                ev.groupId,
                                ev.userUin,
                                sanitizeEventText(ev.oldCard, 48),
                                sanitizeEventText(ev.newCard, 48));
        } else if constexpr (std::same_as<Topic, Evs::GroupTitleChange>) {
            noticeLogger().info(
                    "[Group: {}] Title: {} -> \"{}\"", ev.groupId, ev.userUin, sanitizeEventText(ev.title, 48));
        } else if constexpr (std::same_as<Topic, Evs::GroupEssenceChange>) {
            noticeLogger().info("[Group: {}] Essence: {}{} (by {})",
                                ev.groupId,
                                ev.added ? '+' : '-',
                                ev.messageId,
                                ev.operatorUin);
        } else if constexpr (std::same_as<Topic, Evs::GroupReaction>) {
            noticeLogger().info("[Group: {}] Reaction: {} {}[{}] (id={})",
                                ev.groupId,
                                ev.operatorUin,
                                ev.added ? '+' : '-',
                                ev.emojiId,
                                ev.messageId);
        } else if constexpr (std::same_as<Topic, Evs::GroupPoke>) {
            noticeLogger().info("[Group: {}] Poke: {} -> {}", ev.groupId, ev.senderUin, ev.targetUin);
        } else if constexpr (std::same_as<Topic, Evs::FriendPoke>) {
            noticeLogger().info("[Private: {}] Poke -> {}", ev.senderUin, ev.targetUin);
        } else if constexpr (std::same_as<Topic, Evs::GroupFileUpload>) {
            noticeLogger().info("[Group: {}] File: {} -> {} ({}B)",
                                ev.groupId,
                                ev.userUin,
                                sanitizeEventText(ev.fileName, 96),
                                ev.fileSize);
        } else if constexpr (std::same_as<Topic, Evs::FriendFileUpload>) {
            noticeLogger().info(
                    "[Private: {}] File -> {} ({}B)", ev.userUin, sanitizeEventText(ev.fileName, 96), ev.fileSize);
        } else if constexpr (std::same_as<Topic, Evs::GroupLuckyKing>) {
            noticeLogger().info("[Group: {}] LuckyKing: {} (from {})", ev.groupId, ev.targetUin, ev.senderUin);
        } else if constexpr (std::same_as<Topic, Evs::GroupDisband>) {
            noticeLogger().info("[Group: {}] Disband (by {})", ev.groupId, ev.operatorUin);
        } else if constexpr (std::same_as<Topic, Evs::FriendAdd>) {
            noticeLogger().info("[Friend] +{}", fmtNamedId(ev.nickname, ev.userUin));
        } else if constexpr (std::same_as<Topic, Evs::FriendDelete>) {
            noticeLogger().info("[Friend] -{}", ev.userUin);
        } else if constexpr (std::same_as<Topic, Evs::ProfileLike>) {
            noticeLogger().info("[ProfileLike] {} x{}", fmtNamedId(ev.operatorNick, ev.operatorUin), ev.count);
        } else if constexpr (std::same_as<Topic, Evs::FriendRequest>) {
            requestLogger().info("[Friend] {}: \"{}\" (flag={})",
                                 fmtNamedId(ev.initiatorName, ev.initiatorUin),
                                 sanitizeEventText(ev.comment, 96),
                                 ev.flag);
        } else if constexpr (std::same_as<Topic, Evs::GroupRequest>) {
            requestLogger().info("{} {} ({}): \"{}\" (flag={})",
                                 fmtGroupTag(ev.groupName, ev.groupId),
                                 fmtNamedId(ev.initiatorName, ev.initiatorUin),
                                 ev.subType,
                                 sanitizeEventText(ev.comment, 96),
                                 ev.flag);
        }
    }

    template <CloverNT::Event::Detail::IsEventTopic Topic>
    auto emitNtEvent(const typename Topic::Payload& ev) -> Expected<bool> {
        logRoutedEvent<Topic>(ev);
        return NtEventRouterAccess::publish<Topic>(ev);
    }

    void upsertAndDiffGroupObject(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj) {
        bool       hasRole = false;
        const auto grp     = parseGroupObject(isolate, ctx, obj, &hasRole);
        if (grp.groupId <= 0) {
            return;
        }
        if (const auto status = toInt32(ctx, getProp(ctx, obj, "groupStatus"), 0); status == 1 || status == 2) {
            NtStore::instance().removeGroup(grp.groupId);
            return;
        }
        const auto prev = NtStore::instance().getGroup(grp.groupId);
        NtStore::instance().upsertGroup(grp, hasRole);
        if (const auto stored = NtStore::instance().getGroup(grp.groupId)) {
            NtEventRouter::instance().fulfillGroupDetailChange(*stored);
        } else {
            NtEventRouter::instance().fulfillGroupDetailChange(grp);
        }
        if (!prev) {
            return;
        }
        const auto now = nowUnixSeconds();
        if (!grp.groupName.empty() && !prev->groupName.empty() && grp.groupName != prev->groupName) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupNameChange>(CloverNT::Event::GroupNameChangeEvent{
                    .groupId     = grp.groupId,
                    .operatorUin = 0,
                    .newName     = grp.groupName,
                    .timestamp   = now,
            });
        }
        if (grp.wholeMuted != prev->wholeMuted) {
            (void) emitNtEvent<CloverNT::Event::Events::GroupWholeMute>(CloverNT::Event::GroupWholeMuteEvent{
                    .groupId     = grp.groupId,
                    .operatorUin = 0,
                    .operatorUid = {},
                    .enabled     = grp.wholeMuted,
                    .timestamp   = now,
            });
        }
    }

    void inspectGrayTipAndFileElements(v8::Isolate*             isolate,
                                       v8::Local<v8::Context>   ctx,
                                       v8::Local<v8::Object>    rawMsg,
                                       const Nt::MessageRecord& hydrated) {
        const auto elemsVal = getProp(ctx, rawMsg, "elements");
        if (!elemsVal->IsArray()) {
            return;
        }
        const auto elems = elemsVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < elems->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!elems->Get(ctx, i).ToLocal(&v) || !v->IsObject()) {
                continue;
            }
            const auto el = v.As<v8::Object>();

            if (const int elemType = toInt32(ctx, getProp(ctx, el, "elementType"), 0); elemType == 3) { // FileElement
                if (const auto self = NtStore::instance().getSelfAccount();
                    self.uin > 0 && hydrated.senderUin == self.uin) {
                    continue;
                }
                if (const auto fVal = getProp(ctx, el, "fileElement"); fVal->IsObject()) {
                    const auto fObj     = fVal.As<v8::Object>();
                    const auto fileUuid = toUtf8(isolate, getProp(ctx, fObj, "fileUuid"));
                    if (!markFileUploadSeen(hydrated.chatType, hydrated.peerUid, hydrated.msgId, fileUuid)) {
                        continue;
                    }
                    if (hydrated.chatType == 2) {
                        (void) emitNtEvent<CloverNT::Event::Events::GroupFileUpload>(
                                CloverNT::Event::GroupFileUploadEvent{
                                        .groupId   = hydrated.groupId,
                                        .userUin   = hydrated.senderUin,
                                        .fileId    = fileUuid,
                                        .fileName  = toUtf8(isolate, getProp(ctx, fObj, "fileName")),
                                        .fileSize  = toInt64(ctx, getProp(ctx, fObj, "fileSize")),
                                        .busId     = toInt32(ctx, getProp(ctx, fObj, "fileBizId"), 102),
                                        .timestamp = hydrated.timestamp,
                                });
                    } else if (hydrated.chatType == 1) {
                        (void) emitNtEvent<CloverNT::Event::Events::FriendFileUpload>(
                                CloverNT::Event::FriendFileUploadEvent{
                                        .userUin   = hydrated.senderUin,
                                        .fileId    = fileUuid,
                                        .fileName  = toUtf8(isolate, getProp(ctx, fObj, "fileName")),
                                        .fileSize  = toInt64(ctx, getProp(ctx, fObj, "fileSize")),
                                        .fileHash  = toUtf8(isolate, getProp(ctx, fObj, "fileMd5")),
                                        .timestamp = hydrated.timestamp,
                                });
                    }
                }
            } else if (elemType == 8) { // GrayTipElement
                const auto gVal = getProp(ctx, el, "grayTipElement");
                if (!gVal->IsObject())
                    continue;
                const auto gObj = gVal.As<v8::Object>();

                if (const int subType = toInt32(ctx, getProp(ctx, gObj, "subElementType"), 0);
                    subType == 1) { // revokeElement
                    if (const auto revVal = getProp(ctx, gObj, "revokeElement");
                        revVal->IsObject() &&
                        markRecallSeen(hydrated.chatType, hydrated.peerUid, hydrated.msgSeq, hydrated.msgId)) {
                        const auto revObj  = revVal.As<v8::Object>();
                        const auto opUid   = toUtf8(isolate, getProp(ctx, revObj, "operatorUid"));
                        const auto origUid = toUtf8(isolate, getProp(ctx, revObj, "origMsgSenderUid"));
                        const auto wording = toUtf8(isolate, getProp(ctx, revObj, "wording"));
                        (void) emitNtEvent<CloverNT::Event::Events::MessageRecalled>(
                                CloverNT::Event::MessageRecalledEvent{
                                        .messageId   = hydrated.messageId,
                                        .msgId       = hydrated.msgId,
                                        .msgSeq      = hydrated.msgSeq,
                                        .chatType    = hydrated.chatType,
                                        .peerUid     = hydrated.peerUid,
                                        .groupId     = hydrated.groupId,
                                        .senderUin   = resolveUinFromKernelSync(isolate, ctx, origUid),
                                        .senderUid   = origUid,
                                        .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                                        .operatorUid = opUid,
                                        .timestamp   = hydrated.timestamp,
                                        .wording     = wording,
                                });
                    }
                } else if (subType == 4 && hydrated.chatType == 2) { // groupElement (GroupGrayElementType)
                    if (const auto grpVal = getProp(ctx, gObj, "groupElement"); grpVal->IsObject()) {
                        const auto grpObj = grpVal.As<v8::Object>();
                        const int  gType  = toInt32(ctx, getProp(ctx, grpObj, "type"), 0);
                        const auto memUid = toUtf8(isolate, getProp(ctx, grpObj, "memberUid"));
                        const auto admUid = toUtf8(isolate, getProp(ctx, grpObj, "adminUid"));
                        if (gType == 1) { // kMemberAdd
                            std::string addedUid = memUid;
                            std::string opUid    = admUid;
                            std::string incSub   = "approve";
                            if (const auto maVal = getProp(ctx, grpObj, "memberAdd"); maVal->IsObject()) {
                                const auto maObj       = maVal.As<v8::Object>();
                                const int  showType    = toInt32(ctx, getProp(ctx, maObj, "showType"), 0);
                                auto       readUserUid = [&](const std::string_view key) -> std::string {
                                    if (const auto u = getProp(ctx, maObj, key); u->IsObject()) {
                                        return toUtf8(isolate, getProp(ctx, u.As<v8::Object>(), "uid"));
                                    }
                                    return {};
                                };
                                if (showType == 0) {
                                    addedUid = readUserUid("otherAdd");
                                } else if (showType == 1) {
                                    addedUid = NtStore::instance().getSelfAccount().uid;
                                } else if (showType == 2) {
                                    if (const auto sub = getProp(ctx, maObj, "otherAddByOtherQRCode");
                                        sub->IsObject()) {
                                        const auto sObj = sub.As<v8::Object>();
                                        if (const auto inv = getProp(ctx, sObj, "inviter"); inv->IsObject())
                                            opUid = toUtf8(isolate, getProp(ctx, inv.As<v8::Object>(), "uid"));
                                        if (const auto ivd = getProp(ctx, sObj, "invited"); ivd->IsObject())
                                            addedUid = toUtf8(isolate, getProp(ctx, ivd.As<v8::Object>(), "uid"));
                                    }
                                    incSub = "invite";
                                } else if (showType == 3) {
                                    addedUid = readUserUid("otherAddByYourQRCode");
                                    opUid    = NtStore::instance().getSelfAccount().uid;
                                    incSub   = "invite";
                                } else if (showType == 4 || showType == 6) {
                                    addedUid = NtStore::instance().getSelfAccount().uid;
                                    opUid    = readUserUid(showType == 4 ? "youAddByOtherQRCode" : "otherInviteYou");
                                    incSub   = "invite";
                                } else if (showType == 5) {
                                    if (const auto sub = getProp(ctx, maObj, "otherInviteOther"); sub->IsObject()) {
                                        const auto sObj = sub.As<v8::Object>();
                                        if (const auto inv = getProp(ctx, sObj, "inviter"); inv->IsObject())
                                            opUid = toUtf8(isolate, getProp(ctx, inv.As<v8::Object>(), "uid"));
                                        if (const auto ivd = getProp(ctx, sObj, "invited"); ivd->IsObject())
                                            addedUid = toUtf8(isolate, getProp(ctx, ivd.As<v8::Object>(), "uid"));
                                    }
                                    incSub = "invite";
                                } else if (showType == 7) {
                                    addedUid = readUserUid("youInviteOther");
                                    opUid    = NtStore::instance().getSelfAccount().uid;
                                    incSub   = "invite";
                                }
                            }
                            if (!addedUid.empty()) {
                                (void) emitNtEvent<CloverNT::Event::Events::GroupMemberIncrease>(
                                        CloverNT::Event::GroupMemberIncreaseEvent{
                                                .groupId     = hydrated.groupId,
                                                .userUin     = resolveUinFromKernelSync(isolate, ctx, addedUid),
                                                .userUid     = addedUid,
                                                .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                                                .operatorUid = opUid,
                                                .subType     = std::move(incSub),
                                                .timestamp   = hydrated.timestamp,
                                        });
                            }
                        } else if (gType == 2 || gType == 9 || gType == 10) { // kDisbanded / kBeRecycled
                            (void) emitNtEvent<CloverNT::Event::Events::GroupDisband>(
                                    CloverNT::Event::GroupDisbandEvent{
                                            .groupId     = hydrated.groupId,
                                            .operatorUin = resolveUinFromKernelSync(isolate, ctx, admUid),
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (gType == 3) { // kQuitted (self removed)
                            const auto self   = NtStore::instance().getSelfAccount();
                            const auto tgtUid = !memUid.empty() ? memUid : self.uid;
                            const auto tgtUin = tgtUid == self.uid && self.uin > 0
                                                        ? self.uin
                                                        : resolveUinFromKernelSync(isolate, ctx, tgtUid);
                            (void) emitNtEvent<CloverNT::Event::Events::GroupMemberDecrease>(
                                    CloverNT::Event::GroupMemberDecreaseEvent{
                                            .groupId     = hydrated.groupId,
                                            .userUin     = tgtUin,
                                            .userUid     = tgtUid,
                                            .operatorUin = resolveUinFromKernelSync(isolate, ctx, admUid),
                                            .operatorUid = admUid,
                                            .subType     = (tgtUid == self.uid) ? "kick_me" : "kick",
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (gType == 5) { // kGroupNameModified
                            const auto newName = toUtf8(isolate, getProp(ctx, grpObj, "groupName"));
                            const auto opUid   = !memUid.empty() ? memUid : admUid;
                            if (!newName.empty()) {
                                (void) emitNtEvent<CloverNT::Event::Events::GroupNameChange>(
                                        CloverNT::Event::GroupNameChangeEvent{
                                                .groupId     = hydrated.groupId,
                                                .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                                                .newName     = newName,
                                                .timestamp   = hydrated.timestamp,
                                        });
                            }
                        } else if (gType == 8) { // kShutUp
                            if (const auto shutVal = getProp(ctx, grpObj, "shutUp"); shutVal->IsObject()) {
                                const auto  shutObj  = shutVal.As<v8::Object>();
                                const auto  duration = toInt64(ctx, getProp(ctx, shutObj, "duration"), 0);
                                std::string sAdmUid  = admUid;
                                std::string sMemUid;
                                if (const auto adm = getProp(ctx, shutObj, "admin"); adm->IsObject()) {
                                    sAdmUid = toUtf8(isolate, getProp(ctx, adm.As<v8::Object>(), "uid"));
                                }
                                if (const auto mem = getProp(ctx, shutObj, "member"); mem->IsObject()) {
                                    sMemUid = toUtf8(isolate, getProp(ctx, mem.As<v8::Object>(), "uid"));
                                }
                                if (!sMemUid.empty()) {
                                    if (markGroupMuteSeen(hydrated.groupId, sMemUid, duration > 0)) {
                                        (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(
                                                CloverNT::Event::GroupMuteEvent{
                                                        .groupId     = hydrated.groupId,
                                                        .userUin     = resolveUinFromKernelSync(isolate, ctx, sMemUid),
                                                        .userUid     = sMemUid,
                                                        .operatorUin = resolveUinFromKernelSync(isolate, ctx, sAdmUid),
                                                        .operatorUid = sAdmUid,
                                                        .durationSeconds = duration > 0 ? duration : 0,
                                                        .timestamp       = hydrated.timestamp,
                                                });
                                    }
                                } else {
                                    (void) emitNtEvent<CloverNT::Event::Events::GroupWholeMute>(
                                            CloverNT::Event::GroupWholeMuteEvent{
                                                    .groupId     = hydrated.groupId,
                                                    .operatorUin = resolveUinFromKernelSync(isolate, ctx, sAdmUid),
                                                    .operatorUid = sAdmUid,
                                                    .enabled     = duration > 0,
                                                    .timestamp   = hydrated.timestamp,
                                            });
                                }
                            }
                        }
                    }
                } else if (subType == 5) { // buddyElement (type == 1: kNewBuddy)
                    const auto budVal = getProp(ctx, gObj, "buddyElement");
                    if (budVal->IsObject()) {
                        const auto bObj = budVal.As<v8::Object>();
                        if (toInt32(ctx, getProp(ctx, bObj, "type"), 0) == 1) {
                            std::string uid  = hydrated.peerUid;
                            std::string nick = hydrated.senderName;
                            if (const auto elemVal = getProp(ctx, bObj, "elem"); elemVal->IsObject()) {
                                if (auto bNick = toUtf8(isolate, getProp(ctx, elemVal.As<v8::Object>(), "friendNick"));
                                    !bNick.empty()) {
                                    nick = std::move(bNick);
                                }
                            }
                            const auto uin = resolveUinFromKernelSync(isolate, ctx, uid);
                            if (uin > 0 || !uid.empty()) {
                                (void) emitNtEvent<CloverNT::Event::Events::FriendAdd>(CloverNT::Event::FriendAddEvent{
                                        .userUin   = uin,
                                        .userUid   = std::move(uid),
                                        .nickname  = std::move(nick),
                                        .timestamp = hydrated.timestamp,
                                });
                            }
                        }
                    }
                } else if (subType == 7 && hydrated.chatType == 2) { // essenceElement
                    if (const auto essVal = getProp(ctx, gObj, "essenceElement"); essVal->IsObject()) {
                        const auto   essObj    = essVal.As<v8::Object>();
                        const auto   essSeq    = toInt64(ctx, getProp(ctx, essObj, "msgSeq"), 0);
                        const auto   opUin     = toInt64(ctx, getProp(ctx, essObj, "tinyId"), 0);
                        const bool   added     = toInt32(ctx, getProp(ctx, essObj, "isSetEssence"), 1) != 0;
                        std::int32_t shortId   = 0;
                        std::int64_t senderUin = 0;
                        if (essSeq > 0) {
                            if (const auto ref = NtStore::instance().lookupMessageBySeq(2, hydrated.peerUid, essSeq)) {
                                shortId   = ref->messageId;
                                senderUin = ref->senderUin;
                            }
                        }
                        (void) emitNtEvent<CloverNT::Event::Events::GroupEssenceChange>(
                                CloverNT::Event::GroupEssenceChangeEvent{
                                        .groupId     = hydrated.groupId,
                                        .messageId   = shortId,
                                        .msgSeq      = essSeq,
                                        .senderUin   = senderUin,
                                        .operatorUin = opUin,
                                        .added       = added,
                                        .timestamp   = hydrated.timestamp,
                                });
                    }
                } else if (subType == 17) { // jsonGrayTipElement (busiId 1061 = poke, 2401 = essence, 84 = luckyKing)
                    if (const auto jVal = getProp(ctx, gObj, "jsonGrayTipElement"); jVal->IsObject()) {
                        const auto jObj   = jVal.As<v8::Object>();
                        const auto busiId = toInt64(ctx, getProp(ctx, jObj, "busiId"));
                        const auto jStr   = toUtf8(isolate, getProp(ctx, jObj, "jsonStr"));
                        const auto parsed = nlohmann::json::parse(jStr, nullptr, false);
                        if (!parsed.is_object() || !parsed.contains("items") || !parsed["items"].is_array()) {
                            continue;
                        }
                        auto extractQqItemUin = [&](const nlohmann::json& it) -> std::int64_t {
                            if (it.contains("uin")) {
                                if (it["uin"].is_number_integer())
                                    return it["uin"].get<std::int64_t>();
                                if (it["uin"].is_string()) {
                                    try {
                                        return std::stoll(it["uin"].get<std::string>());
                                    } catch (...) {}
                                }
                            }
                            const auto uid = it.value("uid", "");
                            return !uid.empty() ? resolveUinFromKernelSync(isolate, ctx, uid) : 0;
                        };

                        if (busiId == 1061) {
                            std::vector<std::int64_t> uins;
                            std::string               action = "戳了戳";
                            std::string               suffix;
                            for (const auto& it: parsed["items"]) {
                                if (!it.is_object())
                                    continue;
                                if (const auto type = it.value("type", ""); type == "qq") {
                                    uins.push_back(extractQqItemUin(it));
                                } else if (type == "nor" && uins.size() == 1) {
                                    action = it.value("txt", action);
                                } else if (type == "nor" && uins.size() >= 2) {
                                    suffix += it.value("txt", "");
                                }
                            }
                            if (uins.size() >= 2) {
                                if (hydrated.chatType == 2) {
                                    (void) emitNtEvent<CloverNT::Event::Events::GroupPoke>(
                                            CloverNT::Event::GroupPokeEvent{
                                                    .groupId   = hydrated.groupId,
                                                    .senderUin = uins[0],
                                                    .targetUin = uins[1],
                                                    .action    = std::move(action),
                                                    .suffix    = std::move(suffix),
                                                    .timestamp = hydrated.timestamp,
                                            });
                                } else {
                                    (void) emitNtEvent<CloverNT::Event::Events::FriendPoke>(
                                            CloverNT::Event::FriendPokeEvent{
                                                    .senderUin = uins[0],
                                                    .targetUin = uins[1],
                                                    .action    = std::move(action),
                                                    .suffix    = std::move(suffix),
                                                    .timestamp = hydrated.timestamp,
                                            });
                                }
                            }
                        } else if (busiId == 2401 && hydrated.chatType == 2) { // Group essence gray tip
                            std::vector<std::int64_t> uins;
                            std::int64_t              essSeq = 0;
                            bool                      added  = jStr.find("移出") == std::string::npos;
                            for (const auto& it: parsed["items"]) {
                                if (!it.is_object())
                                    continue;
                                if (it.value("type", "") == "qq") {
                                    uins.push_back(extractQqItemUin(it));
                                }
                                if (it.contains("jp") && it["jp"].is_string()) {
                                    const auto jp  = it["jp"].get<std::string>();
                                    auto       pos = jp.find("msgSeq=");
                                    if (pos == std::string::npos) {
                                        pos = jp.find("msgseq=");
                                    }
                                    if (pos != std::string::npos) {
                                        const auto valSv = std::string_view{jp}.substr(pos + 7);
                                        const auto amp   = valSv.find('&');
                                        const auto numSv = amp != std::string_view::npos ? valSv.substr(0, amp) : valSv;
                                        (void) std::from_chars(numSv.data(), numSv.data() + numSv.size(), essSeq);
                                    }
                                }
                            }
                            std::int32_t shortId = 0;
                            if (essSeq > 0) {
                                if (const auto ref =
                                            NtStore::instance().lookupMessageBySeq(2, hydrated.peerUid, essSeq)) {
                                    shortId = ref->messageId;
                                }
                            }
                            (void) emitNtEvent<CloverNT::Event::Events::GroupEssenceChange>(
                                    CloverNT::Event::GroupEssenceChangeEvent{
                                            .groupId     = hydrated.groupId,
                                            .messageId   = shortId,
                                            .msgSeq      = essSeq,
                                            .senderUin   = uins.size() >= 2 ? uins[1] : 0,
                                            .operatorUin = !uins.empty() ? uins[0] : 0,
                                            .added       = added,
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (busiId == 84 && hydrated.chatType == 2) { // RedBag LuckyKing gray tip
                            std::vector<std::int64_t> uins;
                            for (const auto& it: parsed["items"]) {
                                if (it.is_object() && it.value("type", "") == "qq") {
                                    uins.push_back(extractQqItemUin(it));
                                }
                            }
                            if (uins.size() >= 2 && jStr.find("运气王") != std::string::npos) {
                                (void) emitNtEvent<CloverNT::Event::Events::GroupLuckyKing>(
                                        CloverNT::Event::GroupLuckyKingEvent{
                                                .groupId   = hydrated.groupId,
                                                .senderUin = uins[1],
                                                .targetUin = uins[0],
                                                .timestamp = hydrated.timestamp,
                                        });
                            }
                        }
                    }
                }
            }
        }
    }

    void onMsgArrayReceived(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsArray()) {
            return;
        }
        const auto arr = info[0].As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                continue;
            }
            const auto rawMsg   = item.As<v8::Object>();
            const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, rawMsg);
            inspectGrayTipAndFileElements(isolate, ctx, rawMsg, hydrated);

            if (hydrated.segments.empty()) {
                continue;
            }

            NtStore::instance().incrementReceived();
            auto ev = Codec::toMessageEvent(hydrated);
            if (const auto self = NtStore::instance().getSelfAccount(); self.uin > 0 && ev.senderUin == self.uin) {
                if (markSentMsgSeen(ev.msgId)) {
                    (void) emitNtEvent<CloverNT::Event::Events::MessageSent>(ev);
                }
                continue;
            }

            const auto res = emitNtEvent<CloverNT::Event::Events::Message>(ev);
            if (res && *res) {
                continue;
            }
            if (ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Group)) {
                (void) NtEventRouterAccess::publish<CloverNT::Event::Events::GroupMessage>(ev);
            } else if (ev.chatType == static_cast<std::int32_t>(Nt::ChatType::Temp)) {
                (void) NtEventRouterAccess::publish<CloverNT::Event::Events::TempMessage>(ev);
            } else {
                (void) NtEventRouterAccess::publish<CloverNT::Event::Events::PrivateMessage>(ev);
            }
        }
    }

    void onOnlineOrOfflineFileMsgCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsArray()) {
            return;
        }
        const auto arr = info[0].As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                continue;
            const auto rawMsg   = item.As<v8::Object>();
            const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, rawMsg);
            inspectGrayTipAndFileElements(isolate, ctx, rawMsg, hydrated);
        }
    }

    void onAddSendMsgReceived(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, info[0].As<v8::Object>());
        NtEventRouter::instance().fulfillAddedSendMsg(hydrated);
        if (!hydrated.segments.empty()) {
            const auto ev = Codec::toMessageEvent(hydrated);
            if (markSentMsgSeen(ev.msgId)) {
                NtStore::instance().incrementSent();
                (void) emitNtEvent<CloverNT::Event::Events::MessageSent>(ev);
            }
        }
    }

    void onMsgRecallCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 3) {
            return;
        }
        const auto chatType = toInt32(ctx, info[0], 0);
        const auto peerUid  = toUtf8(isolate, info[1]);
        const auto seq      = toInt64(ctx, info[2], 0);
        if (peerUid.empty() || seq <= 0) {
            return;
        }
        const auto stored = NtStore::instance().lookupMessageBySeq(chatType, peerUid, seq);
        const auto msgId  = stored ? stored->msgId : std::string{};
        if (!markRecallSeen(chatType, peerUid, seq, msgId)) {
            return;
        }
        std::int64_t groupId = stored ? stored->groupId : 0;
        if (groupId == 0 && chatType == 2) {
            try {
                groupId = std::stoll(peerUid);
            } catch (...) {}
        }
        const auto senderUid = stored ? stored->senderUid : std::string{};
        const auto senderUin =
                stored ? stored->senderUin : (chatType == 1 ? resolveUinFromKernelSync(isolate, ctx, peerUid) : 0);
        (void) emitNtEvent<CloverNT::Event::Events::MessageRecalled>(CloverNT::Event::MessageRecalledEvent{
                .messageId   = stored ? stored->messageId : 0,
                .msgId       = msgId,
                .msgSeq      = seq,
                .chatType    = chatType,
                .peerUid     = peerUid,
                .groupId     = groupId,
                .senderUin   = senderUin,
                .senderUid   = senderUid,
                .operatorUin = 0,
                .operatorUid = {},
                .timestamp   = nowUnixSeconds(),
                .wording     = {},
        });
    }

    void onInputStatusPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto obj = info[0].As<v8::Object>();
        if (const auto eventType = toInt32(ctx, getProp(ctx, obj, "eventType"), 1);
            eventType != 1) { // 1 = typing, 2 = stop typing
            return;
        }
        const auto   fromStr = toUtf8(isolate, getProp(ctx, obj, "fromUin"));
        std::int64_t uin     = 0;
        std::string  uid;
        if (!fromStr.empty()) {
            const auto [ptr, ec] = std::from_chars(fromStr.data(), fromStr.data() + fromStr.size(), uin);
            if (ec == std::errc{} && ptr == fromStr.data() + fromStr.size() && uin > 0) {
                uid = resolveUidFromKernelSync(isolate, ctx, uin);
            } else {
                uid = fromStr;
                uin = resolveUinFromKernelSync(isolate, ctx, uid);
            }
        }
        const auto ts = toInt64(ctx, getProp(ctx, obj, "timestamp"), 0);
        if (uin > 0 || !uid.empty()) {
            (void) emitNtEvent<CloverNT::Event::Events::FriendTyping>(CloverNT::Event::FriendTypingEvent{
                    .userUin   = uin,
                    .userUid   = std::move(uid),
                    .timestamp = ts > 0 ? ts : nowUnixSeconds(),
            });
        }
    }

    void onKickedOffLineCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        NtStore::instance().setOnline(false);
        CloverNT::Event::KickedOfflineEvent ev{};
        if (info.Length() >= 1 && info[0]->IsObject()) {
            const auto obj = info[0].As<v8::Object>();
            ev.reason      = toInt32(ctx, getProp(ctx, obj, "kickedType"));
            ev.tipsTitle   = toUtf8(isolate, getProp(ctx, obj, "tipsTitle"));
            ev.tipsContent = toUtf8(isolate, getProp(ctx, obj, "tipsDesc"));
        }
        routerLogger().warn(R"(Session terminated by remote host (reason={}, title="{}", detail="{}"))",
                            ev.reason,
                            ev.tipsTitle,
                            ev.tipsContent);
        (void) NtEventRouterAccess::publish<CloverNT::Event::Events::KickedOffline>(ev);
    }

    void onBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto data    = info[0].As<v8::Object>();
        const auto reqsVal = getProp(ctx, data, "buddyReqs");
        if (!reqsVal->IsArray()) {
            return;
        }
        const auto                         reqs = reqsVal.As<v8::Array>();
        std::vector<Nt::FriendRequestInfo> allReqs;
        std::vector<Nt::FriendRequestInfo> pendingOut;
        std::unordered_set<std::string>    pendingFlags;
        allReqs.reserve(reqs->Length());
        for (std::uint32_t i = 0; i < reqs->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!reqs->Get(ctx, i).ToLocal(&v) || !v->IsObject())
                continue;
            const auto r         = v.As<v8::Object>();
            const auto friendUid = toUtf8(isolate, getProp(ctx, r, "friendUid"));
            if (friendUid.empty())
                continue;
            const auto reqTime     = toInt64(ctx, getProp(ctx, r, "reqTime"), 0);
            const int  reqType     = toInt32(ctx, getProp(ctx, r, "reqType"));
            const bool isDecided   = toBool(isolate, getProp(ctx, r, "isDecide"), false);
            const bool isInitiator = toBool(isolate, getProp(ctx, r, "isInitiator"), false);
            auto       source      = toUtf8(isolate, getProp(ctx, r, "addSource"));
            if (source.empty()) {
                source = toUtf8(isolate, getProp(ctx, r, "nameMore"));
            }
            Nt::FriendRequestInfo req{
                    .flag          = std::format("friend:{}:{}", friendUid, reqTime),
                    .initiatorUid  = friendUid,
                    .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, friendUid),
                    .initiatorName = toUtf8(isolate, getProp(ctx, r, "friendNick")),
                    .comment       = toUtf8(isolate, getProp(ctx, r, "extWords")),
                    .source        = std::move(source),
                    .timestamp     = reqTime,
                    .state         = reqType,
            };
            const bool isPending = !isInitiator && !isDecided && (reqType == 1 || reqType == 9);
            if (isPending) {
                pendingFlags.insert(req.flag);
                pendingOut.push_back(req);
                if (markFriendReqSeen(req.flag)) {
                    (void) emitNtEvent<CloverNT::Event::Events::FriendRequest>(req);
                }
            }
            allReqs.push_back(std::move(req));
        }
        NtStore::instance().replaceFriendRequests(std::move(allReqs), std::move(pendingFlags));
        NtEventRouter::instance().fulfillBuddyReqChange(pendingOut);
    }

    void onDoubtBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto data   = info[0].As<v8::Object>();
        const auto reqId  = toUtf8(isolate, getProp(ctx, data, "reqId"));
        const auto cookie = toUtf8(isolate, getProp(ctx, data, "cookie"));
        const auto arrVal = getProp(ctx, data, "doubtList");
        if (!arrVal->IsArray()) {
            return;
        }
        const auto                                   arr = arrVal.As<v8::Array>();
        std::vector<Nt::FriendRequestInfo>           parsed;
        std::unordered_map<std::string, std::string> groupCodes;
        parsed.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!arr->Get(ctx, i).ToLocal(&v) || !v->IsObject())
                continue;
            const auto r   = v.As<v8::Object>();
            const auto uid = toUtf8(isolate, getProp(ctx, r, "uid"));
            if (uid.empty())
                continue;
            const auto reqTime = toInt64(ctx, getProp(ctx, r, "reqTime"), 0);
            auto       comment = toUtf8(isolate, getProp(ctx, r, "msg"));
            if (comment.empty()) {
                comment = toUtf8(isolate, getProp(ctx, r, "reason"));
            }
            auto groupCode = toUtf8(isolate, getProp(ctx, r, "groupCode"));
            if (!groupCode.empty() && groupCode != "0") {
                groupCodes[uid] = groupCode;
            }
            Nt::FriendRequestInfo req{
                    .flag          = std::format("doubt:{}:{}", uid, reqTime),
                    .initiatorUid  = uid,
                    .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, uid),
                    .initiatorName = toUtf8(isolate, getProp(ctx, r, "nick")),
                    .comment       = std::move(comment),
                    .source        = toUtf8(isolate, getProp(ctx, r, "source")),
                    .timestamp     = reqTime,
                    .state         = 0,
            };
            parsed.push_back(std::move(req));
        }
        if (cookie.empty()) {
            NtStore::instance().replaceDoubtFriendRequests(parsed, std::move(groupCodes));
        } else {
            for (const auto& req: parsed) {
                const auto gcIt = groupCodes.find(req.initiatorUid);
                NtStore::instance().upsertDoubtFriendRequest(
                        req, gcIt != groupCodes.end() ? std::string_view{gcIt->second} : std::string_view{});
            }
        }
        NtEventRouter::instance().fulfillDoubtBuddyReqChange(reqId, NtStore::instance().listDoubtFriendRequests());
    }

    void onBuddyDeletedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1) {
            return;
        }
        const auto uid = toUtf8(isolate, info[0]);
        if (uid.empty()) {
            return;
        }
        const auto uin = resolveUinFromKernelSync(isolate, ctx, uid);
        (void) emitNtEvent<CloverNT::Event::Events::FriendDelete>(CloverNT::Event::FriendDeleteEvent{
                .userUin   = uin,
                .userUid   = uid,
                .timestamp = nowUnixSeconds(),
        });
    }

    void onGroupNotifiesUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        const bool doubt = (info.Length() >= 1 && info[0]->IsBoolean()) ? info[0]->BooleanValue(isolate) : false;
        v8::Local<v8::Array> notifies;
        for (int a = 0; a < info.Length(); ++a) {
            if (info[a]->IsArray()) {
                notifies = info[a].As<v8::Array>();
                break;
            }
        }
        if (notifies.IsEmpty()) {
            return;
        }
        for (std::uint32_t i = 0; i < notifies->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!notifies->Get(ctx, i).ToLocal(&v) || !v->IsObject())
                continue;
            const auto n      = v.As<v8::Object>();
            const auto seq    = toUtf8(isolate, getProp(ctx, n, "seq"));
            const int  type   = toInt32(ctx, getProp(ctx, n, "type"));
            const int  status = toInt32(ctx, getProp(ctx, n, "status"));

            std::int64_t groupId = 0;
            std::string  groupName;
            if (const auto grpVal = getProp(ctx, n, "group"); grpVal->IsObject()) {
                const auto grpObj  = grpVal.As<v8::Object>();
                const auto grpCode = toUtf8(isolate, getProp(ctx, grpObj, "groupCode"));
                groupName          = toUtf8(isolate, getProp(ctx, grpObj, "groupName"));
                (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), groupId);
            }
            if (!markGroupNotifySeen(groupId, seq, type, status)) {
                continue;
            }
            std::string u1Uid, u1Nick, u2Uid, u2Nick, actUid;
            if (const auto u1 = getProp(ctx, n, "user1"); u1->IsObject()) {
                u1Uid  = toUtf8(isolate, getProp(ctx, u1.As<v8::Object>(), "uid"));
                u1Nick = toUtf8(isolate, getProp(ctx, u1.As<v8::Object>(), "nickName"));
            }
            if (const auto u2 = getProp(ctx, n, "user2"); u2->IsObject()) {
                u2Uid  = toUtf8(isolate, getProp(ctx, u2.As<v8::Object>(), "uid"));
                u2Nick = toUtf8(isolate, getProp(ctx, u2.As<v8::Object>(), "nickName"));
            }
            if (const auto act = getProp(ctx, n, "actionUser"); act->IsObject()) {
                actUid = toUtf8(isolate, getProp(ctx, act.As<v8::Object>(), "uid"));
            }
            auto ts = toInt64(ctx, getProp(ctx, n, "actionTime"), 0);
            if (ts <= 0 && !seq.empty()) {
                std::int64_t seqVal = 0;
                if (std::from_chars(seq.data(), seq.data() + seq.size(), seqVal).ec == std::errc{} && seqVal > 0) {
                    ts = seqVal > 10'000'000'000'000LL ? (seqVal / 1'000'000LL)
                         : seqVal > 10'000'000'000LL   ? (seqVal / 1'000LL)
                                                       : seqVal;
                }
            }

            if (type == 1 || type == 5 || type == 7 || type == 17) {
                Nt::GroupRequestInfo req{
                        .flag          = std::format("group:{}:{}:{}:{}", groupId, seq, type, doubt ? 1 : 0),
                        .seq           = seq,
                        .groupId       = groupId,
                        .groupName     = groupName,
                        .subType       = (type == 7 || type == 17) ? "add" : "invite",
                        .initiatorUid  = u1Uid,
                        .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, u1Uid),
                        .initiatorName = u1Nick,
                        .invitorUid    = u2Uid,
                        .invitorUin    = resolveUinFromKernelSync(isolate, ctx, u2Uid),
                        .invitorName   = u2Nick,
                        .actorUin      = resolveUinFromKernelSync(isolate, ctx, actUid),
                        .comment       = toUtf8(isolate, getProp(ctx, n, "postscript")),
                        .timestamp     = ts,
                        .state         = status,
                };
                NtStore::instance().upsertGroupRequest(req);
                if (status == 1) {
                    (void) emitNtEvent<CloverNT::Event::Events::GroupRequest>(req);
                }
            } else if (type == 8 || type == 12 || type == 13) { // SetAdmin / CancelAdminNotify*
                const auto self   = NtStore::instance().getSelfAccount();
                const auto tgtUid = (type == 12 && u1Uid.empty()) ? self.uid : u1Uid;
                const auto tgtUin = (tgtUid == self.uid && self.uin > 0)
                                            ? self.uin
                                            : resolveUinFromKernelSync(isolate, ctx, tgtUid);
                (void) emitNtEvent<CloverNT::Event::Events::GroupAdminChange>(CloverNT::Event::GroupAdminChangeEvent{
                        .groupId   = groupId,
                        .userUin   = tgtUin,
                        .userUid   = tgtUid,
                        .enabled   = (type == 8),
                        .timestamp = ts > 0 ? ts : nowUnixSeconds(),
                });
            } else if (type == 9 || type == 10 ||
                       type == 11) { // kickMemberNotifyAdmin / KickMemberNotifyKicked / MemberLeaveNotifyAdmin
                const auto self   = NtStore::instance().getSelfAccount();
                const auto tgtUid = (type == 10 && u1Uid.empty()) ? self.uid : u1Uid;
                const auto tgtUin = (tgtUid == self.uid && self.uin > 0)
                                            ? self.uin
                                            : resolveUinFromKernelSync(isolate, ctx, tgtUid);
                const auto opUid  = !actUid.empty() ? actUid : u2Uid;
                (void) emitNtEvent<CloverNT::Event::Events::GroupMemberDecrease>(
                        CloverNT::Event::GroupMemberDecreaseEvent{
                                .groupId     = groupId,
                                .userUin     = tgtUin,
                                .userUid     = tgtUid,
                                .operatorUin = type == 11 ? 0 : resolveUinFromKernelSync(isolate, ctx, opUid),
                                .operatorUid = type == 11 ? std::string{} : opUid,
                                .subType     = type == 10 ? "kick_me" : (type == 9 ? "kick" : "leave"),
                                .timestamp   = ts > 0 ? ts : nowUnixSeconds(),
                        });
            } else if (type == 16) { // DestroyGroupNotifyAll
                const auto opUid = !actUid.empty() ? actUid : u1Uid;
                (void) emitNtEvent<CloverNT::Event::Events::GroupDisband>(CloverNT::Event::GroupDisbandEvent{
                        .groupId     = groupId,
                        .operatorUin = resolveUinFromKernelSync(isolate, ctx, opUid),
                        .timestamp   = ts > 0 ? ts : nowUnixSeconds(),
                });
            }
        }
    }

    [[nodiscard]] auto parseMemberInfoObj(v8::Isolate*                 isolate,
                                          const v8::Local<v8::Context> ctx,
                                          const std::int64_t           groupId,
                                          std::string                  fallbackUid,
                                          v8::Local<v8::Object>        o) -> std::optional<Nt::GroupMemberInfo> {
        if (toBool(isolate, getProp(ctx, o, "isDelete"), false)) {
            return std::nullopt;
        }
        Nt::GroupMemberInfo cur{};
        cur.groupId = groupId;
        cur.uid     = toUtf8(isolate, getProp(ctx, o, "uid"));
        if (cur.uid.empty()) {
            cur.uid = std::move(fallbackUid);
        }
        if (cur.uid.empty()) {
            return std::nullopt;
        }
        cur.uin = toInt64(ctx, getProp(ctx, o, "uin"));
        if (cur.uin == 0) {
            cur.uin = resolveUinFromKernelSync(isolate, ctx, cur.uid);
        } else {
            NtStore::instance().recordUidUin(cur.uid, cur.uin);
        }
        cur.nickname               = toUtf8(isolate, getProp(ctx, o, "nick"));
        cur.card                   = toUtf8(isolate, getProp(ctx, o, "cardName"));
        const int roleNum          = toInt32(ctx, getProp(ctx, o, "role"));
        cur.role                   = (roleNum == 4) ? "owner" : (roleNum == 3 ? "admin" : "member");
        cur.specialTitle           = toUtf8(isolate, getProp(ctx, o, "memberSpecialTitle"));
        cur.specialTitleExpireTime = toInt64(ctx, getProp(ctx, o, "specialTitleExpireTime"));
        cur.joinTime               = toInt64(ctx, getProp(ctx, o, "joinTime"));
        cur.lastSpeakTime          = toInt64(ctx, getProp(ctx, o, "lastSpeakTime"));
        cur.shutUpTimestamp        = toInt64(ctx, getProp(ctx, o, "shutUpTime"));
        cur.level      = toInt32(ctx, getProp(ctx, o, "memberRealLevel"), toInt32(ctx, getProp(ctx, o, "memberLevel")));
        cur.unfriendly = toInt32(ctx, getProp(ctx, o, "creditLevel"), 0) == 1;
        cur.cardChangeable = toBool(isolate, getProp(ctx, o, "userShowFlag"), true);
        if (cur.uin > 0) {
            cur.avatarUrl = formatUserAvatarUrl(cur.uin);
        }
        return cur;
    }

    void onMemberInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 3) {
            return;
        }
        const auto   grpStr  = toUtf8(isolate, info[0]);
        std::int64_t groupId = 0;
        (void) std::from_chars(grpStr.data(), grpStr.data() + grpStr.size(), groupId);
        if (groupId <= 0) {
            return;
        }
        const auto now = nowUnixSeconds();
        forEachV8MapOrObject(isolate, ctx, info[2], [&](std::string mapUid, v8::Local<v8::Value> val) {
            if (!val->IsObject())
                return;
            auto curOpt = parseMemberInfoObj(isolate, ctx, groupId, std::move(mapUid), val.As<v8::Object>());
            if (!curOpt) {
                return;
            }
            const auto& cur  = *curOpt;
            const auto  prev = NtStore::instance().upsertGroupMemberSnapshot(groupId, cur);
            if (!prev) {
                return;
            }
            if (prev->card != cur.card) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupCardChange>(CloverNT::Event::GroupCardChangeEvent{
                        .groupId   = groupId,
                        .userUin   = cur.uin,
                        .oldCard   = prev->card,
                        .newCard   = cur.card,
                        .timestamp = now,
                });
            }
            if (prev->specialTitle != cur.specialTitle) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupTitleChange>(CloverNT::Event::GroupTitleChangeEvent{
                        .groupId   = groupId,
                        .userUin   = cur.uin,
                        .title     = cur.specialTitle,
                        .timestamp = now,
                });
            }
            if (prev->role != cur.role && (prev->role == "admin" || cur.role == "admin")) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupAdminChange>(CloverNT::Event::GroupAdminChangeEvent{
                        .groupId   = groupId,
                        .userUin   = cur.uin,
                        .userUid   = cur.uid,
                        .enabled   = (cur.role == "admin"),
                        .timestamp = now,
                });
            }
            if (prev->shutUpTimestamp != cur.shutUpTimestamp) {
                const auto dur = cur.shutUpTimestamp > now ? (cur.shutUpTimestamp - now) : 0;
                if (markGroupMuteSeen(groupId, cur.uid, dur > 0)) {
                    (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(CloverNT::Event::GroupMuteEvent{
                            .groupId         = groupId,
                            .userUin         = cur.uin,
                            .userUid         = cur.uid,
                            .operatorUin     = 0,
                            .operatorUid     = {},
                            .durationSeconds = dur,
                            .timestamp       = now,
                    });
                }
            }
        });
    }

    void onShutUpMemberListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 2 || !info[1]->IsArray()) {
            return;
        }
        const auto   grpStr  = toUtf8(isolate, info[0]);
        std::int64_t groupId = 0;
        (void) std::from_chars(grpStr.data(), grpStr.data() + grpStr.size(), groupId);
        if (groupId <= 0)
            return;
        const auto                       now = nowUnixSeconds();
        const auto                       arr = info[1].As<v8::Array>();
        std::vector<Nt::GroupMemberInfo> activeMuted;
        activeMuted.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            auto memOpt = parseMemberInfoObj(isolate, ctx, groupId, {}, elem.As<v8::Object>());
            if (!memOpt)
                continue;
            auto       mem  = std::move(*memOpt);
            const auto prev = NtStore::instance().upsertGroupMemberSnapshot(groupId, mem);
            if ((!prev || prev->shutUpTimestamp != mem.shutUpTimestamp) && mem.shutUpTimestamp > now) {
                const auto dur = mem.shutUpTimestamp - now;
                if (markGroupMuteSeen(groupId, mem.uid, true)) {
                    (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(CloverNT::Event::GroupMuteEvent{
                            .groupId         = groupId,
                            .userUin         = mem.uin,
                            .userUid         = mem.uid,
                            .operatorUin     = 0,
                            .operatorUid     = {},
                            .durationSeconds = dur,
                            .timestamp       = now,
                    });
                }
            }
            if (mem.shutUpTimestamp > now) {
                activeMuted.push_back(std::move(mem));
            }
        }
        const auto unmuted = NtStore::instance().syncGroupShutUpMembers(groupId, activeMuted);
        for (const auto& um: unmuted) {
            const auto uin = um.uin > 0 ? um.uin : resolveUinFromKernelSync(isolate, ctx, um.uid);
            if (markGroupMuteSeen(groupId, um.uid, false)) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(CloverNT::Event::GroupMuteEvent{
                        .groupId         = groupId,
                        .userUin         = uin,
                        .userUid         = um.uid,
                        .operatorUin     = 0,
                        .operatorUid     = {},
                        .durationSeconds = 0,
                        .timestamp       = now,
                });
            }
        }
        NtEventRouter::instance().fulfillGroupShutUpList(groupId, activeMuted);
    }

    void onSearchMemberChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        std::string           sceneId;
        v8::Local<v8::Value>  infosVal;
        if (info.Length() >= 1 && info[0]->IsString()) {
            sceneId = toUtf8(isolate, info[0]);
            if (info.Length() >= 3) {
                infosVal = info[2];
            }
        } else if (info.Length() >= 1 && info[0]->IsObject()) {
            const auto o = info[0].As<v8::Object>();
            sceneId      = toUtf8(isolate, getProp(ctx, o, "sceneId"));
            infosVal     = getProp(ctx, o, "infos");
        }
        if (sceneId.empty()) {
            return;
        }
        std::vector<Nt::GroupMemberInfo> out;
        if (!infosVal.IsEmpty()) {
            forEachV8MapOrObject(isolate, ctx, infosVal, [&](std::string mapUid, v8::Local<v8::Value> val) {
                if (!val->IsObject())
                    return;
                const auto o = val.As<v8::Object>();
                if (auto memOpt = parseMemberInfoObj(isolate, ctx, 0, std::move(mapUid), o)) {
                    if (const auto base = queryCachedBaseProfileSync(isolate, ctx, memOpt->uid)) {
                        memOpt->sex = base->sex;
                        memOpt->age = base->age;
                    }
                    out.push_back(std::move(*memOpt));
                }
            });
        }
        NtEventRouter::instance().fulfillGroupMemberSearch(sceneId, std::move(out));
    }

    void scheduleJsTimeout(v8::Isolate*                 isolate,
                           const v8::Local<v8::Context> ctx,
                           const std::uint32_t          timeoutMs,
                           std::function<void()>        onTimeout) {
        if (isolate == nullptr || ctx.IsEmpty() || !onTimeout) {
            return;
        }
        const auto setTimeoutVal = getProp(ctx, ctx->Global(), "setTimeout");
        if (setTimeoutVal.IsEmpty() || !setTimeoutVal->IsFunction()) {
            return;
        }
        auto*                   fnPtr = new std::function(std::move(onTimeout));
        v8::Local<v8::Function> cb;
        if (!v8::Function::New(
                     ctx,
                     +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                         auto* const holder =
                                 static_cast<std::function<void()>*>(info.Data().As<v8::External>()->Value());
                         if (holder != nullptr) {
                             auto fn = std::move(*holder);
                             delete holder;
                             if (fn) {
                                 fn();
                             }
                         }
                     },
                     v8::External::New(isolate, fnPtr))
                     .ToLocal(&cb)) {
            delete fnPtr;
            return;
        }
        v8::Local<v8::Value> args[2] = {cb, v8::Integer::NewFromUnsigned(isolate, timeoutMs)};
        v8::Local<v8::Value> timerHandle;
        if (setTimeoutVal.As<v8::Function>()->Call(ctx, ctx->Global(), 2, args).ToLocal(&timerHandle) &&
            timerHandle->IsObject()) {
            (void) callMethod(ctx, timerHandle.As<v8::Object>(), "unref");
        }
    }

    void onMsgInfoListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsArray()) {
            return;
        }
        const auto arr = info[0].As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                continue;
            const auto msgObj = item.As<v8::Object>();
            const auto msgId  = toUtf8(isolate, getProp(ctx, msgObj, "msgId"));
            if (msgId.empty())
                continue;

            // Diff emojiLikesList -> GroupReactionEvent & inspect live revokeElement
            const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, msgObj, /*seedEmojiLikes=*/false);
            inspectGrayTipAndFileElements(isolate, ctx, msgObj, hydrated);
            if (hydrated.chatType == 2) {
                if (const auto likesVal = getProp(ctx, msgObj, "emojiLikesList"); likesVal->IsArray()) {
                    const auto likesArr = likesVal.As<v8::Array>();
                    std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> currentLikes;
                    currentLikes.reserve(likesArr->Length());
                    for (std::uint32_t li = 0; li < likesArr->Length(); ++li) {
                        v8::Local<v8::Value> lv;
                        if (!likesArr->Get(ctx, li).ToLocal(&lv) || !lv->IsObject())
                            continue;
                        const auto lo      = lv.As<v8::Object>();
                        const auto emojiId = toUtf8(isolate, getProp(ctx, lo, "emojiId"));
                        if (emojiId.empty())
                            continue;
                        currentLikes.emplace_back(emojiId,
                                                  toInt32(ctx, getProp(ctx, lo, "emojiType"), 1),
                                                  toInt64(ctx, getProp(ctx, lo, "likesCnt"), 0));
                    }
                    if (const auto diffs = NtStore::instance().updateMessageEmojiLikes(msgId, currentLikes);
                        !diffs.empty()) {
                        const auto now = nowUnixSeconds();
                        for (const auto& [emojiId, emojiType, count, added]: diffs) {
                            (void) emitNtEvent<CloverNT::Event::Events::GroupReaction>(
                                    CloverNT::Event::GroupReactionEvent{
                                            .groupId     = hydrated.groupId,
                                            .messageId   = hydrated.messageId,
                                            .msgId       = msgId,
                                            .msgSeq      = hydrated.msgSeq,
                                            .operatorUin = 0,
                                            .operatorUid = {},
                                            .emojiId     = emojiId,
                                            .emojiType   = emojiType,
                                            .added       = added,
                                            .count       = static_cast<std::int32_t>(count),
                                            .timestamp   = now,
                                    });
                        }
                    }
                }
            }

            const auto elems = getProp(ctx, msgObj, "elements");
            if (!elems->IsArray())
                continue;
            const auto elArr = elems.As<v8::Array>();
            for (std::uint32_t j = 0; j < elArr->Length(); ++j) {
                v8::Local<v8::Value> elVal;
                if (!elArr->Get(ctx, j).ToLocal(&elVal) || !elVal->IsObject())
                    continue;
                if (const auto elObj = elVal.As<v8::Object>(); toInt32(ctx, getProp(ctx, elObj, "elementType")) == 4) {
                    if (const auto ptt = getProp(ctx, elObj, "pttElement"); ptt->IsObject()) {
                        const auto pttObj = ptt.As<v8::Object>();
                        const int  trSt   = toInt32(ctx, getProp(ctx, pttObj, "translateStatus"), 0);
                        const auto text   = toUtf8(isolate, getProp(ctx, pttObj, "text"));
                        if (trSt == 2 && !text.empty()) {
                            NtEventRouter::instance().fulfillPttTextTranslation(msgId, text);
                        } else if (trSt == 3) {
                            NtEventRouter::instance().rejectPttTextTranslation(msgId, "PTT translation failed");
                        }
                    }
                }
            }
        }
    }

    void onRichMediaUploadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto obj = info[0].As<v8::Object>();

        UploadedRichMediaResult res{};
        res.errCode   = toInt32(ctx, getProp(ctx, obj, "fileErrCode"), 0);
        res.errMsg    = toUtf8(isolate, getProp(ctx, obj, "fileErrMsg"));
        res.fileId    = toUtf8(isolate, getProp(ctx, obj, "fileId"));
        res.filePath  = toUtf8(isolate, getProp(ctx, obj, "filePath"));
        res.totalSize = toInt64(ctx, getProp(ctx, obj, "totalSize"), 0);
        if (const auto cm = getProp(ctx, obj, "clientMsg"); !cm.IsEmpty()) {
            if (cm->IsArrayBufferView()) {
                res.clientMsg = extractV8Bytes(cm);
            } else if (cm->IsString()) {
                const auto cmStr = toUtf8(isolate, cm);
                if (!cmStr.empty()) {
                    bool isHex = (cmStr.size() % 2 == 0);
                    for (const unsigned char ch: cmStr) {
                        if (!std::isxdigit(ch)) {
                            isHex = false;
                            break;
                        }
                    }
                    if (isHex) {
                        res.clientMsg = hexToBytes(cmStr);
                    } else {
                        res.clientMsg.assign(reinterpret_cast<const std::uint8_t*>(cmStr.data()),
                                             reinterpret_cast<const std::uint8_t*>(cmStr.data()) + cmStr.size());
                    }
                }
            }
        }
        if (res.fileId.empty()) {
            if (const auto cfi = getProp(ctx, obj, "commonFileInfo"); cfi->IsObject()) {
                res.fileId = toUtf8(isolate, getProp(ctx, cfi.As<v8::Object>(), "uuid"));
            }
        }

        std::vector<std::string> keys;
        for (const char* k: {"fileModelId", "msgElementId", "msgId", "fileId", "filePath"}) {
            auto s = toUtf8(isolate, getProp(ctx, obj, k));
            if (!s.empty() && s != "0") {
                if (std::string_view{k} == "filePath") {
                    keys.push_back(normalizePathKey(s));
                }
                keys.push_back(std::move(s));
            }
        }
        NtEventRouter::instance().fulfillRichMediaUpload(keys, res);
    }

    void onRichMediaDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto obj     = info[0].As<v8::Object>();
        const auto errCode = toInt64(ctx, getProp(ctx, obj, "fileErrCode"), 0);
        const auto errMsg  = toUtf8(isolate, getProp(ctx, obj, "fileErrMsg"));
        const auto msgId   = toUtf8(isolate, getProp(ctx, obj, "msgId"));
        const auto elemId  = toUtf8(isolate, getProp(ctx, obj, "msgElementId"));
        const auto fileId  = toUtf8(isolate, getProp(ctx, obj, "fileId"));
        const auto modelId = toUtf8(isolate, getProp(ctx, obj, "fileModelId"));
        auto       path    = toUtf8(isolate, getProp(ctx, obj, "filePath"));
        if (path.empty()) {
            path = toUtf8(isolate, getProp(ctx, obj, "saveAsPath"));
        }

        std::vector<std::string> keys;
        if (!msgId.empty() && msgId != "0") {
            if (!elemId.empty() && elemId != "0") {
                keys.push_back(std::format("{}:{}", msgId, elemId));
            }
            keys.push_back(msgId);
        }
        if (!fileId.empty()) {
            keys.push_back(std::format("file:{}", fileId));
        }
        if (!modelId.empty() && modelId != "0") {
            keys.push_back(std::format("model:{}", modelId));
        }
        if (const auto cfi = getProp(ctx, obj, "commonFileInfo"); cfi->IsObject()) {
            const auto cfiObj = cfi.As<v8::Object>();
            if (const auto uuid = toUtf8(isolate, getProp(ctx, cfiObj, "uuid")); !uuid.empty() && uuid != fileId) {
                keys.push_back(std::format("file:{}", uuid));
            }
            if (const auto cModel = toUtf8(isolate, getProp(ctx, cfiObj, "fileModelId"));
                !cModel.empty() && cModel != "0" && cModel != modelId) {
                keys.push_back(std::format("model:{}", cModel));
            }
        }

        if (errCode != 0) {
            NtEventRouter::instance().rejectRichMediaDownload(keys, errCode, errMsg);
            return;
        }
        if (!msgId.empty() && msgId != "0" && !path.empty()) {
            NtStore::instance().updateMediaElementPath(msgId, elemId, path);
        }
        NtEventRouter::instance().fulfillRichMediaDownload(keys, std::move(path));
    }

    void onEmojiDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto               obj     = info[0].As<v8::Object>();
        const auto               errCode = toInt32(ctx, getProp(ctx, obj, "result"), 0);
        const auto               errMsg  = toUtf8(isolate, getProp(ctx, obj, "errMsg"));
        std::vector<std::string> keys;
        for (const char* k: {"emojiId", "resId", "md5"}) {
            if (auto s = toUtf8(isolate, getProp(ctx, obj, k)); !s.empty()) {
                keys.push_back(std::move(s));
            }
        }
        if (keys.empty()) {
            return;
        }
        if (errCode != 0) {
            NtEventRouter::instance().rejectEmojiDownload(keys, errCode, errMsg);
            return;
        }
        NtEventRouter::instance().fulfillEmojiDownload(keys, toUtf8(isolate, getProp(ctx, obj, "path")));
    }

    void onGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto updObj = info[0].As<v8::Object>();
        const auto reqId  = toInt32(ctx, getProp(ctx, updObj, "reqId"), -1);
        if (reqId < 0) {
            return;
        }
        if (const auto retCode = toInt32(ctx, getProp(ctx, updObj, "retCode"), 0); retCode != 0) {
            auto msg = toUtf8(isolate, getProp(ctx, updObj, "clientWording"));
            if (msg.empty()) {
                msg = toUtf8(isolate, getProp(ctx, updObj, "retMsg"));
            }
            NtEventRouter::instance().rejectGroupFileUpdate(reqId, retCode, msg);
            return;
        }
        GroupFileBatchResult batch;
        batch.isEnd     = toBool(isolate, getProp(ctx, updObj, "isEnd"), true);
        batch.nextIndex = toInt32(ctx, getProp(ctx, updObj, "nextIndex"), 0);
        if (const auto items = getProp(ctx, updObj, "item"); items->IsArray()) {
            const auto arr = items.As<v8::Array>();
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                    continue;
                const auto o    = elem.As<v8::Object>();
                const int  type = toInt32(ctx, getProp(ctx, o, "type"), 1);
                if (type == 1) {
                    if (const auto fiVal = getProp(ctx, o, "fileInfo"); fiVal->IsObject()) {
                        const auto fi      = fiVal.As<v8::Object>();
                        const auto sha     = getProp(ctx, fi, "sha");
                        const auto md5     = getProp(ctx, fi, "md5");
                        auto       fileId  = toUtf8(isolate, getProp(ctx, fi, "fileId"));
                        auto       modelId = toUtf8(isolate, getProp(ctx, fi, "fileModelId"));
                        if (!fileId.empty() && !modelId.empty() && modelId != "0") {
                            batch.fileModelIds[fileId] = modelId;
                        }
                        batch.items.files.push_back(Nt::GroupFileInfo{
                                .fileId         = std::move(fileId),
                                .fileName       = toUtf8(isolate, getProp(ctx, fi, "fileName")),
                                .fileSize       = toInt64(ctx, getProp(ctx, fi, "fileSize")),
                                .busId          = toInt32(ctx, getProp(ctx, fi, "busId"), 102),
                                .parentFolderId = toUtf8(isolate, getProp(ctx, fi, "parentFolderId")),
                                .uploadTime     = toInt64(ctx, getProp(ctx, fi, "uploadTime")),
                                .deadTime       = toInt64(ctx, getProp(ctx, fi, "deadTime")),
                                .modifyTime     = toInt64(ctx, getProp(ctx, fi, "modifyTime")),
                                .downloadTimes  = toInt32(ctx, getProp(ctx, fi, "downloadTimes")),
                                .uploaderUin    = toInt64(ctx, getProp(ctx, fi, "uploaderUin")),
                                .uploaderName   = toUtf8(isolate, getProp(ctx, fi, "uploaderName")),
                                .sha1           = sha->IsArrayBufferView() ? bytesToHex(extractV8Bytes(sha))
                                                                           : toUtf8(isolate, sha),
                                .md5            = md5->IsArrayBufferView() ? bytesToHex(extractV8Bytes(md5))
                                                                           : toUtf8(isolate, md5),
                                .localPath      = toUtf8(isolate, getProp(ctx, fi, "localPath")),
                        });
                    }
                } else if (type == 2) {
                    if (const auto foVal = getProp(ctx, o, "folderInfo"); foVal->IsObject()) {
                        const auto fo = foVal.As<v8::Object>();
                        batch.items.folders.push_back(Nt::GroupFolderInfo{
                                .folderId       = toUtf8(isolate, getProp(ctx, fo, "folderId")),
                                .parentFolderId = toUtf8(isolate, getProp(ctx, fo, "parentFolderId")),
                                .folderName     = toUtf8(isolate, getProp(ctx, fo, "folderName")),
                                .createTime     = toInt64(ctx, getProp(ctx, fo, "createTime")),
                                .modifyTime     = toInt64(ctx, getProp(ctx, fo, "modifyTime")),
                                .creatorUin     = toInt64(ctx, getProp(ctx, fo, "createUin")),
                                .creatorName    = toUtf8(isolate, getProp(ctx, fo, "creatorName")),
                                .totalFileCount = toInt32(ctx, getProp(ctx, fo, "totalFileCount")),
                        });
                    }
                }
            }
        }
        NtEventRouter::instance().fulfillGroupFileUpdate(reqId, std::move(batch));
    }

    void onSearchGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto                     resObj   = info[0].As<v8::Object>();
        const auto                     searchId = toInt32(ctx, getProp(ctx, resObj, "reqId"), -1);
        std::vector<Nt::GroupFileInfo> files;
        if (const auto items = getProp(ctx, resObj, "item"); items->IsArray()) {
            const auto arr = items.As<v8::Array>();
            files.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                    continue;
                const auto   fi      = elem.As<v8::Object>();
                const auto   grpCode = toUtf8(isolate, getProp(ctx, fi, "groupCode"));
                auto         fileId  = toUtf8(isolate, getProp(ctx, fi, "fileId"));
                auto         modelId = toUtf8(isolate, getProp(ctx, fi, "fileModelId"));
                std::int64_t gid     = 0;
                (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid);
                if (gid > 0 && !fileId.empty() && !modelId.empty() && modelId != "0") {
                    NtStore::instance().recordGroupFileModelId(gid, fileId, modelId);
                }
                files.push_back(Nt::GroupFileInfo{
                        .fileId         = std::move(fileId),
                        .fileName       = toUtf8(isolate, getProp(ctx, fi, "fileName")),
                        .fileSize       = toInt64(ctx, getProp(ctx, fi, "fileSize")),
                        .busId          = toInt32(ctx, getProp(ctx, fi, "busId"), 102),
                        .parentFolderId = "/",
                        .uploadTime     = toInt64(ctx, getProp(ctx, fi, "uploadTime")),
                        .deadTime       = toInt64(ctx, getProp(ctx, fi, "deadTime")),
                        .modifyTime     = toInt64(ctx, getProp(ctx, fi, "modifyTime")),
                        .downloadTimes  = toInt32(ctx, getProp(ctx, fi, "downloadTimes")),
                        .uploaderUin    = toInt64(ctx, getProp(ctx, fi, "uploaderUin")),
                        .uploaderName   = toUtf8(isolate, getProp(ctx, fi, "uploaderName")),
                        .localPath      = toUtf8(isolate, getProp(ctx, fi, "localPath")),
                });
            }
        }
        NtEventRouter::instance().fulfillGroupFileSearch(searchId, std::move(files));
    }

    void onGroupListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx        = isolate->GetCurrentContext();
        const int             updateType = (info.Length() >= 1 && info[0]->IsNumber()) ? toInt32(ctx, info[0], -1) : -1;
        if (updateType == 0) { // GroupListUpdateType.RefreshAll
            NtStore::instance().clearGroups();
        }
        for (int a = 0; a < info.Length(); ++a) {
            if (!info[a]->IsArray())
                continue;
            const auto arr = info[a].As<v8::Array>();
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                    const auto gObj = elem.As<v8::Object>();
                    if (updateType == 3) { // GroupListUpdateType.Remove
                        const auto   grpCode = toUtf8(isolate, getProp(ctx, gObj, "groupCode"));
                        if (std::int64_t gid = 0;
                            std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid).ec == std::errc{} &&
                            gid > 0) {
                            NtStore::instance().removeGroup(gid);
                        }
                    } else {
                        upsertAndDiffGroupObject(isolate, ctx, gObj);
                    }
                }
            }
        }
        NtEventRouter::instance().fulfillGroupListUpdate(NtStore::instance().listGroups());
    }

    void onGroupDetailInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() >= 1 && info[0]->IsObject() && !info[0]->IsArray()) {
            upsertAndDiffGroupObject(isolate, ctx, info[0].As<v8::Object>());
        } else if (info.Length() >= 1 && info[0]->IsArray()) {
            onGroupListUpdateCallback(info);
        }
    }

    void onGetGroupBulletinListResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx     = isolate->GetCurrentContext();
        std::int64_t          groupId = 0;
        if (info.Length() >= 1) {
            groupId = toInt64(ctx, info[0]);
        }
        v8::Local<v8::Object> resObj;
        for (int a = info.Length() - 1; a >= 0; --a) {
            if (info[a]->IsObject() && !info[a]->IsArray()) {
                resObj = info[a].As<v8::Object>();
                break;
            }
        }
        if (resObj.IsEmpty()) {
            return;
        }
        if (groupId <= 0) {
            groupId = toInt64(ctx, getProp(ctx, resObj, "groupCode"));
        }
        std::vector<Nt::GroupAnnouncementInfo> out;
        std::unordered_set<std::string>        seenIds;
        for (const std::string_view key: {"inst", "feeds"}) {
            const auto feedsVal = getProp(ctx, resObj, key);
            if (!feedsVal->IsArray())
                continue;
            const auto arr = feedsVal.As<v8::Array>();
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                    auto parsed = parseGroupBulletinFeed(isolate, ctx, elem.As<v8::Object>());
                    if (parsed.noticeId.empty() || seenIds.insert(parsed.noticeId).second) {
                        out.push_back(std::move(parsed));
                    }
                }
            }
        }
        if (groupId > 0) {
            NtStore::instance().setGroupAnnouncements(groupId, out);
            NtEventRouter::instance().fulfillGroupAnnouncements(groupId, std::move(out));
        }
    }

    void inspectRecentContactArray(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, v8::Local<v8::Array> arr) {
        const auto now = nowUnixSeconds();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject())
                continue;
            const auto io       = item.As<v8::Object>();
            const auto chatType = toInt32(ctx, getProp(ctx, io, "chatType"));
            const auto peerUid  = toUtf8(isolate, getProp(ctx, io, "peerUid"));
            if (peerUid.empty())
                continue;
            const bool pinned = toInt32(ctx, getProp(ctx, io, "topFlag")) != 0;
            const auto prev   = NtStore::instance().getRecentPinnedState(chatType, peerUid);
            NtStore::instance().setRecentPinnedState(chatType, peerUid, pinned);
            if (prev && *prev != pinned) {
                auto peerUin = toInt64(ctx, getProp(ctx, io, "peerUin"));
                if (peerUin == 0) {
                    if (chatType == 2) {
                        try {
                            peerUin = std::stoll(peerUid);
                        } catch (...) {}
                    } else {
                        peerUin = resolveUinFromKernelSync(isolate, ctx, peerUid);
                    }
                }
                (void) emitNtEvent<CloverNT::Event::Events::ContactPinChange>(CloverNT::Event::ContactPinChangeEvent{
                        .chatType  = chatType,
                        .peerUid   = peerUid,
                        .peerUin   = peerUin,
                        .pinned    = pinned,
                        .timestamp = now,
                });
            }
        }
    }

    void onRecentContactListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        for (int a = 0; a < info.Length(); ++a) {
            if (info[a]->IsArray()) {
                const auto outer = info[a].As<v8::Array>();
                if (outer->Length() > 0) {
                    v8::Local<v8::Value> first;
                    if (outer->Get(ctx, 0).ToLocal(&first) && first->IsObject()) {
                        const auto fo = first.As<v8::Object>();
                        if (const auto cl = getProp(ctx, fo, "changedList"); cl->IsArray()) {
                            for (std::uint32_t j = 0; j < outer->Length(); ++j) {
                                v8::Local<v8::Value> sub;
                                if (outer->Get(ctx, j).ToLocal(&sub) && sub->IsObject()) {
                                    if (const auto subArr = getProp(ctx, sub.As<v8::Object>(), "changedList");
                                        subArr->IsArray()) {
                                        inspectRecentContactArray(isolate, ctx, subArr.As<v8::Array>());
                                    }
                                }
                            }
                            continue;
                        }
                    }
                }
                inspectRecentContactArray(isolate, ctx, outer);
            } else if (info[a]->IsObject()) {
                if (const auto cl = getProp(ctx, info[a].As<v8::Object>(), "changedList"); cl->IsArray()) {
                    inspectRecentContactArray(isolate, ctx, cl.As<v8::Array>());
                }
            }
        }
    }

    void onGuildSelfTinyIdCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const isolate = info.GetIsolate();
        if (info.Length() >= 1) {
            const auto tinyId = toUtf8(isolate, info[0]);
            if (!tinyId.empty() && tinyId != "0") {
                NtStore::instance().setGuildSelfTinyId(tinyId);
            }
        }
    }

    void onSelfStatusChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        auto       st   = parseUserStatusV8(isolate, ctx, info[0].As<v8::Object>());
        const auto self = NtStore::instance().getSelfAccount();
        if (st.uid.empty()) {
            st.uid = self.uid;
        }
        if (st.uin <= 0) {
            st.uin = self.uin;
        }
        if (st.status > 0) {
            NtStore::instance().setSelfStatus(st.status);
        }
        NtEventRouter::instance().fulfillSelfStatus(st);
    }

    void onStatusUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1) {
            return;
        }
        forEachV8MapOrObject(isolate, ctx, info[0], [&](std::string mapUid, v8::Local<v8::Value> val) {
            if (!val->IsObject())
                return;
            auto st = parseUserStatusV8(isolate, ctx, val.As<v8::Object>());
            if (st.uid.empty()) {
                st.uid = std::move(mapUid);
            }
            if (st.uin <= 0 && !st.uid.empty()) {
                st.uin = resolveUinFromKernelSync(isolate, ctx, st.uid);
            }
            if (!st.uid.empty()) {
                NtEventRouter::instance().fulfillUserStatus(st.uid, st);
            }
        });
    }

    void onSearchResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto                        sr      = info[0].As<v8::Object>();
        const auto                        context = toUtf8(isolate, getProp(ctx, sr, "context"));
        std::vector<Nt::SearchUserResult> out;
        if (const auto rgVal = getProp(ctx, sr, "resultGroup"); rgVal->IsArray()) {
            const auto rgArr = rgVal.As<v8::Array>();
            for (std::uint32_t g = 0; g < rgArr->Length(); ++g) {
                v8::Local<v8::Value> gv;
                if (!rgArr->Get(ctx, g).ToLocal(&gv) || !gv->IsObject())
                    continue;
                const auto itemsVal = getProp(ctx, gv.As<v8::Object>(), "resultItem");
                if (!itemsVal->IsArray())
                    continue;
                const auto itemsArr = itemsVal.As<v8::Array>();
                for (std::uint32_t i = 0; i < itemsArr->Length(); ++i) {
                    v8::Local<v8::Value> iv;
                    if (!itemsArr->Get(ctx, i).ToLocal(&iv) || !iv->IsObject())
                        continue;
                    const auto           io = iv.As<v8::Object>();
                    Nt::SearchUserResult item{};
                    const auto           resId = toUtf8(isolate, getProp(ctx, io, "resultId"));
                    (void) std::from_chars(resId.data(), resId.data() + resId.size(), item.uin);
                    item.nickname  = toUtf8(isolate, getProp(ctx, io, "name"));
                    item.avatarUrl = toUtf8(isolate, getProp(ctx, io, "picUrl"));
                    if (const auto extStr = toUtf8(isolate, getProp(ctx, io, "extension")); !extStr.empty()) {
                        const auto extJson = nlohmann::json::parse(extStr, nullptr, false);
                        if (extJson.is_object()) {
                            item.uid    = extJson.value("uid", std::string{});
                            item.qid    = extJson.value("qid", std::string{});
                            item.remark = extJson.value("remark", std::string{});
                            if (extJson.contains("sex") && extJson["sex"].is_number_integer()) {
                                item.sex = extJson["sex"].get<std::int32_t>();
                            }
                            if (extJson.contains("age") && extJson["age"].is_number_integer()) {
                                item.age = extJson["age"].get<std::int32_t>();
                            }
                            if (item.uin <= 0 && extJson.contains("uin")) {
                                if (extJson["uin"].is_number_integer()) {
                                    item.uin = extJson["uin"].get<std::int64_t>();
                                } else if (extJson["uin"].is_string()) {
                                    const auto& s = extJson["uin"].get_ref<const std::string&>();
                                    (void) std::from_chars(s.data(), s.data() + s.size(), item.uin);
                                }
                            }
                        }
                    }
                    if (item.avatarUrl == "0") {
                        item.avatarUrl.clear();
                    }
                    if (item.avatarUrl.empty() && item.uin > 0) {
                        item.avatarUrl = formatUserAvatarUrl(item.uin);
                    }
                    if (item.uin > 0 && !item.uid.empty()) {
                        NtStore::instance().recordUidUin(item.uid, item.uin);
                    }
                    if (item.uin > 0 || !item.uid.empty()) {
                        out.push_back(std::move(item));
                    }
                }
            }
        }
        NtEventRouter::instance().fulfillStrangerSearch(context, std::move(out));
    }

    void onSearchGroupResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto                         sr = info[0].As<v8::Object>();
        std::vector<Nt::SearchGroupResult> out;
        if (const auto arrVal = getProp(ctx, sr, "groupInfos"); arrVal->IsArray()) {
            const auto arr = arrVal.As<v8::Array>();
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                    continue;
                const auto   item    = elem.As<v8::Object>();
                const auto   grpCode = toUtf8(isolate, getProp(ctx, item, "groupCode"));
                std::int64_t gid     = 0;
                (void) std::from_chars(grpCode.data(), grpCode.data() + grpCode.size(), gid);
                if (gid <= 0)
                    continue;
                Nt::SearchGroupResult res{.groupId = gid, .avatarUrl = formatGroupAvatarUrl(gid)};
                if (const auto sgiVal = getProp(ctx, item, "searchGroupInfo"); sgiVal->IsObject()) {
                    const auto sgi     = sgiVal.As<v8::Object>();
                    res.groupName      = toUtf8(isolate, getProp(ctx, sgi, "groupName"));
                    res.memberCount    = toInt32(ctx, getProp(ctx, sgi, "memberNum"));
                    res.maxMemberCount = toInt32(ctx, getProp(ctx, sgi, "maxMemberNum"));
                    res.intro          = toUtf8(isolate, getProp(ctx, sgi, "richFingerMemo"));
                    if (res.intro.empty()) {
                        res.intro = toUtf8(isolate, getProp(ctx, sgi, "fingerMemo"));
                    }
                }
                out.push_back(std::move(res));
            }
        }
        NtEventRouter::instance().fulfillGroupSearch(std::move(out));
    }

    void onSearchLocalInfoResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1) {
            return;
        }
        NtEventRouter::instance().fulfillLocalInfoSearch(v8ToJson(isolate, ctx, info[0]).dump());
    }

    void onCreateNewCollectionItemSuccessCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        std::string           cid;
        for (int a = info.Length() - 1; a >= 0; --a) {
            if (!info[a]->IsObject())
                continue;
            const auto o = info[a].As<v8::Object>();
            if (const auto cidInfo = getProp(ctx, o, "cidInfo"); cidInfo->IsObject()) {
                cid = toUtf8(isolate, getProp(ctx, cidInfo.As<v8::Object>(), "cid"));
                if (!cid.empty())
                    break;
            }
            cid = toUtf8(isolate, getProp(ctx, o, "cid"));
            if (!cid.empty())
                break;
        }
        NtEventRouter::instance().fulfillCollectionCreated(std::move(cid));
    }

    void bindFnProp(v8::Isolate*                 isolate,
                    const v8::Local<v8::Context> ctx,
                    v8::Local<v8::Object>        obj,
                    std::string_view             name,
                    v8::FunctionCallback         cb) {
        v8::Local<v8::Function> fn;
        if (v8::Function::New(ctx, cb).ToLocal(&fn)) {
            setProp(ctx, obj, name, fn);
        }
    }

} // namespace

auto parseUserStatusV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> Nt::UserStatusDetail {
    const auto infoVal = getProp(ctx, obj, "info");
    const auto inner =
            (!infoVal.IsEmpty() && infoVal->IsObject() && !infoVal->IsArray()) ? infoVal.As<v8::Object>() : obj;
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
            const auto dObj = descInfo.As<v8::Object>();
            if (toInt32(ctx, getProp(ctx, dObj, "hasCustomInfo"), 0) != 0) {
                d.customText = toUtf8(isolate, getProp(ctx, dObj, "customDesc"));
            }
        }
    }
    return d;
}

auto parseGroupObject(v8::Isolate*                 isolate,
                      const v8::Local<v8::Context> ctx,
                      v8::Local<v8::Object>        obj,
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
    g.wholeMuted = (shut == -1 || shut == 0xFFFFFFFFLL || shut > nowUnixSeconds());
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
    mAttached           = false;
    mProfileAttached    = false;
    mSearchAttached     = false;
    mCollectionAttached = false;
}

auto NtEventRouter::awaitGroupFileList(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       const std::int32_t           reqId,
                                       const std::uint32_t          timeoutMs) -> Async::Future<GroupFileBatchResult> {
    Async::Promise<GroupFileBatchResult> p;
    auto                                 fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupFileWaiters[reqId] = std::move(p);
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, reqId]() {
        std::optional<Async::Promise<GroupFileBatchResult>> expired;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mGroupFileWaiters.find(reqId); it != mGroupFileWaiters.end()) {
                expired = std::move(it->second);
                mGroupFileWaiters.erase(it);
            }
        }
        if (expired) {
            expired->reject(makeError(
                    ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onGroupFileInfoUpdate"));
        }
    });
    return fut;
}

void NtEventRouter::cancelGroupFileList(const std::int32_t reqId, Error err) {
    std::optional<Async::Promise<GroupFileBatchResult>> waiter;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupFileWaiters.find(reqId); it != mGroupFileWaiters.end()) {
            waiter = std::move(it->second);
            mGroupFileWaiters.erase(it);
        }
    }
    if (waiter) {
        waiter->reject(std::move(err));
    }
}

void NtEventRouter::fulfillGroupFileUpdate(const std::int32_t reqId, GroupFileBatchResult batch) {
    std::optional<Async::Promise<GroupFileBatchResult>> done;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupFileWaiters.find(reqId); it != mGroupFileWaiters.end()) {
            done = std::move(it->second);
            mGroupFileWaiters.erase(it);
        }
    }
    if (done) {
        done->resolve(std::move(batch));
    }
}

void NtEventRouter::rejectGroupFileUpdate(const std::int32_t     reqId,
                                          const std::int32_t     retCode,
                                          const std::string_view errMsg) {
    cancelGroupFileList(reqId,
                        makeError(ErrorCategory::General,
                                  CommonErrorCode::OperationFailed,
                                  std::format("getGroupFileList failed (retCode={}): {}", retCode, errMsg)));
}

auto NtEventRouter::awaitGroupFileSearch(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::int32_t           searchId,
                                         const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupFileInfo>> {
    Async::Promise<std::vector<Nt::GroupFileInfo>> p;
    auto                                           fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupFileSearchWaiters[searchId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, searchId]() {
        std::vector<Async::Promise<std::vector<Nt::GroupFileInfo>>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mGroupFileSearchWaiters.find(searchId); it != mGroupFileSearchWaiters.end()) {
                waiters = std::move(it->second);
                mGroupFileSearchWaiters.erase(it);
            }
        }
        for (auto& w: waiters) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::Timeout,
                               "Timed out waiting for onSearchGroupFileInfoUpdate"));
        }
    });
    return fut;
}

void NtEventRouter::fulfillGroupFileSearch(const std::int32_t searchId, std::vector<Nt::GroupFileInfo> files) {
    std::vector<Async::Promise<std::vector<Nt::GroupFileInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupFileSearchWaiters.find(searchId); it != mGroupFileSearchWaiters.end()) {
            waiters = std::move(it->second);
            mGroupFileSearchWaiters.erase(it);
        } else if (searchId < 0 && mGroupFileSearchWaiters.size() == 1) {
            auto singleIt = mGroupFileSearchWaiters.begin();
            waiters       = std::move(singleIt->second);
            mGroupFileSearchWaiters.erase(singleIt);
        }
    }
    for (auto& w: waiters) {
        w.resolve(files);
    }
}

auto NtEventRouter::awaitGroupAnnouncements(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> ctx,
                                            const std::int64_t           groupId,
                                            const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> {
    Async::Promise<std::vector<Nt::GroupAnnouncementInfo>> p;
    auto                                                   fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mBulletinWaiters[groupId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, groupId]() {
        cancelGroupAnnouncements(groupId,
                                 makeError(ErrorCategory::General,
                                           CommonErrorCode::Timeout,
                                           "Timed out waiting for onGetGroupBulletinListResult"));
    });
    return fut;
}

void NtEventRouter::cancelGroupAnnouncements(const std::int64_t groupId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mBulletinWaiters.find(groupId); it != mBulletinWaiters.end()) {
            waiters = std::move(it->second);
            mBulletinWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupAnnouncements(const std::int64_t groupId, std::vector<Nt::GroupAnnouncementInfo> list) {
    std::vector<Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mBulletinWaiters.find(groupId); it != mBulletinWaiters.end()) {
            waiters = std::move(it->second);
            mBulletinWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitRichMediaDownload(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           std::string                  msgId,
                                           std::string                  elementId,
                                           const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    const std::string           key = elementId.empty() ? msgId : std::format("{}:{}", msgId, elementId);
    {
        std::lock_guard lock(mWaitMutex);
        mDownloadWaiters[key].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, key]() {
        std::vector<Async::Promise<std::string>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mDownloadWaiters.find(key); it != mDownloadWaiters.end()) {
                waiters = std::move(it->second);
                mDownloadWaiters.erase(it);
            }
        }
        for (auto& w: waiters) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::Timeout,
                               "Timed out waiting for onRichMediaDownloadComplete"));
        }
    });
    return fut;
}

void NtEventRouter::cancelRichMediaDownload(const std::string_view msgId,
                                            const std::string_view elementId,
                                            const Error&           err) {
    const std::string key = elementId.empty() ? std::string{msgId} : std::format("{}:{}", msgId, elementId);
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mDownloadWaiters.find(key); it != mDownloadWaiters.end()) {
            waiters = std::move(it->second);
            mDownloadWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillRichMediaDownload(const std::span<const std::string> keys, std::string filePath) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mDownloadWaiters.find(k); it != mDownloadWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mDownloadWaiters.erase(it);
            }
        }
    }
    for (auto& w: waiters) {
        if (filePath.empty()) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "onRichMediaDownloadComplete returned empty filePath"));
        } else {
            w.resolve(filePath);
        }
    }
}

void NtEventRouter::rejectRichMediaDownload(const std::span<const std::string> keys,
                                            const std::int64_t                 errCode,
                                            const std::string_view             errMsg) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mDownloadWaiters.find(k); it != mDownloadWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mDownloadWaiters.erase(it);
            }
        }
    }
    const auto err = makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               std::format("RichMedia download failed (code={}): {}", errCode, errMsg));
    for (auto& w: waiters) {
        w.reject(err);
    }
}

auto NtEventRouter::awaitRichMediaUpload(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         std::string                  transferKey,
                                         const std::uint32_t timeoutMs) -> Async::Future<UploadedRichMediaResult> {
    Async::Promise<UploadedRichMediaResult> p;
    auto                                    fut     = p.getFuture();
    const auto                              normKey = normalizePathKey(transferKey);
    {
        std::lock_guard lock(mWaitMutex);
        mUploadWaiters[normKey].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, normKey]() {
        cancelRichMediaUpload(normKey,
                              makeError(ErrorCategory::General,
                                        CommonErrorCode::Timeout,
                                        "Timed out waiting for onRichMediaUploadComplete"));
    });
    return fut;
}

void NtEventRouter::cancelRichMediaUpload(const std::string_view transferKey, const Error& err) {
    const auto                                           normKey = normalizePathKey(transferKey);
    std::vector<Async::Promise<UploadedRichMediaResult>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mUploadWaiters.find(normKey); it != mUploadWaiters.end()) {
            waiters = std::move(it->second);
            mUploadWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillRichMediaUpload(const std::span<const std::string> keys,
                                           const UploadedRichMediaResult&     result) {
    std::vector<Async::Promise<UploadedRichMediaResult>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mUploadWaiters.find(k); it != mUploadWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mUploadWaiters.erase(it);
            }
        }
    }
    for (auto& w: waiters) {
        if (result.errCode != 0) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               std::format("RichMedia upload failed (code={}): {}", result.errCode, result.errMsg)));
        } else {
            w.resolve(result);
        }
    }
}

auto NtEventRouter::awaitEmojiDownload(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       std::string                  emojiKey,
                                       const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mEmojiWaiters[emojiKey].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, emojiKey]() {
        cancelEmojiDownload(emojiKey,
                            makeError(ErrorCategory::General,
                                      CommonErrorCode::Timeout,
                                      "Timed out waiting for onEmojiDownloadComplete"));
    });
    return fut;
}

void NtEventRouter::cancelEmojiDownload(const std::string_view emojiKey, const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mEmojiWaiters.find(std::string{emojiKey}); it != mEmojiWaiters.end()) {
            waiters = std::move(it->second);
            mEmojiWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillEmojiDownload(const std::span<const std::string> keys, std::string filePath) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mEmojiWaiters.find(k); it != mEmojiWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mEmojiWaiters.erase(it);
            }
        }
    }
    for (auto& w: waiters) {
        if (filePath.empty()) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "Emoji download completed with empty path"));
        } else {
            w.resolve(filePath);
        }
    }
}

void NtEventRouter::rejectEmojiDownload(const std::span<const std::string> keys,
                                        const std::int32_t                 errCode,
                                        const std::string_view             errMsg) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mEmojiWaiters.find(k); it != mEmojiWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mEmojiWaiters.erase(it);
            }
        }
    }
    const auto err = makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               std::format("Emoji download failed (code={}): {}", errCode, errMsg));
    for (auto& w: waiters) {
        w.reject(err);
    }
}

auto NtEventRouter::awaitPttTextTranslation(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> ctx,
                                            std::string                  msgId,
                                            const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mPttWaiters[msgId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, msgId]() {
        cancelPttTextTranslation(
                msgId,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for PTT translation"));
    });
    return fut;
}

void NtEventRouter::cancelPttTextTranslation(const std::string_view msgId, const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mPttWaiters.find(std::string{msgId}); it != mPttWaiters.end()) {
            waiters = std::move(it->second);
            mPttWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillPttTextTranslation(const std::string_view msgId, std::string text) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mPttWaiters.find(std::string{msgId}); it != mPttWaiters.end()) {
            waiters = std::move(it->second);
            mPttWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(text);
    }
}

void NtEventRouter::rejectPttTextTranslation(const std::string_view msgId, const std::string_view errMsg) {
    cancelPttTextTranslation(msgId,
                             makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, std::string{errMsg}));
}

auto NtEventRouter::awaitQrCode(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::uint32_t timeoutMs)
        -> Async::Future<Nt::QrCodeInfo> {
    Async::Promise<Nt::QrCodeInfo> p;
    auto                           fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mQrWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        cancelQrCode(
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for QR code picture"));
    });
    return fut;
}

void NtEventRouter::cancelQrCode(const Error& err) {
    std::vector<Async::Promise<Nt::QrCodeInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mQrWaiters);
        mQrWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillQrCode(const Nt::QrCodeInfo& info) {
    std::vector<Async::Promise<Nt::QrCodeInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mQrWaiters);
        mQrWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(info);
    }
}

auto NtEventRouter::awaitAddedSendMsg(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> ctx,
                                      const std::int32_t           chatType,
                                      std::string                  peerUid,
                                      const std::uint32_t          timeoutMs) -> Async::Future<Nt::MessageRecord> {
    Async::Promise<Nt::MessageRecord> p;
    auto                              fut = p.getFuture();
    const auto                        key = std::format("{}:{}", chatType, peerUid);
    {
        std::lock_guard lock(mWaitMutex);
        mAddSendMsgWaiters[key].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, chatType, peerUid]() {
        cancelAddedSendMsg(
                chatType,
                peerUid,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onAddSendMsg"));
    });
    return fut;
}

void NtEventRouter::cancelAddedSendMsg(const std::int32_t chatType, const std::string_view peerUid, const Error& err) {
    std::vector<Async::Promise<Nt::MessageRecord>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mAddSendMsgWaiters.find(std::format("{}:{}", chatType, peerUid));
            it != mAddSendMsgWaiters.end()) {
            waiters = std::move(it->second);
            mAddSendMsgWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillAddedSendMsg(const Nt::MessageRecord& rec) {
    std::optional<Async::Promise<Nt::MessageRecord>> waiter;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mAddSendMsgWaiters.find(std::format("{}:{}", rec.chatType, rec.peerUid));
            it != mAddSendMsgWaiters.end() && !it->second.empty()) {
            waiter = std::move(it->second.front());
            it->second.erase(it->second.begin());
            if (it->second.empty()) {
                mAddSendMsgWaiters.erase(it);
            }
        }
    }
    if (waiter) {
        waiter->resolve(rec);
    }
}

auto NtEventRouter::awaitGroupListUpdate(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::uint32_t timeoutMs) -> Async::Future<std::vector<Nt::GroupInfo>> {
    Async::Promise<std::vector<Nt::GroupInfo>> p;
    auto                                       fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupListWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        cancelGroupListUpdate(
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onGroupListUpdate"));
    });
    return fut;
}

void NtEventRouter::cancelGroupListUpdate(const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupListWaiters);
        mGroupListWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupListUpdate(const std::vector<Nt::GroupInfo>& list) {
    std::vector<Async::Promise<std::vector<Nt::GroupInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupListWaiters);
        mGroupListWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitGroupDetailChange(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const std::int64_t           groupId,
                                           const std::uint32_t          timeoutMs) -> Async::Future<Nt::GroupInfo> {
    Async::Promise<Nt::GroupInfo> p;
    auto                          fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupDetailWaiters[groupId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, groupId]() {
        cancelGroupDetailChange(groupId,
                                makeError(ErrorCategory::General,
                                          CommonErrorCode::Timeout,
                                          "Timed out waiting for onGroupDetailInfoChange"));
    });
    return fut;
}

void NtEventRouter::cancelGroupDetailChange(const std::int64_t groupId, const Error& err) {
    std::vector<Async::Promise<Nt::GroupInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupDetailWaiters.find(groupId); it != mGroupDetailWaiters.end()) {
            waiters = std::move(it->second);
            mGroupDetailWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupDetailChange(const Nt::GroupInfo& info) {
    std::vector<Async::Promise<Nt::GroupInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupDetailWaiters.find(info.groupId); it != mGroupDetailWaiters.end()) {
            waiters = std::move(it->second);
            mGroupDetailWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(info);
    }
}

auto NtEventRouter::awaitGroupShutUpList(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::int64_t           groupId,
                                         const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    Async::Promise<std::vector<Nt::GroupMemberInfo>> p;
    auto                                             fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupShutUpWaiters[groupId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, groupId]() {
        cancelGroupShutUpList(groupId,
                              makeError(ErrorCategory::General,
                                        CommonErrorCode::Timeout,
                                        "Timed out waiting for onShutUpMemberListChanged"));
    });
    return fut;
}

void NtEventRouter::cancelGroupShutUpList(const std::int64_t groupId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupShutUpWaiters.find(groupId); it != mGroupShutUpWaiters.end()) {
            waiters = std::move(it->second);
            mGroupShutUpWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupShutUpList(const std::int64_t groupId, const std::vector<Nt::GroupMemberInfo>& list) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupShutUpWaiters.find(groupId); it != mGroupShutUpWaiters.end()) {
            waiters = std::move(it->second);
            mGroupShutUpWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitGroupMemberSearch(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           std::string                  sceneId,
                                           const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    Async::Promise<std::vector<Nt::GroupMemberInfo>> p;
    auto                                             fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupMemberSearchWaiters[sceneId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, sceneId]() {
        cancelGroupMemberSearch(sceneId,
                                makeError(ErrorCategory::General,
                                          CommonErrorCode::Timeout,
                                          "Timed out waiting for onSearchMemberChange"));
    });
    return fut;
}

void NtEventRouter::cancelGroupMemberSearch(const std::string_view sceneId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupMemberSearchWaiters.find(std::string{sceneId});
            it != mGroupMemberSearchWaiters.end()) {
            waiters = std::move(it->second);
            mGroupMemberSearchWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupMemberSearch(const std::string_view sceneId, std::vector<Nt::GroupMemberInfo> list) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupMemberSearchWaiters.find(std::string{sceneId});
            it != mGroupMemberSearchWaiters.end()) {
            waiters = std::move(it->second);
            mGroupMemberSearchWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitBuddyReqChange(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    Async::Promise<std::vector<Nt::FriendRequestInfo>> p;
    auto                                               fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mBuddyReqWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        cancelBuddyReqChange(
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onBuddyReqChange"));
    });
    return fut;
}

void NtEventRouter::cancelBuddyReqChange(const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mBuddyReqWaiters);
        mBuddyReqWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillBuddyReqChange(const std::vector<Nt::FriendRequestInfo>& pending) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mBuddyReqWaiters);
        mBuddyReqWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(pending);
    }
}

auto NtEventRouter::awaitDoubtBuddyReqChange(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             std::string                  reqId,
                                             const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    Async::Promise<std::vector<Nt::FriendRequestInfo>> p;
    auto                                               fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mDoubtBuddyReqWaiters[reqId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, reqId]() {
        cancelDoubtBuddyReqChange(reqId,
                                  makeError(ErrorCategory::General,
                                            CommonErrorCode::Timeout,
                                            "Timed out waiting for onDoubtBuddyReqChange"));
    });
    return fut;
}

void NtEventRouter::cancelDoubtBuddyReqChange(const std::string_view reqId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mDoubtBuddyReqWaiters.find(std::string{reqId}); it != mDoubtBuddyReqWaiters.end()) {
            waiters = std::move(it->second);
            mDoubtBuddyReqWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillDoubtBuddyReqChange(const std::string_view                    reqId,
                                               const std::vector<Nt::FriendRequestInfo>& list) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mDoubtBuddyReqWaiters.find(std::string{reqId}); it != mDoubtBuddyReqWaiters.end()) {
            waiters = std::move(it->second);
            mDoubtBuddyReqWaiters.erase(it);
        } else if (reqId.empty() && mDoubtBuddyReqWaiters.size() == 1) {
            auto singleIt = mDoubtBuddyReqWaiters.begin();
            waiters       = std::move(singleIt->second);
            mDoubtBuddyReqWaiters.erase(singleIt);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitSelfStatus(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> ctx,
                                    const std::uint32_t          timeoutMs) -> Async::Future<Nt::UserStatusDetail> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<Nt::UserStatusDetail> p;
    auto                                 fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mSelfStatusWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        cancelSelfStatus(makeError(
                ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSelfStatusChanged"));
    });
    return fut;
}

void NtEventRouter::cancelSelfStatus(const Error& err) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mSelfStatusWaiters);
        mSelfStatusWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillSelfStatus(const Nt::UserStatusDetail& st) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mSelfStatusWaiters);
        mSelfStatusWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(st);
    }
}

auto NtEventRouter::awaitUserStatus(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> ctx,
                                    std::string                  uid,
                                    const std::uint32_t          timeoutMs) -> Async::Future<Nt::UserStatusDetail> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<Nt::UserStatusDetail> p;
    auto                                 fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mUserStatusWaiters[uid].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, uid]() {
        cancelUserStatus(
                uid,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onStatusUpdate"));
    });
    return fut;
}

void NtEventRouter::cancelUserStatus(const std::string_view uid, const Error& err) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mUserStatusWaiters.find(std::string{uid}); it != mUserStatusWaiters.end()) {
            waiters = std::move(it->second);
            mUserStatusWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillUserStatus(const std::string_view uid, const Nt::UserStatusDetail& st) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mUserStatusWaiters.find(std::string{uid}); it != mUserStatusWaiters.end()) {
            waiters = std::move(it->second);
            mUserStatusWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(st);
    }
}

auto NtEventRouter::awaitStrangerSearch(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        std::string                  contextId,
                                        const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::SearchUserResult>> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::vector<Nt::SearchUserResult>> p;
    auto                                              fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mStrangerSearchWaiters[contextId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, contextId]() {
        cancelStrangerSearch(
                contextId,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSearchResult"));
    });
    return fut;
}

void NtEventRouter::cancelStrangerSearch(const std::string_view contextId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::SearchUserResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mStrangerSearchWaiters.find(std::string{contextId}); it != mStrangerSearchWaiters.end()) {
            waiters = std::move(it->second);
            mStrangerSearchWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillStrangerSearch(const std::string_view contextId, std::vector<Nt::SearchUserResult> list) {
    std::vector<Async::Promise<std::vector<Nt::SearchUserResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mStrangerSearchWaiters.find(std::string{contextId}); it != mStrangerSearchWaiters.end()) {
            waiters = std::move(it->second);
            mStrangerSearchWaiters.erase(it);
        } else if (mStrangerSearchWaiters.size() == 1) {
            auto singleIt = mStrangerSearchWaiters.begin();
            waiters       = std::move(singleIt->second);
            mStrangerSearchWaiters.erase(singleIt);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitGroupSearch(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::SearchGroupResult>> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::vector<Nt::SearchGroupResult>> p;
    auto                                               fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupSearchWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        cancelGroupSearch(makeError(
                ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSearchGroupResult"));
    });
    return fut;
}

void NtEventRouter::cancelGroupSearch(const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::SearchGroupResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupSearchWaiters);
        mGroupSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupSearch(std::vector<Nt::SearchGroupResult> list) {
    std::vector<Async::Promise<std::vector<Nt::SearchGroupResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupSearchWaiters);
        mGroupSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitLocalInfoSearch(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mLocalInfoSearchWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        cancelLocalInfoSearch(makeError(
                ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSearchLocalInfoResult"));
    });
    return fut;
}

void NtEventRouter::cancelLocalInfoSearch(const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mLocalInfoSearchWaiters);
        mLocalInfoSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillLocalInfoSearch(std::string json) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mLocalInfoSearchWaiters);
        mLocalInfoSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(json);
    }
}

auto NtEventRouter::awaitCollectionCreated(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mCollectionCreateWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        cancelCollectionCreated(makeError(ErrorCategory::General,
                                          CommonErrorCode::Timeout,
                                          "Timed out waiting for onCreateNewCollectionItemSuccess"));
    });
    return fut;
}

void NtEventRouter::cancelCollectionCreated(const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mCollectionCreateWaiters);
        mCollectionCreateWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillCollectionCreated(std::string cid) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mCollectionCreateWaiters);
        mCollectionCreateWaiters.clear();
    }
    for (auto& w: waiters) {
        if (cid.empty()) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "onCreateNewCollectionItemSuccess returned empty cid"));
        } else {
            w.resolve(cid);
        }
    }
}

void NtEventRouter::ensureServiceListenersAttached(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
    if (!mProfileAttached) {
        if (const auto profSvc = resolveKernelService(isolate, ctx, "ProfileService"); !profSvc.IsEmpty()) {
            const auto handlers = v8::Object::New(isolate);
            bindFnProp(isolate, ctx, handlers, "onSelfStatusChanged", &onSelfStatusChangedCallback);
            bindFnProp(isolate, ctx, handlers, "onStatusUpdate", &onStatusUpdateCallback);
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
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, guildSvc, "addKernelGuildListener", args);
        ++attachedServices;
    }

    ensureServiceListenersAttached(isolate, ctx);
    routerLogger().debug("Kernel session listeners registered (services={})", attachedServices);
}

} // namespace CloverNT::Core::NtEngine
