#pragma once
#include <CloverNT/API/Nt/Types.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace CloverNT::Core::NtEngine {

struct StoredMessageRef {
    std::int32_t messageId{};
    std::int32_t chatType{};
    std::string  peerUid;
    std::int64_t groupId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t msgRandom{};
    std::int64_t senderUin{};
    std::string  senderUid;
    std::int64_t timestamp{};
};

struct StoredMediaElement {
    std::int32_t chatType{};
    std::string  peerUid;
    std::string  msgId;
    std::string  elementId;
    std::int32_t elementType{};    // 2=pic, 3=file, 4=ptt, 5=video, 11=marketFace
    std::int32_t subElementType{}; // picSubType / fileBizId / emojiPackageId
    std::string  fileUuid;
    std::string  fileModelId{"0"};
    std::string  fileName;
    std::string  sourcePath;
    std::string  originUrl;
    std::string  md5;
    std::string  extraKey; // marketFace key or file sha1
    std::int64_t fileSize{};
    std::int32_t width{};
    std::int32_t height{};
    std::int32_t duration{};
};

struct EmojiLikeDiff {
    std::string  emojiId;
    std::int32_t emojiType{1};
    std::int64_t count{};
    bool         added{true};
};

struct StoredForwardRef {
    std::int32_t chatType{};
    std::string  peerUid;
    std::string  rootMsgId;
    std::string  parentMsgId;
    std::int32_t messageId{};
};

struct SmsLoginChallenge {
    std::string               account;
    std::int32_t              accountType{1};
    std::string               countryCode{"86"};
    std::vector<std::uint8_t> loginContext;
    std::vector<std::uint8_t> longCookie;
};

class NtStore {
public:
    static auto instance() noexcept -> NtStore&;

    void reset() noexcept;

    void               setSelfAccount(std::int64_t uin, std::string uid, std::string nickname, bool online);
    void               setOnline(bool online) noexcept;
    void               setSelfStatus(std::int32_t status) noexcept;
    [[nodiscard]] auto getSelfAccount() const -> Nt::AccountInfo;
    [[nodiscard]] bool isOnline() const noexcept;
    [[nodiscard]] auto selfStatus() const noexcept -> std::int32_t;

    void               setSmsLoginChallenge(SmsLoginChallenge challenge);
    [[nodiscard]] auto getSmsLoginChallenge() const -> std::optional<SmsLoginChallenge>;

    void               recordUidUin(std::string_view uid, std::int64_t uin);
    [[nodiscard]] auto getUin(std::string_view uid) const -> std::int64_t;
    [[nodiscard]] auto getUid(std::int64_t uin) const -> std::string;

    [[nodiscard]] auto internMessage(std::int32_t     chatType,
                                     std::string_view peerUid,
                                     std::int64_t     groupId,
                                     std::string_view msgId,
                                     std::int64_t     msgSeq    = 0,
                                     std::int64_t     msgRandom = 0,
                                     std::int64_t     senderUin = 0,
                                     std::string_view senderUid = {},
                                     std::int64_t     timestamp = 0) -> std::int32_t;

    [[nodiscard]] auto lookupMessageById(std::int32_t messageId) const -> std::optional<StoredMessageRef>;
    [[nodiscard]] auto lookupMessageByRawMsgId(std::string_view msgId) const -> std::optional<StoredMessageRef>;
    [[nodiscard]] auto lookupMessageByMsgId(std::int32_t     chatType,
                                            std::string_view peerUid,
                                            std::string_view msgId) const -> std::optional<StoredMessageRef>;
    [[nodiscard]] auto lookupMessageBySeq(std::int32_t chatType, std::string_view peerUid, std::int64_t msgSeq) const
            -> std::optional<StoredMessageRef>;

    void               recordForwardResId(std::string_view resId, std::int32_t messageId);
    void               recordForwardResId(std::string_view resId, StoredForwardRef ref);
    [[nodiscard]] auto lookupForwardResId(std::string_view resId) const -> std::optional<StoredForwardRef>;
    [[nodiscard]] auto lookupMessageByForwardResId(std::string_view resId) const -> std::optional<StoredMessageRef>;

    void recordMediaElement(StoredMediaElement elem);
    void updateMediaElementPath(std::string_view msgId, std::string_view elementId, std::string_view localPath);
    [[nodiscard]] auto lookupMediaElement(std::string_view token, std::int32_t preferredElementType = 0) const
            -> std::optional<StoredMediaElement>;
    [[nodiscard]] auto lookupMediaElementsByMsgId(std::string_view msgId) const -> std::vector<StoredMediaElement>;

    void               setLastQrCode(Nt::QrCodeInfo info);
    [[nodiscard]] auto getLastQrCode() const -> std::optional<Nt::QrCodeInfo>;

    void               setGuildSelfTinyId(std::string tinyId);
    [[nodiscard]] auto getGuildSelfTinyId() const -> std::string;

    void recordLastMessageTime(std::int64_t ts) noexcept {
        if (ts > 0) {
            std::int64_t prev = mLastMessageTime.load(std::memory_order_relaxed);
            while (ts > prev && !mLastMessageTime.compare_exchange_weak(
                                        prev, ts, std::memory_order_relaxed, std::memory_order_relaxed)) {}
        }
    }
    [[nodiscard]] auto lastMessageTime() const noexcept -> std::int64_t {
        return mLastMessageTime.load(std::memory_order_relaxed);
    }

    void               upsertGroup(Nt::GroupInfo group, bool hasExplicitRole = true);
    void               removeGroup(std::int64_t groupId);
    void               clearGroups();
    void               setGroupIsConf(std::int64_t groupId, bool isConf);
    [[nodiscard]] bool isGroupConf(std::int64_t groupId) const;
    [[nodiscard]] auto getGroup(std::int64_t groupId) const -> std::optional<Nt::GroupInfo>;
    [[nodiscard]] auto listGroups() const -> std::vector<Nt::GroupInfo>;

    void               recordGroupFileModelId(std::int64_t groupId, std::string_view fileId, std::string_view modelId);
    [[nodiscard]] auto getGroupFileModelId(std::int64_t groupId, std::string_view fileId) const -> std::string;

    [[nodiscard]] auto upsertGroupMemberSnapshot(std::int64_t groupId, Nt::GroupMemberInfo member)
            -> std::optional<Nt::GroupMemberInfo>;
    [[nodiscard]] auto getGroupMemberSnapshot(std::int64_t groupId, std::string_view uid) const
            -> std::optional<Nt::GroupMemberInfo>;
    [[nodiscard]] auto syncGroupShutUpMembers(std::int64_t                            groupId,
                                              const std::vector<Nt::GroupMemberInfo>& currentMuted)
            -> std::vector<Nt::GroupMemberInfo>;

    void seedMessageEmojiLikes(std::string_view                                                        msgId,
                               const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>>& initialLikes);
    [[nodiscard]] auto
    updateMessageEmojiLikes(std::string_view                                                        msgId,
                            const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>>& currentLikes)
            -> std::vector<EmojiLikeDiff>;

    void setGroupAnnouncements(std::int64_t groupId, std::vector<Nt::GroupAnnouncementInfo> announcements);
    [[nodiscard]] auto getGroupAnnouncements(std::int64_t groupId) const
            -> std::optional<std::vector<Nt::GroupAnnouncementInfo>>;

    void               upsertFriendRequest(Nt::FriendRequestInfo req, bool isPendingIncoming = true);
    void               replaceFriendRequests(std::vector<Nt::FriendRequestInfo> allReqs,
                                             std::unordered_set<std::string>    pendingFlags);
    void               removeFriendRequest(std::string_view flag);
    [[nodiscard]] auto getFriendRequest(std::string_view flag) const -> std::optional<Nt::FriendRequestInfo>;
    [[nodiscard]] auto listFriendRequests() const -> std::vector<Nt::FriendRequestInfo>;
    [[nodiscard]] auto listPendingFriendRequests() const -> std::vector<Nt::FriendRequestInfo>;

    void               upsertDoubtFriendRequest(Nt::FriendRequestInfo req, std::string_view groupCode = {});
    void               replaceDoubtFriendRequests(std::vector<Nt::FriendRequestInfo>           reqs,
                                                  std::unordered_map<std::string, std::string> uidToGroupCode);
    void               removeDoubtFriendRequest(std::string_view flagOrUid);
    [[nodiscard]] auto getDoubtFriendGroupCode(std::string_view uid) const -> std::string;
    [[nodiscard]] auto listDoubtFriendRequests() const -> std::vector<Nt::FriendRequestInfo>;

    void               upsertGroupRequest(Nt::GroupRequestInfo req);
    [[nodiscard]] auto getGroupRequest(std::string_view flag) const -> std::optional<Nt::GroupRequestInfo>;
    [[nodiscard]] auto listGroupRequests() const -> std::vector<Nt::GroupRequestInfo>;

    void               setRecentPinnedState(std::int32_t chatType, std::string_view peerUid, bool pinned);
    [[nodiscard]] auto getRecentPinnedState(std::int32_t chatType, std::string_view peerUid) const
            -> std::optional<bool>;

    void incrementReceived() noexcept {
        mMessagesReceived.fetch_add(1, std::memory_order_relaxed);
    }
    void incrementSent() noexcept {
        mMessagesSent.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] auto messagesReceived() const noexcept -> std::int64_t {
        return mMessagesReceived.load(std::memory_order_relaxed);
    }
    [[nodiscard]] auto messagesSent() const noexcept -> std::int64_t {
        return mMessagesSent.load(std::memory_order_relaxed);
    }
    [[nodiscard]] auto uptimeMs() const noexcept -> std::int64_t;

private:
    NtStore();

    void ensurePersistedLoadedLocked() const;
    void appendPersistedRecordLocked(const StoredMessageRef& ref);

    static constexpr std::size_t kMaxMessageIndex = 65536;
    static constexpr std::size_t kMaxMediaIndex   = 16384;

    mutable std::mutex                            mMutex;
    Nt::AccountInfo                               mSelf{};
    std::atomic<bool>                             mOnline{false};
    std::atomic<std::int32_t>                     mSelfStatus{0};
    std::optional<Nt::QrCodeInfo>                 mLastQrCode;
    std::optional<SmsLoginChallenge>              mSmsChallenge;
    std::string                                   mGuildSelfTinyId;
    std::unordered_map<std::string, std::int64_t> mUidToUin;
    std::unordered_map<std::int64_t, std::string> mUinToUid;

    mutable bool                                               mPersistedLoaded{false};
    mutable std::size_t                                        mPersistedLineCount{0};
    mutable std::deque<std::int32_t>                           mMessageOrder;
    mutable std::unordered_map<std::int32_t, StoredMessageRef> mByShortId;
    mutable std::unordered_map<std::string, std::int32_t>      mByRawMsgId;
    mutable std::unordered_map<std::string, std::int32_t>      mByCompositeKey;
    mutable std::unordered_map<std::string, std::int32_t>      mBySeqKey;
    mutable std::deque<std::string>                            mForwardResIdOrder;
    mutable std::unordered_map<std::string, StoredForwardRef>  mByForwardResId;

    std::deque<std::string>                                   mMediaOrder;
    std::unordered_map<std::string, StoredMediaElement>       mMediaByPrimaryKey; // msgId:elementId
    std::unordered_map<std::string, std::string>              mMediaByUuid;
    std::unordered_map<std::string, std::string>              mMediaByMd5Lower;
    std::unordered_map<std::string, std::string>              mMediaByFileName;
    std::unordered_map<std::string, std::vector<std::string>> mMediaKeysByMsgId;

    std::unordered_map<std::int64_t, Nt::GroupInfo>                                        mGroups;
    std::unordered_map<std::int64_t, bool>                                                 mGroupIsConf;
    std::unordered_map<std::string, std::string>                                           mGroupFileModelIds;
    std::unordered_map<std::int64_t, std::unordered_map<std::string, Nt::GroupMemberInfo>> mGroupMembers;
    std::unordered_map<std::int64_t, std::unordered_set<std::string>>                      mGroupMutedUids;
    std::unordered_map<std::int64_t, std::vector<Nt::GroupAnnouncementInfo>>               mGroupAnnouncements;
    std::deque<std::string>                                                                mEmojiLikesOrder;
    std::unordered_map<std::string, std::unordered_map<std::string, std::pair<std::int32_t, std::int64_t>>>
            mEmojiLikesByMsgId;

    std::unordered_map<std::string, Nt::FriendRequestInfo> mFriendRequests;
    std::unordered_set<std::string>                        mPendingFriendFlags;
    std::unordered_map<std::string, Nt::FriendRequestInfo> mDoubtFriendRequests;
    std::unordered_map<std::string, std::string>           mDoubtGroupCodes;
    std::unordered_map<std::string, Nt::GroupRequestInfo>  mGroupRequests;
    std::unordered_map<std::string, bool>                  mPinnedContacts;

    std::atomic<std::int64_t>             mMessagesReceived{0};
    std::atomic<std::int64_t>             mMessagesSent{0};
    std::atomic<std::int64_t>             mLastMessageTime{0};
    std::chrono::steady_clock::time_point mStartTime;
};

} // namespace CloverNT::Core::NtEngine
