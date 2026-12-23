#pragma once

#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/MessageCodec.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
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

namespace CloverNT::Core::Nt::RouterDetail {

inline auto RouterLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("NtEventRouter");
    return *inst;
}

inline auto MsgLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("Message");
    return *inst;
}

inline auto NoticeLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("Notice");
    return *inst;
}

inline auto RequestLogger() -> Logger& {
    static auto inst = LoggerRegistry::getInstance().getOrCreate("Request");
    return *inst;
}

[[nodiscard]] inline bool MarkSentMsgSeen(const std::string_view msgId) {
    return NtEventRouter::instance().markSentMsgSeen(msgId);
}

[[nodiscard]] inline bool MarkRecallSeen(const std::int32_t     chatType,
                                         const std::string_view peerUid,
                                         const std::int64_t     msgSeq,
                                         const std::string_view msgId) {
    return NtEventRouter::instance().markRecallSeen(chatType, peerUid, msgSeq, msgId);
}

[[nodiscard]] inline bool MarkFileUploadSeen(const std::int32_t     chatType,
                                             const std::string_view peerUid,
                                             const std::string_view msgId,
                                             const std::string_view fileUuid) {
    return NtEventRouter::instance().markFileUploadSeen(chatType, peerUid, msgId, fileUuid);
}

[[nodiscard]] inline bool
MarkGroupNotifySeen(const std::int64_t groupId, const std::string_view seq, const int type, const int status) {
    return NtEventRouter::instance().markGroupNotifySeen(groupId, seq, type, status);
}

[[nodiscard]] inline bool MarkFriendReqSeen(const std::string_view flag) {
    return NtEventRouter::instance().markFriendReqSeen(flag);
}

[[nodiscard]] inline bool MarkGroupMuteSeen(const std::int64_t groupId, const std::string_view uid, const bool muted) {
    return NtEventRouter::instance().markGroupMuteSeen(groupId, uid, muted, NowUnixSeconds() / 2);
}

[[nodiscard]] inline auto NormalizePathKey(const std::string_view raw) -> std::string {
    std::string out;
    out.reserve(raw.size());
    for (const char ch: raw) {
        out.push_back(ch == '\\' ? '/' : ch);
    }
    return out;
}

[[nodiscard]] inline auto SanitizeEventText(const std::string_view text, const std::size_t maxLen = 512)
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

[[nodiscard]] inline auto FmtNamedId(const std::string_view name, const std::int64_t id) -> std::string {
    if (!name.empty()) {
        return std::format("{}({})", SanitizeEventText(name, 48), id);
    }
    return std::to_string(id);
}

[[nodiscard]] inline auto FmtGroupTag(const std::string_view groupName, const std::int64_t groupId) -> std::string {
    if (!groupName.empty()) {
        return std::format("[Group: {}({})]", SanitizeEventText(groupName, 48), groupId);
    }
    return std::format("[Group: {}]", groupId);
}

[[nodiscard]] inline auto SummarizeSegments(const CloverNT::Event::MessageEvent& ev) -> std::string {
    std::string buf;
    if (ev.quote && !ev.quote->msgId.empty()) {
        buf.append(std::format("[reply:{}] ", ev.quote->msgId));
    } else if (ev.quote && ev.quote->msgSeq > 0) {
        buf.append(std::format("[reply:#{}] ", ev.quote->msgSeq));
    }
    for (const auto& seg: ev.segments) {
        seg.visit([&]<class SegT>(const SegT& s) {
            if constexpr (std::same_as<SegT, CloverNT::Nt::TextSeg>) {
                buf.append(s.text);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::AtAllSeg>) {
                buf.append("[@all]");
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::AtSeg>) {
                buf.append(std::format("[@{}]", s.uin));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ReplySeg>) {
                if (!s.msgId.empty()) {
                    buf.append(std::format("[reply:{}]", s.msgId));
                } else if (s.msgSeq > 0) {
                    buf.append(std::format("[reply:#{}]", s.msgSeq));
                } else {
                    buf.append("[reply]");
                }
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::FaceSeg>) {
                buf.append(std::format("[face:{}]", s.id));
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ImageSeg> ||
                                 std::same_as<SegT, CloverNT::Nt::MarketFaceSeg>) {
                buf.append("[image]");
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::VoiceSeg>) {
                buf.append("[voice]");
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::VideoSeg>) {
                buf.append("[video]");
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::FileSeg>) {
                buf.append(std::format("[file:{}]", s.name));
            } else {
                buf.append(std::format("[{}]", CloverNT::Nt::SegmentTypeName<SegT>()));
            }
        });
    }
    if (buf.empty()) {
        buf = ev.rawText;
    }
    return SanitizeEventText(buf);
}

template <CloverNT::Event::Detail::IsEventTopic Topic>
void LogRoutedEvent(const typename Topic::Payload& ev) {
    if (!Host::IsEventLogEnabled()) {
        return;
    }
    namespace Evs = CloverNT::Event::Events;

    if constexpr (std::same_as<Topic, Evs::Message>) {
        const auto sender = FmtNamedId(!ev.senderCard.empty() ? ev.senderCard : ev.senderName, ev.senderUin);
        if (ev.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group)) {
            MsgLogger().info("{} {} -> {} ({})",
                             FmtGroupTag(ev.groupName, ev.groupId),
                             sender,
                             SummarizeSegments(ev),
                             ev.msgId);
        } else {
            const auto tag =
                    ev.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Temp) ? "Temp" : "Private";
            MsgLogger().info("[{}: {}] -> {} ({})", tag, sender, SummarizeSegments(ev), ev.msgId);
        }
    } else if constexpr (std::same_as<Topic, Evs::MessageSent>) {
        if (ev.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group)) {
            MsgLogger().info("{} <- {} ({})", FmtGroupTag(ev.groupName, ev.groupId), SummarizeSegments(ev), ev.msgId);
        } else {
            const auto tag =
                    ev.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Temp) ? "Temp" : "Private";
            const auto peer = FmtNamedId(ev.groupName, ev.peerUin > 0 ? ev.peerUin : ev.senderUin);
            MsgLogger().info("[{}: {}] <- {} ({})", tag, peer, SummarizeSegments(ev), ev.msgId);
        }
    } else if constexpr (std::same_as<Topic, Evs::MessageRecalled>) {
        const auto idLabel = !ev.msgId.empty() ? ev.msgId : ("#" + std::to_string(ev.msgSeq));
        if (ev.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group) || ev.groupId > 0) {
            if (ev.operatorUin > 0 && ev.operatorUin != ev.senderUin) {
                NoticeLogger().info("[Group: {}] Recall: {} (by {}, id={})",
                                    ev.groupId,
                                    ev.senderUin,
                                    ev.operatorUin,
                                    idLabel);
            } else {
                NoticeLogger().info("[Group: {}] Recall: {} (id={})", ev.groupId, ev.senderUin, idLabel);
            }
        } else {
            NoticeLogger().info("[Private: {}] Recall (id={})", ev.senderUin, idLabel);
        }
    } else if constexpr (std::same_as<Topic, Evs::GroupMemberIncrease>) {
        if (ev.operatorUin > 0) {
            NoticeLogger().info("[Group: {}] +{} ({}, by {})", ev.groupId, ev.userUin, ev.subType, ev.operatorUin);
        } else {
            NoticeLogger().info("[Group: {}] +{} ({})", ev.groupId, ev.userUin, ev.subType);
        }
    } else if constexpr (std::same_as<Topic, Evs::GroupMemberDecrease>) {
        if (ev.operatorUin > 0 && ev.operatorUin != ev.userUin) {
            NoticeLogger().info("[Group: {}] -{} ({}, by {})", ev.groupId, ev.userUin, ev.subType, ev.operatorUin);
        } else {
            NoticeLogger().info("[Group: {}] -{} ({})", ev.groupId, ev.userUin, ev.subType);
        }
    } else if constexpr (std::same_as<Topic, Evs::GroupAdminChange>) {
        NoticeLogger().info("[Group: {}] Admin: {}{}", ev.groupId, ev.enabled ? '+' : '-', ev.userUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupMute>) {
        if (ev.durationSeconds > 0) {
            NoticeLogger().info(
                    "[Group: {}] Mute: {} {}s (by {})", ev.groupId, ev.userUin, ev.durationSeconds, ev.operatorUin);
        } else {
            NoticeLogger().info("[Group: {}] Unmute: {} (by {})", ev.groupId, ev.userUin, ev.operatorUin);
        }
    } else if constexpr (std::same_as<Topic, Evs::GroupWholeMute>) {
        NoticeLogger().info("[Group: {}] WholeMute: {} (by {})", ev.groupId, ev.enabled ? "on" : "off", ev.operatorUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupNameChange>) {
        NoticeLogger().info(
                "[Group: {}] Rename -> \"{}\" (by {})", ev.groupId, SanitizeEventText(ev.newName, 64), ev.operatorUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupCardChange>) {
        NoticeLogger().info(R"([Group: {}] Card: {} "{}" -> "{}")",
                            ev.groupId,
                            ev.userUin,
                            SanitizeEventText(ev.oldCard, 48),
                            SanitizeEventText(ev.newCard, 48));
    } else if constexpr (std::same_as<Topic, Evs::GroupTitleChange>) {
        NoticeLogger().info("[Group: {}] Title: {} -> \"{}\"", ev.groupId, ev.userUin, SanitizeEventText(ev.title, 48));
    } else if constexpr (std::same_as<Topic, Evs::GroupEssenceChange>) {
        NoticeLogger().info(
                "[Group: {}] Essence: {}#{} (by {})", ev.groupId, ev.added ? '+' : '-', ev.msgSeq, ev.operatorUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupReaction>) {
        NoticeLogger().info("[Group: {}] Reaction: {} {}[{}] (id={})",
                            ev.groupId,
                            ev.operatorUin,
                            ev.added ? '+' : '-',
                            ev.emojiId,
                            ev.msgId);
    } else if constexpr (std::same_as<Topic, Evs::GroupPoke>) {
        NoticeLogger().info("[Group: {}] Poke: {} -> {}", ev.groupId, ev.senderUin, ev.targetUin);
    } else if constexpr (std::same_as<Topic, Evs::FriendPoke>) {
        NoticeLogger().info("[Private: {}] Poke -> {}", ev.senderUin, ev.targetUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupFileUpload>) {
        NoticeLogger().info("[Group: {}] File: {} -> {} ({}B)",
                            ev.groupId,
                            ev.userUin,
                            SanitizeEventText(ev.fileName, 96),
                            ev.fileSize);
    } else if constexpr (std::same_as<Topic, Evs::FriendFileUpload>) {
        NoticeLogger().info(
                "[Private: {}] File -> {} ({}B)", ev.userUin, SanitizeEventText(ev.fileName, 96), ev.fileSize);
    } else if constexpr (std::same_as<Topic, Evs::GroupLuckyKing>) {
        NoticeLogger().info("[Group: {}] LuckyKing: {} (from {})", ev.groupId, ev.targetUin, ev.senderUin);
    } else if constexpr (std::same_as<Topic, Evs::GroupDisband>) {
        NoticeLogger().info("[Group: {}] Disband (by {})", ev.groupId, ev.operatorUin);
    } else if constexpr (std::same_as<Topic, Evs::FriendAdd>) {
        NoticeLogger().info("[Friend] +{}", FmtNamedId(ev.nickname, ev.userUin));
    } else if constexpr (std::same_as<Topic, Evs::FriendDelete>) {
        NoticeLogger().info("[Friend] -{}", ev.userUin);
    } else if constexpr (std::same_as<Topic, Evs::ProfileLike>) {
        NoticeLogger().info("[ProfileLike] {} x{}", FmtNamedId(ev.operatorNick, ev.operatorUin), ev.count);
    } else if constexpr (std::same_as<Topic, Evs::FriendRequest>) {
        RequestLogger().info("[Friend] {}: \"{}\" (flag={})",
                             FmtNamedId(ev.initiatorName, ev.initiatorUin),
                             SanitizeEventText(ev.comment, 96),
                             ev.flag);
    } else if constexpr (std::same_as<Topic, Evs::GroupRequest>) {
        RequestLogger().info("{} {} ({}): \"{}\" (flag={})",
                             FmtGroupTag(ev.groupName, ev.groupId),
                             FmtNamedId(ev.initiatorName, ev.initiatorUin),
                             ev.subType,
                             SanitizeEventText(ev.comment, 96),
                             ev.flag);
    }
}

template <CloverNT::Event::Detail::IsEventTopic Topic>
auto EmitNtEvent(const typename Topic::Payload& ev) -> Expected<bool> {
    LogRoutedEvent<Topic>(ev);
    return NtEventRouterAccess::publish<Topic>(ev);
}

void OnMsgArrayReceived(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnOnlineOrOfflineFileMsgCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnAddSendMsgReceived(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnMsgRecallCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnInputStatusPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnKickedOffLineCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnDoubtBuddyReqChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnBuddyDeletedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnGroupNotifiesUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnMemberInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnShutUpMemberListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnSearchMemberChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnMsgInfoListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnRichMediaUploadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnRichMediaDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnEmojiDownloadCompleteCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnSearchGroupFileInfoUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnGroupListUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnGroupDetailInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnGetGroupBulletinListResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnRecentContactListChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnGuildSelfTinyIdCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnSelfStatusChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnStatusUpdateCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnSearchResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnSearchGroupResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnSearchLocalInfoResultCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnCreateNewCollectionItemSuccessCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnNumSettingChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnProfileSimpleChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnVipDataFlagChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnVasMaterialChangedByPushCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnSkinThemeInfoChangeCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnVasGroupUserQuotasChangedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
void OnGuildUserAvatarPendantsUpdatedCallback(const v8::FunctionCallbackInfo<v8::Value>& info);

} // namespace CloverNT::Core::Nt::RouterDetail
