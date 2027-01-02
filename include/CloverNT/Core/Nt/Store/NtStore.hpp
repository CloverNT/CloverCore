#pragma once

#include <CloverNT/Nt/Types.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt {

struct CachedMessageMeta {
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
    std::string  senderUid;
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
    NtStore();
    ~NtStore() noexcept;

    NtStore(const NtStore&)            = delete;
    NtStore& operator=(const NtStore&) = delete;

    static auto instance() noexcept -> NtStore&;

    void reset() noexcept;

    void               setSelfAccount(std::int64_t uin, std::string uid, std::string nickname, bool online);
    void               setOnline(bool online) noexcept;
    void               setSelfStatus(std::int32_t status) noexcept;
    [[nodiscard]] auto getSelfAccount() const -> CloverNT::Nt::AccountInfo;
    [[nodiscard]] bool isOnline() const noexcept;
    [[nodiscard]] auto selfStatus() const noexcept -> std::int32_t;

    [[nodiscard]] auto getCachedSkey(std::int64_t uin) const -> std::string;
    void setCachedSkey(std::int64_t uin, std::string skey, std::chrono::seconds ttl = std::chrono::minutes(10));
    void clearCachedSkey() noexcept;

    void               setSmsLoginChallenge(SmsLoginChallenge challenge);
    [[nodiscard]] auto getSmsLoginChallenge() const -> std::optional<SmsLoginChallenge>;

    void               recordUidUin(std::string_view uid, std::int64_t uin);
    [[nodiscard]] auto getUin(std::string_view uid) const -> std::int64_t;
    [[nodiscard]] auto getUid(std::int64_t uin) const -> std::string;

    void cacheMessage(CachedMessageMeta meta);

    [[nodiscard]] auto lookupMessageByMsgId(std::int32_t     chatType,
                                            std::string_view peerUid,
                                            std::string_view msgId) const -> std::optional<CachedMessageMeta>;
    [[nodiscard]] auto lookupMessageBySeq(std::int32_t chatType, std::string_view peerUid, std::int64_t msgSeq) const
            -> std::optional<CachedMessageMeta>;

    void               recordForwardResId(std::string_view resId, StoredForwardRef ref);
    [[nodiscard]] auto lookupForwardResId(std::string_view resId) const -> std::optional<StoredForwardRef>;

    void recordMediaElement(StoredMediaElement elem);
    void updateMediaElementPath(std::string_view msgId, std::string_view elementId, std::string_view localPath);
    [[nodiscard]] auto lookupMediaElement(std::string_view token, std::int32_t preferredElementType = 0) const
            -> std::optional<StoredMediaElement>;
    [[nodiscard]] auto lookupMediaElementsByMsgId(std::string_view msgId) const -> std::vector<StoredMediaElement>;

    void               setLastQrCode(CloverNT::Nt::QrCodeInfo info);
    [[nodiscard]] auto getLastQrCode() const -> std::optional<CloverNT::Nt::QrCodeInfo>;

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

    void               upsertGroup(CloverNT::Nt::GroupInfo group, bool hasExplicitRole = true);
    void               removeGroup(std::int64_t groupId);
    void               clearGroups();
    void               setGroupIsConf(std::int64_t groupId, bool isConf);
    [[nodiscard]] bool isGroupConf(std::int64_t groupId) const;
    [[nodiscard]] auto getGroup(std::int64_t groupId) const -> std::optional<CloverNT::Nt::GroupInfo>;
    [[nodiscard]] auto listGroups() const -> std::vector<CloverNT::Nt::GroupInfo>;

    void               recordGroupFileModelId(std::int64_t groupId, std::string_view fileId, std::string_view modelId);
    [[nodiscard]] auto getGroupFileModelId(std::int64_t groupId, std::string_view fileId) const -> std::string;

    [[nodiscard]] auto upsertGroupMemberSnapshot(std::int64_t groupId, CloverNT::Nt::GroupMemberInfo member)
            -> std::optional<CloverNT::Nt::GroupMemberInfo>;
    void               removeGroupMemberSnapshot(std::int64_t groupId, std::string_view uid);
    void               updateGroupMemberRole(std::int64_t groupId, std::string_view uid, std::string_view role);
    [[nodiscard]] auto getGroupMemberSnapshot(std::int64_t groupId, std::string_view uid) const
            -> std::optional<CloverNT::Nt::GroupMemberInfo>;
    [[nodiscard]] auto getGroupMemberSnapshotByUin(std::int64_t groupId, std::int64_t uin) const
            -> std::optional<CloverNT::Nt::GroupMemberInfo>;
    [[nodiscard]] auto getFreshGroupMemberRole(std::int64_t              groupId,
                                               std::string_view          uid,
                                               std::int64_t              uin,
                                               std::chrono::milliseconds maxAge) const -> std::optional<std::string>;
    [[nodiscard]] auto syncGroupShutUpMembers(std::int64_t                                      groupId,
                                              const std::vector<CloverNT::Nt::GroupMemberInfo>& currentMuted)
            -> std::vector<CloverNT::Nt::GroupMemberInfo>;

    void seedMessageEmojiLikes(std::string_view                                                        msgId,
                               const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>>& initialLikes);
    [[nodiscard]] auto
    updateMessageEmojiLikes(std::string_view                                                        msgId,
                            const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>>& currentLikes)
            -> std::vector<EmojiLikeDiff>;

    void setGroupAnnouncements(std::int64_t groupId, std::vector<CloverNT::Nt::GroupAnnouncementInfo> announcements);
    [[nodiscard]] auto getGroupAnnouncements(std::int64_t groupId) const
            -> std::optional<std::vector<CloverNT::Nt::GroupAnnouncementInfo>>;

    void               upsertFriendRequest(CloverNT::Nt::FriendRequestInfo req, bool isPendingIncoming = true);
    void               replaceFriendRequests(std::vector<CloverNT::Nt::FriendRequestInfo> allReqs,
                                             std::unordered_set<std::string>              pendingFlags);
    [[nodiscard]] bool patchFriendRequestUin(std::string_view flag, std::int64_t initiatorUin);
    void               removeFriendRequest(std::string_view flag);
    [[nodiscard]] auto getFriendRequest(std::string_view flag) const -> std::optional<CloverNT::Nt::FriendRequestInfo>;
    [[nodiscard]] auto listFriendRequests() const -> std::vector<CloverNT::Nt::FriendRequestInfo>;
    [[nodiscard]] auto listPendingFriendRequests() const -> std::vector<CloverNT::Nt::FriendRequestInfo>;

    void               upsertDoubtFriendRequest(CloverNT::Nt::FriendRequestInfo req, std::string_view groupCode = {});
    void               replaceDoubtFriendRequests(std::vector<CloverNT::Nt::FriendRequestInfo> reqs,
                                                  std::unordered_map<std::string, std::string> uidToGroupCode);
    void               removeDoubtFriendRequest(std::string_view flagOrUid);
    [[nodiscard]] auto getDoubtFriendGroupCode(std::string_view uid) const -> std::string;
    [[nodiscard]] auto listDoubtFriendRequests() const -> std::vector<CloverNT::Nt::FriendRequestInfo>;

    void               upsertGroupRequest(CloverNT::Nt::GroupRequestInfo req);
    [[nodiscard]] bool patchGroupRequestUins(std::string_view flag,
                                             std::int64_t     initiatorUin,
                                             std::int64_t     invitorUin,
                                             std::int64_t     actorUin);
    void               removeGroupRequest(std::string_view flag);
    [[nodiscard]] auto getGroupRequest(std::string_view flag) const -> std::optional<CloverNT::Nt::GroupRequestInfo>;
    [[nodiscard]] auto listGroupRequests() const -> std::vector<CloverNT::Nt::GroupRequestInfo>;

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
    static constexpr std::size_t kMaxMessageCache        = 512;
    static constexpr std::size_t kMaxForwardResIdCache   = 512;
    static constexpr std::size_t kMaxMediaIndex          = 1024;
    static constexpr std::size_t kMaxIdentityCache       = 4096;
    static constexpr std::size_t kMaxGroupMemberCaches   = 8;
    static constexpr std::size_t kMaxAnnouncementCaches  = 32;
    static constexpr std::size_t kMaxPinnedContactCaches = 256;
    static constexpr std::size_t kMaxFriendRequests      = 128;
    static constexpr std::size_t kMaxDoubtFriendRequests = 128;
    static constexpr std::size_t kMaxGroupRequests       = 128;

    void evictOldestMessageLocked();
    void recordIdentityLocked(const std::string& uid, std::int64_t uin);
    void touchGroupMembersLruLocked(std::int64_t groupId);
    void touchAnnouncementsLruLocked(std::int64_t groupId);

    mutable std::mutex                                                  mAccountMutex;
    CloverNT::Nt::AccountInfo                                           mSelf{};
    std::atomic<bool>                                                   mOnline{false};
    std::atomic<std::int32_t>                                           mSelfStatus{0};
    std::optional<CloverNT::Nt::QrCodeInfo>                             mLastQrCode;
    std::optional<SmsLoginChallenge>                                    mSmsChallenge;
    std::string                                                         mGuildSelfTinyId;
    std::int64_t                                                        mCachedSkeyUin{0};
    std::string                                                         mCachedSkey;
    std::chrono::steady_clock::time_point                               mCachedSkeyExpiresAt;
    std::list<std::int64_t>                                             mIdentityLru;
    std::unordered_map<std::int64_t, std::list<std::int64_t>::iterator> mIdentityLruPos;
    std::unordered_map<std::string, std::int64_t>                       mUidToUin;
    std::unordered_map<std::int64_t, std::string>                       mUinToUid;

    mutable std::mutex                                                mMessageMutex;
    std::list<std::string>                                            mMessageLru;
    std::unordered_map<std::string, std::list<std::string>::iterator> mMessageLruPos;
    std::unordered_map<std::string, CachedMessageMeta>                mByCompositeKey;
    std::unordered_map<std::string, std::string>                      mBySeqKey;
    std::deque<std::string>                                           mForwardResIdOrder;
    std::unordered_map<std::string, StoredForwardRef>                 mByForwardResId;

    mutable std::mutex                                        mMediaMutex;
    std::deque<std::string>                                   mMediaOrder;
    std::unordered_map<std::string, StoredMediaElement>       mMediaByPrimaryKey;
    std::unordered_map<std::string, std::string>              mMediaByUuid;
    std::unordered_map<std::string, std::string>              mMediaByMd5Lower;
    std::unordered_map<std::string, std::string>              mMediaByFileName;
    std::unordered_map<std::string, std::vector<std::string>> mMediaKeysByMsgId;
    std::deque<std::string>                                   mGroupFileModelIdOrder;
    std::unordered_map<std::string, std::string>              mGroupFileModelIds;

    struct StoredGroupMember {
        CloverNT::Nt::GroupMemberInfo         info;
        std::chrono::steady_clock::time_point updatedAt;
    };

    mutable std::mutex                                                                   mDomainMutex;
    std::unordered_map<std::int64_t, CloverNT::Nt::GroupInfo>                            mGroups;
    std::unordered_map<std::int64_t, bool>                                               mGroupIsConf;
    std::list<std::int64_t>                                                              mGroupMembersLru;
    std::unordered_map<std::int64_t, std::list<std::int64_t>::iterator>                  mGroupMembersLruPos;
    std::unordered_map<std::int64_t, std::unordered_map<std::string, StoredGroupMember>> mGroupMembers;
    std::unordered_map<std::int64_t, std::unordered_set<std::string>>                    mGroupMutedUids;
    std::list<std::int64_t>                                                              mAnnouncementsLru;
    std::unordered_map<std::int64_t, std::list<std::int64_t>::iterator>                  mAnnouncementsLruPos;
    std::unordered_map<std::int64_t, std::vector<CloverNT::Nt::GroupAnnouncementInfo>>   mGroupAnnouncements;
    std::deque<std::string>                                                              mEmojiLikesOrder;
    std::unordered_map<std::string, std::unordered_map<std::string, std::pair<std::int32_t, std::int64_t>>>
                                                                     mEmojiLikesByMsgId;
    std::deque<std::string>                                          mFriendRequestOrder;
    std::unordered_map<std::string, CloverNT::Nt::FriendRequestInfo> mFriendRequests;
    std::unordered_set<std::string>                                  mPendingFriendFlags;
    std::deque<std::string>                                          mDoubtFriendRequestOrder;
    std::unordered_map<std::string, CloverNT::Nt::FriendRequestInfo> mDoubtFriendRequests;
    std::unordered_map<std::string, std::string>                     mDoubtGroupCodes;
    std::deque<std::string>                                          mGroupRequestOrder;
    std::unordered_map<std::string, CloverNT::Nt::GroupRequestInfo>  mGroupRequests;
    std::deque<std::string>                                          mPinnedContactsOrder;
    std::unordered_map<std::string, bool>                            mPinnedContacts;

    std::atomic<std::int64_t>             mMessagesReceived{0};
    std::atomic<std::int64_t>             mMessagesSent{0};
    std::atomic<std::int64_t>             mLastMessageTime{0};
    std::chrono::steady_clock::time_point mStartTime;
};

} // namespace CloverNT::Core::Nt
