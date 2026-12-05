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
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <string>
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

    void upsertAndDiffGroupObject(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj) {
        auto grp = parseGroupObject(isolate, ctx, obj);
        if (grp.groupId <= 0) {
            return;
        }
        const auto prev = NtStore::instance().getGroup(grp.groupId);
        NtStore::instance().upsertGroup(grp);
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
                if (const auto fVal = getProp(ctx, el, "fileElement"); fVal->IsObject()) {
                    const auto fObj = fVal.As<v8::Object>();
                    if (hydrated.chatType == 2) {
                        (void) emitNtEvent<CloverNT::Event::Events::GroupFileUpload>(
                                CloverNT::Event::GroupFileUploadEvent{
                                        .groupId   = hydrated.groupId,
                                        .userUin   = hydrated.senderUin,
                                        .fileId    = toUtf8(isolate, getProp(ctx, fObj, "fileUuid")),
                                        .fileName  = toUtf8(isolate, getProp(ctx, fObj, "fileName")),
                                        .fileSize  = toInt64(ctx, getProp(ctx, fObj, "fileSize")),
                                        .busId     = toInt32(ctx, getProp(ctx, fObj, "fileBizId"), 102),
                                        .timestamp = hydrated.timestamp,
                                });
                    } else if (hydrated.chatType == 1) {
                        (void) emitNtEvent<CloverNT::Event::Events::FriendFileUpload>(
                                CloverNT::Event::FriendFileUploadEvent{
                                        .userUin   = hydrated.senderUin,
                                        .fileId    = toUtf8(isolate, getProp(ctx, fObj, "fileUuid")),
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
                } else if (subType == 4 && hydrated.chatType == 2) { // groupElement
                    if (const auto grpVal = getProp(ctx, gObj, "groupElement"); grpVal->IsObject()) {
                        const auto grpObj = grpVal.As<v8::Object>();
                        const int  gType  = toInt32(ctx, getProp(ctx, grpObj, "type"), 0);
                        const auto memUid = toUtf8(isolate, getProp(ctx, grpObj, "memberUid"));
                        const auto admUid = toUtf8(isolate, getProp(ctx, grpObj, "adminUid"));
                        if (gType == 1) {
                            (void) emitNtEvent<CloverNT::Event::Events::GroupMemberIncrease>(
                                    CloverNT::Event::GroupMemberIncreaseEvent{
                                            .groupId     = hydrated.groupId,
                                            .userUin     = resolveUinFromKernelSync(isolate, ctx, memUid),
                                            .userUid     = memUid,
                                            .operatorUin = resolveUinFromKernelSync(isolate, ctx, admUid),
                                            .operatorUid = admUid,
                                            .subType     = "approve",
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (gType == 3) {
                            (void) emitNtEvent<CloverNT::Event::Events::GroupMemberDecrease>(
                                    CloverNT::Event::GroupMemberDecreaseEvent{
                                            .groupId     = hydrated.groupId,
                                            .userUin     = resolveUinFromKernelSync(isolate, ctx, memUid),
                                            .userUid     = memUid,
                                            .operatorUin = resolveUinFromKernelSync(isolate, ctx, admUid),
                                            .operatorUid = admUid,
                                            .subType     = "kick",
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (gType == 5) {
                            const auto shutVal = getProp(ctx, grpObj, "shutUp");
                            bool       enabled = true;
                            if (shutVal->IsObject()) {
                                enabled = toInt64(ctx, getProp(ctx, shutVal.As<v8::Object>(), "duration")) > 0;
                            }
                            (void) emitNtEvent<CloverNT::Event::Events::GroupWholeMute>(
                                    CloverNT::Event::GroupWholeMuteEvent{
                                            .groupId     = hydrated.groupId,
                                            .operatorUin = resolveUinFromKernelSync(isolate, ctx, admUid),
                                            .operatorUid = admUid,
                                            .enabled     = enabled,
                                            .timestamp   = hydrated.timestamp,
                                    });
                        } else if (gType == 7) {
                            const auto newName = toUtf8(isolate, getProp(ctx, grpObj, "groupName"));
                            if (!newName.empty()) {
                                (void) emitNtEvent<CloverNT::Event::Events::GroupNameChange>(
                                        CloverNT::Event::GroupNameChangeEvent{
                                                .groupId     = hydrated.groupId,
                                                .operatorUin = resolveUinFromKernelSync(isolate, ctx, memUid),
                                                .newName     = newName,
                                                .timestamp   = hydrated.timestamp,
                                        });
                            }
                        } else if (gType == 8) {
                            (void) emitNtEvent<CloverNT::Event::Events::GroupAdminChange>(
                                    CloverNT::Event::GroupAdminChangeEvent{
                                            .groupId   = hydrated.groupId,
                                            .userUin   = resolveUinFromKernelSync(isolate, ctx, memUid),
                                            .userUid   = memUid,
                                            .enabled   = toInt32(ctx, getProp(ctx, grpObj, "role")) == 3,
                                            .timestamp = hydrated.timestamp,
                                    });
                        }
                    }
                } else if (subType == 5) { // buddyElement (New friend added)
                    const auto  budVal = getProp(ctx, gObj, "buddyElement");
                    std::string uid    = hydrated.peerUid;
                    std::string nick   = hydrated.senderName;
                    if (budVal->IsObject()) {
                        const auto bObj = budVal.As<v8::Object>();
                        if (auto bUid = toUtf8(isolate, getProp(ctx, bObj, "friendUid")); !bUid.empty())
                            uid = std::move(bUid);
                        if (auto bNick = toUtf8(isolate, getProp(ctx, bObj, "newFriendNick")); !bNick.empty())
                            nick = std::move(bNick);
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
                                    const auto jp = it["jp"].get<std::string>();
                                    if (const auto pos = jp.find("msgseq="); pos != std::string::npos) {
                                        try {
                                            essSeq = std::stoll(jp.substr(pos + 7));
                                        } catch (...) {}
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
        if (const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, info[0].As<v8::Object>());
            !hydrated.segments.empty()) {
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
        const auto senderUin = stored ? stored->senderUin : resolveUinFromKernelSync(isolate, ctx, peerUid);
        (void) emitNtEvent<CloverNT::Event::Events::MessageRecalled>(CloverNT::Event::MessageRecalledEvent{
                .messageId   = stored ? stored->messageId : 0,
                .msgId       = msgId,
                .msgSeq      = seq,
                .chatType    = chatType,
                .peerUid     = peerUid,
                .groupId     = groupId,
                .senderUin   = senderUin,
                .senderUid   = senderUid,
                .operatorUin = senderUin,
                .operatorUid = senderUid,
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
        auto uid = toUtf8(isolate, getProp(ctx, obj, "fromUin"));
        if (uid.empty()) {
            uid = toUtf8(isolate, getProp(ctx, obj, "peerUid"));
        }
        std::int64_t uin = toInt64(ctx, getProp(ctx, obj, "uin"), 0);
        if (uin == 0 && !uid.empty()) {
            try {
                uin = std::stoll(uid);
            } catch (...) {
                uin = resolveUinFromKernelSync(isolate, ctx, uid);
            }
        }
        if (uin > 0 || !uid.empty()) {
            (void) emitNtEvent<CloverNT::Event::Events::FriendTyping>(CloverNT::Event::FriendTypingEvent{
                    .userUin   = uin,
                    .userUid   = std::move(uid),
                    .timestamp = nowUnixSeconds(),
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
        const auto reqs = reqsVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < reqs->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!reqs->Get(ctx, i).ToLocal(&v) || !v->IsObject())
                continue;
            const auto            r         = v.As<v8::Object>();
            const auto            friendUid = toUtf8(isolate, getProp(ctx, r, "friendUid"));
            const auto            reqTime   = toInt64(ctx, getProp(ctx, r, "reqTime"), nowUnixSeconds());
            const int             reqType   = toInt32(ctx, getProp(ctx, r, "reqType"));
            const bool            isDecided = toBool(isolate, getProp(ctx, r, "isDecide"), false);
            Nt::FriendRequestInfo req{
                    .flag          = std::format("friend:{}:{}", friendUid, reqTime),
                    .initiatorUid  = friendUid,
                    .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, friendUid),
                    .initiatorName = toUtf8(isolate, getProp(ctx, r, "friendNick")),
                    .comment       = toUtf8(isolate, getProp(ctx, r, "extWords")),
                    .source        = toUtf8(isolate, getProp(ctx, r, "nameMore")),
                    .timestamp     = reqTime,
                    .state         = reqType,
            };
            NtStore::instance().upsertFriendRequest(req);
            if (!isDecided && (reqType == 1 || reqType == 9)) {
                (void) emitNtEvent<CloverNT::Event::Events::FriendRequest>(req);
            }
        }
    }

    void onDoubtBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto data   = info[0].As<v8::Object>();
        auto       arrVal = getProp(ctx, data, "doubtList");
        if (!arrVal->IsArray()) {
            arrVal = getProp(ctx, data, "buddyReqs");
        }
        if (!arrVal->IsArray()) {
            return;
        }
        const auto arr = arrVal.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> v;
            if (!arr->Get(ctx, i).ToLocal(&v) || !v->IsObject())
                continue;
            const auto r   = v.As<v8::Object>();
            auto       uid = toUtf8(isolate, getProp(ctx, r, "uid"));
            if (uid.empty())
                uid = toUtf8(isolate, getProp(ctx, r, "friendUid"));
            if (uid.empty())
                continue;
            const auto reqTime = toInt64(ctx, getProp(ctx, r, "reqTime"), nowUnixSeconds());
            NtStore::instance().upsertDoubtFriendRequest(Nt::FriendRequestInfo{
                    .flag          = std::format("doubt:{}:{}", uid, reqTime),
                    .initiatorUid  = uid,
                    .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, uid),
                    .initiatorName = toUtf8(isolate, getProp(ctx, r, "nick")),
                    .comment       = toUtf8(isolate, getProp(ctx, r, "msg")),
                    .source        = toUtf8(isolate, getProp(ctx, r, "source")),
                    .timestamp     = reqTime,
                    .state         = 0,
            });
        }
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
        v8::Local<v8::Array>  notifies;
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
                try {
                    groupId = std::stoll(grpCode);
                } catch (...) {}
            }
            std::string u1Uid, u1Nick, u2Uid, u2Nick, u3Uid;
            if (const auto u1 = getProp(ctx, n, "user1"); u1->IsObject()) {
                u1Uid  = toUtf8(isolate, getProp(ctx, u1.As<v8::Object>(), "uid"));
                u1Nick = toUtf8(isolate, getProp(ctx, u1.As<v8::Object>(), "nickName"));
            }
            if (const auto u2 = getProp(ctx, n, "user2"); u2->IsObject()) {
                u2Uid  = toUtf8(isolate, getProp(ctx, u2.As<v8::Object>(), "uid"));
                u2Nick = toUtf8(isolate, getProp(ctx, u2.As<v8::Object>(), "nickName"));
            }
            if (const auto u3 = getProp(ctx, n, "user3"); u3->IsObject()) {
                u3Uid = toUtf8(isolate, getProp(ctx, u3.As<v8::Object>(), "uid"));
            }
            const auto ts = toInt64(ctx, getProp(ctx, n, "actionTime"), nowUnixSeconds());

            if (type == 1 || type == 2 || type == 4 || type == 5) {
                Nt::GroupRequestInfo req{
                        .flag          = std::format("group:{}:{}:{}", groupId, seq, type),
                        .seq           = seq,
                        .groupId       = groupId,
                        .groupName     = groupName,
                        .subType       = (type == 1) ? "add" : "invite",
                        .initiatorUid  = u1Uid,
                        .initiatorUin  = resolveUinFromKernelSync(isolate, ctx, u1Uid),
                        .initiatorName = u1Nick,
                        .invitorUid    = u2Uid,
                        .invitorUin    = resolveUinFromKernelSync(isolate, ctx, u2Uid),
                        .invitorName   = u2Nick,
                        .actorUin      = resolveUinFromKernelSync(isolate, ctx, u3Uid),
                        .comment       = toUtf8(isolate, getProp(ctx, n, "postscript")),
                        .timestamp     = ts,
                        .state         = status,
                };
                NtStore::instance().upsertGroupRequest(req);
                if (status == 1) {
                    (void) emitNtEvent<CloverNT::Event::Events::GroupRequest>(req);
                }
            } else if (type == 7 || type == 13) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupMemberDecrease>(
                        CloverNT::Event::GroupMemberDecreaseEvent{
                                .groupId     = groupId,
                                .userUin     = resolveUinFromKernelSync(isolate, ctx, u1Uid),
                                .userUid     = u1Uid,
                                .operatorUin = resolveUinFromKernelSync(isolate, ctx, u2Uid),
                                .operatorUid = u2Uid,
                                .subType     = (type == 13) ? "leave" : "kick",
                                .timestamp   = ts,
                        });
            } else if (type == 9 || type == 16) {
                (void) emitNtEvent<CloverNT::Event::Events::GroupDisband>(CloverNT::Event::GroupDisbandEvent{
                        .groupId     = groupId,
                        .operatorUin = resolveUinFromKernelSync(isolate, ctx, u1Uid),
                        .timestamp   = ts,
                });
            }
        }
    }

    void onMemberInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 3) {
            return;
        }
        std::int64_t groupId = 0;
        try {
            groupId = std::stoll(toUtf8(isolate, info[0]));
        } catch (...) {}
        if (groupId <= 0) {
            return;
        }
        const auto now = nowUnixSeconds();
        forEachV8MapOrObject(isolate, ctx, info[2], [&](std::string mapUid, v8::Local<v8::Value> val) {
            if (!val->IsObject())
                return;
            const auto o = val.As<v8::Object>();

            Nt::GroupMemberInfo cur{};
            cur.groupId = groupId;
            cur.uid     = toUtf8(isolate, getProp(ctx, o, "uid"));
            if (cur.uid.empty())
                cur.uid = std::move(mapUid);
            cur.uin = toInt64(ctx, getProp(ctx, o, "uin"));
            if (cur.uin == 0 && !cur.uid.empty()) {
                cur.uin = resolveUinFromKernelSync(isolate, ctx, cur.uid);
            } else if (cur.uin > 0 && !cur.uid.empty()) {
                NtStore::instance().recordUidUin(cur.uid, cur.uin);
            }
            cur.nickname        = toUtf8(isolate, getProp(ctx, o, "nick"));
            cur.card            = toUtf8(isolate, getProp(ctx, o, "cardName"));
            const int roleNum   = toInt32(ctx, getProp(ctx, o, "role"));
            cur.role            = (roleNum == 4) ? "owner" : (roleNum == 3 ? "admin" : "member");
            cur.specialTitle    = toUtf8(isolate, getProp(ctx, o, "memberSpecialTitle"));
            cur.shutUpTimestamp = toInt64(ctx, getProp(ctx, o, "shutUpTimestamp"));

            const auto prev = NtStore::instance().upsertGroupMemberSnapshot(groupId, cur);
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
        });
    }

    void onShutUpMemberListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 2 || !info[1]->IsArray()) {
            return;
        }
        std::int64_t groupId = 0;
        try {
            groupId = std::stoll(toUtf8(isolate, info[0]));
        } catch (...) {}
        if (groupId <= 0)
            return;
        const auto now = nowUnixSeconds();
        const auto arr = info[1].As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject())
                continue;
            const auto o      = elem.As<v8::Object>();
            const auto uid    = toUtf8(isolate, getProp(ctx, o, "uid"));
            const auto shutTs = toInt64(ctx, getProp(ctx, o, "shutUpTimestamp"));
            if (uid.empty())
                continue;
            if (auto snap = NtStore::instance().getGroupMemberSnapshot(groupId, uid)) {
                if (snap->shutUpTimestamp != shutTs) {
                    snap->shutUpTimestamp = shutTs;
                    (void) NtStore::instance().upsertGroupMemberSnapshot(groupId, *snap);
                    const auto dur = shutTs > now ? (shutTs - now) : 0;
                    (void) emitNtEvent<CloverNT::Event::Events::GroupMute>(CloverNT::Event::GroupMuteEvent{
                            .groupId         = groupId,
                            .userUin         = snap->uin,
                            .userUid         = uid,
                            .operatorUin     = 0,
                            .operatorUid     = {},
                            .durationSeconds = dur,
                            .timestamp       = now,
                    });
                }
            }
        }
    }

    void scheduleJsTimeout(v8::Isolate*           isolate,
                           v8::Local<v8::Context> ctx,
                           const std::uint32_t    timeoutMs,
                           std::function<void()>  onTimeout) {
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

            // Diff emojiLikesList -> GroupReactionEvent
            if (const auto hydrated = Codec::hydrateMessageRecord(isolate, ctx, msgObj); hydrated.chatType == 2) {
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
                        if (const auto text = toUtf8(isolate, getProp(ctx, ptt.As<v8::Object>(), "text"));
                            !text.empty()) {
                            NtEventRouter::instance().fulfillPttTextTranslation(msgId, text);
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
        if (const auto cm = getProp(ctx, obj, "clientMsg"); !cm.IsEmpty() && cm->IsArrayBufferView()) {
            res.clientMsg = extractV8Bytes(cm);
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
        const auto obj    = info[0].As<v8::Object>();
        const auto msgId  = toUtf8(isolate, getProp(ctx, obj, "msgId"));
        const auto elemId = toUtf8(isolate, getProp(ctx, obj, "msgElementId"));
        const auto fileId = toUtf8(isolate, getProp(ctx, obj, "fileId"));
        auto       path   = toUtf8(isolate, getProp(ctx, obj, "filePath"));
        if (path.empty()) {
            path = toUtf8(isolate, getProp(ctx, obj, "saveAsPath"));
        }
        if (!msgId.empty() && msgId != "0" && !path.empty()) {
            NtStore::instance().updateMediaElementPath(msgId, elemId, path);
        }
        if (!msgId.empty()) {
            NtEventRouter::instance().fulfillRichMediaDownload(msgId, elemId, path);
        }
        if (!fileId.empty()) {
            NtEventRouter::instance().fulfillRichMediaDownload("file", fileId, path);
        }
        if (const auto cfi = getProp(ctx, obj, "commonFileInfo"); cfi->IsObject()) {
            const auto uuid = toUtf8(isolate, getProp(ctx, cfi.As<v8::Object>(), "uuid"));
            if (!uuid.empty() && uuid != fileId) {
                NtEventRouter::instance().fulfillRichMediaDownload("file", uuid, path);
            }
        }
    }

    void onEmojiDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        if (info.Length() < 1 || !info[0]->IsObject()) {
            return;
        }
        const auto obj = info[0].As<v8::Object>();
        auto       eId = toUtf8(isolate, getProp(ctx, obj, "emojiId"));
        if (eId.empty()) {
            eId = toUtf8(isolate, getProp(ctx, obj, "eId"));
        }
        auto path = toUtf8(isolate, getProp(ctx, obj, "path"));
        if (path.empty()) {
            path = toUtf8(isolate, getProp(ctx, obj, "filePath"));
        }
        if (!eId.empty()) {
            NtEventRouter::instance().fulfillEmojiDownload(eId, std::move(path));
        }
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
        const bool              isEnd = toBool(isolate, getProp(ctx, updObj, "isEnd"), true);
        Nt::GroupFileListResult partial;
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
                        const auto fi  = fiVal.As<v8::Object>();
                        const auto sha = getProp(ctx, fi, "sha");
                        const auto md5 = getProp(ctx, fi, "md5");
                        partial.files.push_back(Nt::GroupFileInfo{
                                .fileId         = toUtf8(isolate, getProp(ctx, fi, "fileId")),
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
                        const auto fo       = foVal.As<v8::Object>();
                        auto       folderId = toUtf8(isolate, getProp(ctx, fo, "folderId"));
                        if (folderId.empty()) {
                            folderId = toUtf8(isolate, getProp(ctx, fo, "strFolderId"));
                        }
                        auto folderName = toUtf8(isolate, getProp(ctx, fo, "folderName"));
                        if (folderName.empty()) {
                            folderName = toUtf8(isolate, getProp(ctx, fo, "strFolderName"));
                        }
                        partial.folders.push_back(Nt::GroupFolderInfo{
                                .folderId       = std::move(folderId),
                                .parentFolderId = toUtf8(isolate, getProp(ctx, fo, "parentFolderId")),
                                .folderName     = std::move(folderName),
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
        NtEventRouter::instance().fulfillGroupFileUpdate(reqId, std::move(partial), isEnd);
    }

    void onGroupListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const           isolate = info.GetIsolate();
        const v8::HandleScope hs(isolate);
        const auto            ctx = isolate->GetCurrentContext();
        for (int a = 0; a < info.Length(); ++a) {
            if (!info[a]->IsArray())
                continue;
            const auto arr = info[a].As<v8::Array>();
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                    upsertAndDiffGroupObject(isolate, ctx, elem.As<v8::Object>());
                }
            }
        }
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
        for (const std::string_view key: {"feeds", "inst", "feedsRecords"}) {
            const auto feedsVal = getProp(ctx, resObj, key);
            if (!feedsVal->IsArray())
                continue;
            const auto arr = feedsVal.As<v8::Array>();
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsObject()) {
                    out.push_back(parseGroupBulletinFeed(isolate, ctx, elem.As<v8::Object>()));
                }
            }
            if (!out.empty()) {
                break;
            }
        }
        if (groupId > 0) {
            NtStore::instance().setGroupAnnouncements(groupId, out);
            NtEventRouter::instance().fulfillGroupAnnouncements(groupId, std::move(out));
        }
    }

    void inspectRecentContactArray(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Array> arr) {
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

    void bindFnProp(v8::Isolate*           isolate,
                    v8::Local<v8::Context> ctx,
                    v8::Local<v8::Object>  obj,
                    std::string_view       name,
                    v8::FunctionCallback   cb) {
        v8::Local<v8::Function> fn;
        if (v8::Function::New(ctx, cb).ToLocal(&fn)) {
            setProp(ctx, obj, name, fn);
        }
    }

} // namespace

auto parseGroupObject(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj) -> Nt::GroupInfo {
    Nt::GroupInfo g;
    g.groupCode = toUtf8(isolate, getProp(ctx, obj, "groupCode"));
    try {
        g.groupId = std::stoll(g.groupCode);
    } catch (...) {}
    g.groupName = toUtf8(isolate, getProp(ctx, obj, "groupName"));
    if (g.groupName.empty()) {
        g.groupName = toUtf8(isolate, getProp(ctx, obj, "longGroupName"));
    }
    g.remark         = toUtf8(isolate, getProp(ctx, obj, "remarkName"));
    g.memberCount    = toInt32(ctx, getProp(ctx, obj, "memberCount"));
    g.maxMemberCount = toInt32(ctx, getProp(ctx, obj, "maxMember"));
    g.groupLevel     = toInt32(ctx, getProp(ctx, obj, "troopLevel"), toInt32(ctx, getProp(ctx, obj, "groupGrade")));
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
    g.createTime = toInt64(ctx, getProp(ctx, obj, "createTime"));
    if (const auto memoVal = getProp(ctx, obj, "richFingerMemo"); !memoVal.IsEmpty() && memoVal->IsString()) {
        g.description = toUtf8(isolate, memoVal);
    } else if (const auto rawMemo = getProp(ctx, obj, "groupMemo"); !rawMemo.IsEmpty()) {
        if (rawMemo->IsArrayBufferView()) {
            const auto bytes = extractV8Bytes(rawMemo);
            g.description.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        } else {
            g.description = toUtf8(isolate, rawMemo);
        }
    }
    const int role  = toInt32(ctx, getProp(ctx, obj, "memberRole"));
    g.isOwner       = role == 4;
    g.isAdmin       = role == 3 || role == 4;
    const auto shut = toInt64(
            ctx, getProp(ctx, obj, "shutUpAllTimestamp"), toInt64(ctx, getProp(ctx, obj, "groupShutupExpireTime")));
    g.wholeMuted = (shut != 0);
    if (g.groupId > 0) {
        g.avatarUrl = formatGroupAvatarUrl(g.groupId);
    }
    return g;
}

auto parseGroupBulletinFeed(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> f)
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
        ann.content     = toUtf8(isolate, getProp(ctx, mObj, "text"));
        if (ann.content.empty()) {
            ann.content = toUtf8(isolate, getProp(ctx, mObj, "textFace"));
        }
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
    mBulletinWaiters.clear();
    mDownloadWaiters.clear();
    mUploadWaiters.clear();
    mEmojiWaiters.clear();
    mPttWaiters.clear();
    mQrWaiters.clear();
    mAttached = false;
}

auto NtEventRouter::awaitGroupFileList(v8::Isolate*           isolate,
                                       v8::Local<v8::Context> ctx,
                                       const std::int32_t     reqId,
                                       const std::uint32_t    timeoutMs) -> Async::Future<Nt::GroupFileListResult> {
    Async::Promise<Nt::GroupFileListResult> p;
    auto                                    fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupFileWaiters[reqId] = GroupFileWaiter{.promise = std::move(p), .accumulated = {}};
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, reqId]() {
        std::optional<GroupFileWaiter> expired;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mGroupFileWaiters.find(reqId); it != mGroupFileWaiters.end()) {
                expired = std::move(it->second);
                mGroupFileWaiters.erase(it);
            }
        }
        if (expired) {
            expired->promise.resolve(std::move(expired->accumulated));
        }
    });
    return fut;
}

void NtEventRouter::fulfillGroupFileUpdate(const std::int32_t      reqId,
                                           Nt::GroupFileListResult partial,
                                           const bool              isEnd) {
    std::optional<GroupFileWaiter> done;
    {
        std::lock_guard lock(mWaitMutex);
        const auto      it = mGroupFileWaiters.find(reqId);
        if (it == mGroupFileWaiters.end()) {
            return;
        }
        for (auto& f: partial.files) {
            it->second.accumulated.files.push_back(std::move(f));
        }
        for (auto& fo: partial.folders) {
            it->second.accumulated.folders.push_back(std::move(fo));
        }
        if (isEnd) {
            done = std::move(it->second);
            mGroupFileWaiters.erase(it);
        }
    }
    if (done) {
        done->promise.resolve(std::move(done->accumulated));
    }
}

auto NtEventRouter::awaitGroupAnnouncements(v8::Isolate*           isolate,
                                            v8::Local<v8::Context> ctx,
                                            const std::int64_t     groupId,
                                            const std::uint32_t    timeoutMs)
        -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> {
    Async::Promise<std::vector<Nt::GroupAnnouncementInfo>> p;
    auto                                                   fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mBulletinWaiters[groupId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, groupId]() {
        std::vector<Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mBulletinWaiters.find(groupId); it != mBulletinWaiters.end()) {
                waiters = std::move(it->second);
                mBulletinWaiters.erase(it);
            }
        }
        if (!waiters.empty()) {
            const auto cached = NtStore::instance().getGroupAnnouncements(groupId).value_or(
                    std::vector<Nt::GroupAnnouncementInfo>{});
            for (auto& w: waiters) {
                w.resolve(cached);
            }
        }
    });
    return fut;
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

auto NtEventRouter::awaitRichMediaDownload(v8::Isolate*           isolate,
                                           v8::Local<v8::Context> ctx,
                                           std::string            msgId,
                                           std::string            elementId,
                                           const std::uint32_t    timeoutMs) -> Async::Future<std::string> {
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
            w.resolve(std::string{});
        }
    });
    return fut;
}

void NtEventRouter::fulfillRichMediaDownload(const std::string_view msgId,
                                             const std::string_view elementId,
                                             std::string            filePath) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        const auto      exactKey = std::format("{}:{}", msgId, elementId);
        if (const auto it = mDownloadWaiters.find(exactKey); it != mDownloadWaiters.end()) {
            for (auto& w: it->second)
                waiters.push_back(std::move(w));
            mDownloadWaiters.erase(it);
        }
        if (const auto it = mDownloadWaiters.find(std::string{msgId}); it != mDownloadWaiters.end()) {
            for (auto& w: it->second)
                waiters.push_back(std::move(w));
            mDownloadWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(filePath);
    }
}

auto NtEventRouter::awaitRichMediaUpload(v8::Isolate*           isolate,
                                         v8::Local<v8::Context> ctx,
                                         std::string            transferKey,
                                         const std::uint32_t    timeoutMs) -> Async::Future<UploadedRichMediaResult> {
    Async::Promise<UploadedRichMediaResult> p;
    auto                                    fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mUploadWaiters[transferKey].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, transferKey]() {
        std::vector<Async::Promise<UploadedRichMediaResult>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mUploadWaiters.find(transferKey); it != mUploadWaiters.end()) {
                waiters = std::move(it->second);
                mUploadWaiters.erase(it);
            }
        }
        for (auto& w: waiters) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "Timed out waiting for onRichMediaUploadComplete"));
        }
    });
    return fut;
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
        if (waiters.empty() && mUploadWaiters.size() == 1) {
            auto it = mUploadWaiters.begin();
            for (auto& w: it->second)
                waiters.push_back(std::move(w));
            mUploadWaiters.erase(it);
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
        std::vector<Async::Promise<std::string>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mEmojiWaiters.find(emojiKey); it != mEmojiWaiters.end()) {
                waiters = std::move(it->second);
                mEmojiWaiters.erase(it);
            }
        }
        for (auto& w: waiters) {
            w.resolve(std::string{});
        }
    });
    return fut;
}

void NtEventRouter::fulfillEmojiDownload(const std::string_view emojiKey, std::string filePath) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mEmojiWaiters.find(std::string{emojiKey}); it != mEmojiWaiters.end()) {
            waiters = std::move(it->second);
            mEmojiWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(filePath);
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
        std::vector<Async::Promise<std::string>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mPttWaiters.find(msgId); it != mPttWaiters.end()) {
                waiters = std::move(it->second);
                mPttWaiters.erase(it);
            }
        }
        for (auto& w: waiters) {
            w.resolve(std::string{});
        }
    });
    return fut;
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

auto NtEventRouter::awaitQrCode(v8::Isolate* isolate, v8::Local<v8::Context> ctx, const std::uint32_t timeoutMs)
        -> Async::Future<Nt::QrCodeInfo> {
    Async::Promise<Nt::QrCodeInfo> p;
    auto                           fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mQrWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this]() {
        std::vector<Async::Promise<Nt::QrCodeInfo>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            waiters = std::move(mQrWaiters);
            mQrWaiters.clear();
        }
        if (!waiters.empty()) {
            const auto cached = NtStore::instance().getLastQrCode();
            for (auto& w: waiters) {
                if (cached) {
                    w.resolve(*cached);
                } else {
                    w.reject(makeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       "Timed out waiting for QR code picture"));
                }
            }
        }
    });
    return fut;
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

void NtEventRouter::attachToSession(v8::Isolate*           isolate,
                                    v8::Local<v8::Context> ctx,
                                    v8::Local<v8::Object>  sessionObj) {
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
        (void) callMethod(ctx, (*buddySvc).As<v8::Object>(), "addKernelBuddyListener", args);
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
        bindFnProp(isolate, ctx, handlers, "onGetGroupBulletinListResult", &onGetGroupBulletinListResultCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupBulletinChange", &onGetGroupBulletinListResultCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupNotifiesUpdated", &onGroupNotifiesUpdatedCallback);
        bindFnProp(isolate, ctx, handlers, "onGroupNotifiesUpdatedV2", &onGroupNotifiesUpdatedCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, (*grpSvc).As<v8::Object>(), "addKernelGroupListener", args);
        ++attachedServices;
    }

    if (auto rcSvc = callMethod(ctx, sessionObj, "getRecentContactService"); rcSvc && (*rcSvc)->IsObject()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onRecentContactListChanged", &onRecentContactListChangedCallback);
        bindFnProp(isolate, ctx, handlers, "onRecentContactListChangedVer2", &onRecentContactListChangedCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, (*rcSvc).As<v8::Object>(), "addKernelRecentContactListener", args);
        ++attachedServices;
    }

    if (const auto guildSvc = resolveKernelService(isolate, ctx, "GuildService"); !guildSvc.IsEmpty()) {
        const auto handlers = v8::Object::New(isolate);
        bindFnProp(isolate, ctx, handlers, "onGetSelfTinyId", &onGuildSelfTinyIdCallback);
        v8::Local<v8::Value> args[1] = {createJsListenerProxy(isolate, ctx, handlers)};
        (void) callMethod(ctx, guildSvc, "addKernelGuildListener", args);
        ++attachedServices;
    }

    routerLogger().debug("Kernel session listeners registered (services={})", attachedServices);
}

} // namespace CloverNT::Core::NtEngine
