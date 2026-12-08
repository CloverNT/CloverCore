#pragma once
#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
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

namespace CloverNT::Core::NtEngine::RouterDetail {

inline auto routerLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("NtEventRouter");
    return *inst;
}

inline auto msgLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("Message");
    return *inst;
}

inline auto noticeLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("Notice");
    return *inst;
}

inline auto requestLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("Request");
    return *inst;
}

[[nodiscard]] inline bool markBoundedSeen(std::mutex& mtx, std::deque<std::string>& ring, const std::string_view key) {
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

[[nodiscard]] inline bool markSentMsgSeen(const std::string_view msgId) {
    static auto* const sMutex  = new std::mutex{};
    static auto* const sRecent = new std::deque<std::string>{};
    return markBoundedSeen(*sMutex, *sRecent, msgId);
}

[[nodiscard]] inline bool markRecallSeen(const std::int32_t     chatType,
                                         const std::string_view peerUid,
                                         const std::int64_t     msgSeq,
                                         const std::string_view msgId) {
    static auto* const sMutex  = new std::mutex{};
    static auto* const sRecent = new std::deque<std::string>{};
    const auto         key     = msgSeq > 0 ? std::format("{}:{}:seq:{}", chatType, peerUid, msgSeq)
                                            : std::format("{}:{}:id:{}", chatType, peerUid, msgId);
    return markBoundedSeen(*sMutex, *sRecent, key);
}

[[nodiscard]] inline bool markFileUploadSeen(const std::int32_t     chatType,
                                             const std::string_view peerUid,
                                             const std::string_view msgId,
                                             const std::string_view fileUuid) {
    static auto* const sMutex  = new std::mutex{};
    static auto* const sRecent = new std::deque<std::string>{};
    return markBoundedSeen(*sMutex, *sRecent, std::format("{}:{}:{}:{}", chatType, peerUid, msgId, fileUuid));
}

[[nodiscard]] inline bool
markGroupNotifySeen(const std::int64_t groupId, const std::string_view seq, const int type, const int status) {
    static auto* const sMutex  = new std::mutex{};
    static auto* const sRecent = new std::deque<std::string>{};
    return markBoundedSeen(*sMutex, *sRecent, std::format("{}:{}:{}:{}", groupId, seq, type, status));
}

[[nodiscard]] inline bool markFriendReqSeen(const std::string_view flag) {
    static auto* const sMutex  = new std::mutex{};
    static auto* const sRecent = new std::deque<std::string>{};
    return markBoundedSeen(*sMutex, *sRecent, flag);
}

[[nodiscard]] inline bool markGroupMuteSeen(const std::int64_t groupId, const std::string_view uid, const bool muted) {
    static auto* const sMutex  = new std::mutex{};
    static auto* const sRecent = new std::deque<std::string>{};
    const auto         bucket  = nowUnixSeconds() / 2;
    return markBoundedSeen(*sMutex, *sRecent, std::format("{}:{}:{}:{}", groupId, uid, muted ? 1 : 0, bucket));
}

[[nodiscard]] inline auto normalizePathKey(const std::string_view raw) -> std::string {
    std::string out;
    out.reserve(raw.size());
    for (const char ch: raw) {
        out.push_back(ch == '\\' ? '/' : ch);
    }
    return out;
}

[[nodiscard]] inline auto sanitizeEventText(const std::string_view text, const std::size_t maxLen = 512)
        -> std::string {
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

[[nodiscard]] inline auto fmtNamedId(const std::string_view name, const std::int64_t id) -> std::string {
    if (!name.empty()) {
        return std::format("{}({})", sanitizeEventText(name, 48), id);
    }
    return std::to_string(id);
}

[[nodiscard]] inline auto fmtGroupTag(const std::string_view groupName, const std::int64_t groupId) -> std::string {
    if (!groupName.empty()) {
        return std::format("[Group: {}({})]", sanitizeEventText(groupName, 48), groupId);
    }
    return std::format("[Group: {}]", groupId);
}

[[nodiscard]] inline auto summarizeSegments(const CloverNT::Event::MessageEvent& ev) -> std::string {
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
        noticeLogger().info("[Group: {}] WholeMute: {} (by {})", ev.groupId, ev.enabled ? "on" : "off", ev.operatorUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupNameChange>) {
        noticeLogger().info(
                "[Group: {}] Rename -> \"{}\" (by {})", ev.groupId, sanitizeEventText(ev.newName, 64), ev.operatorUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupCardChange>) {
        noticeLogger().info(R"([Group: {}] Card: {} "{}" -> "{}")",
                            ev.groupId,
                            ev.userUin,
                            sanitizeEventText(ev.oldCard, 48),
                            sanitizeEventText(ev.newCard, 48));
    } else if constexpr (std::same_as<Topic, Evs::GroupTitleChange>) {
        noticeLogger().info("[Group: {}] Title: {} -> \"{}\"", ev.groupId, ev.userUin, sanitizeEventText(ev.title, 48));
    } else if constexpr (std::same_as<Topic, Evs::GroupEssenceChange>) {
        noticeLogger().info(
                "[Group: {}] Essence: {}{} (by {})", ev.groupId, ev.added ? '+' : '-', ev.messageId, ev.operatorUin);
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

inline void scheduleJsTimeout(v8::Isolate*                 isolate,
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
                     if (auto* const holder =
                                 static_cast<std::function<void()>*>(info.Data().As<v8::External>()->Value());
                         holder != nullptr) {
                         const auto fn = std::move(*holder);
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

void onMsgArrayReceived(const v8::FunctionCallbackInfo<v8::Value>& info);
void onOnlineOrOfflineFileMsgCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onAddSendMsgReceived(const v8::FunctionCallbackInfo<v8::Value>& info);
void onMsgRecallCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onInputStatusPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onKickedOffLineCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onDoubtBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onBuddyDeletedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onGroupNotifiesUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onMemberInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onShutUpMemberListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onSearchMemberChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onMsgInfoListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onRichMediaUploadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onRichMediaDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onEmojiDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onSearchGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onGroupListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onGroupDetailInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onGetGroupBulletinListResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onRecentContactListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onGuildSelfTinyIdCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onSelfStatusChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onStatusUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onSearchResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onSearchGroupResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onSearchLocalInfoResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onCreateNewCollectionItemSuccessCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onNumSettingChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onProfileSimpleChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onVipDataFlagChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onVasMaterialChangedByPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onSkinThemeInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onVasGroupUserQuotasChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void onGuildUserAvatarPendantsUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);

} // namespace CloverNT::Core::NtEngine::RouterDetail
