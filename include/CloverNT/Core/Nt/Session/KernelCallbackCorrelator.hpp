#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/Nt/Segments.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt {

struct UploadedRichMediaResult {
    std::int32_t              errCode{};
    std::string               errMsg;
    std::string               fileId;
    std::string               filePath;
    std::int64_t              totalSize{};
    std::vector<std::uint8_t> clientMsg;
};

struct GroupFileBatchResult {
    CloverNT::Nt::GroupFileListResult            items;
    bool                                         isEnd{true};
    std::int32_t                                 nextIndex{0};
    std::unordered_map<std::string, std::string> fileModelIds;
};

class DeadlineTimer {
public:
    using Clock = std::chrono::steady_clock;

    DeadlineTimer();
    ~DeadlineTimer() noexcept;

    DeadlineTimer(const DeadlineTimer&)            = delete;
    DeadlineTimer& operator=(const DeadlineTimer&) = delete;

    [[nodiscard]] auto schedule(std::uint32_t timeoutMs, std::function<void()> onTimeout) -> std::uint64_t;
    void               cancel(std::uint64_t timerId) noexcept;
    void               cancelAll() noexcept;
    void               shutdown() noexcept;

private:
    struct Entry {
        Clock::time_point deadline;
        std::uint64_t     id{};

        bool operator>(const Entry& rhs) const noexcept {
            return deadline > rhs.deadline;
        }
    };

    void runLoop();

    std::mutex                                                     mMutex;
    std::condition_variable                                        mCv;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<>> mHeap;
    std::unordered_map<std::uint64_t, std::function<void()>>       mCallbacks;
    std::uint64_t                                                  mNextId{1};
    bool                                                           mStopping{false};
    std::thread                                                    mThread;
};

template <class Key, class Value>
class WaiterTable {
public:
    explicit WaiterTable(DeadlineTimer& timer, std::string timeoutMessage)
        : mTimer(timer), mTimeoutMessage(std::move(timeoutMessage)) {}

    [[nodiscard]] auto await(Key key, const std::uint32_t timeoutMs) -> Async::Future<Value> {
        Async::Promise<Value> promise;
        auto                  fut = promise.future();
        const auto            id  = mNextId.fetch_add(1, std::memory_order_relaxed);
        const auto            tid = mTimer.schedule(timeoutMs, [this, key, id] { expireOne(key, id); });
        {
            std::lock_guard lock(mMutex);
            mBuckets[key].push_back(Entry{.id = id, .timerId = tid, .promise = std::move(promise)});
        }
        return fut;
    }

    template <class V = Value>
        requires(!std::is_void_v<V> && std::copy_constructible<V>)
    void fulfillAll(const Key& key, const V& value) {
        std::vector<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mBuckets.find(key); it != mBuckets.end()) {
                matched = std::move(it->second);
                mBuckets.erase(it);
            }
        }
        for (auto& e: matched) {
            mTimer.cancel(e.timerId);
            e.promise.resolve(value);
        }
    }

    void fulfillAllVoid(const Key& key)
        requires std::is_void_v<Value>
    {
        std::vector<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mBuckets.find(key); it != mBuckets.end()) {
                matched = std::move(it->second);
                mBuckets.erase(it);
            }
        }
        for (auto& e: matched) {
            mTimer.cancel(e.timerId);
            e.promise.resolve();
        }
    }

    template <class V = Value>
        requires(!std::is_void_v<V>)
    bool fulfillFirst(const Key& key, V value) {
        std::optional<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mBuckets.find(key); it != mBuckets.end() && !it->second.empty()) {
                matched.emplace(std::move(it->second.front()));
                it->second.erase(it->second.begin());
                if (it->second.empty()) {
                    mBuckets.erase(it);
                }
            }
        }
        if (!matched) {
            return false;
        }
        mTimer.cancel(matched->timerId);
        matched->promise.resolve(std::move(value));
        return true;
    }

    template <class V = Value>
        requires(!std::is_void_v<V> && std::copy_constructible<V>)
    bool fulfillSingleAnyKey(const Key& fallbackTriggerKey, const V& value) {
        std::vector<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mBuckets.find(fallbackTriggerKey); it != mBuckets.end()) {
                matched = std::move(it->second);
                mBuckets.erase(it);
            } else if (mBuckets.size() == 1) {
                const auto only = mBuckets.begin();
                matched         = std::move(only->second);
                mBuckets.erase(only);
            }
        }
        for (auto& e: matched) {
            mTimer.cancel(e.timerId);
            e.promise.resolve(value);
        }
        return !matched.empty();
    }

    template <class V = Value>
        requires(!std::is_void_v<V> && std::copy_constructible<V>)
    void fulfillKeys(std::span<const Key> keys, const V& value) {
        std::vector<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            for (const auto& k: keys) {
                if (const auto it = mBuckets.find(k); it != mBuckets.end()) {
                    for (auto& e: it->second) {
                        matched.push_back(std::move(e));
                    }
                    mBuckets.erase(it);
                }
            }
        }
        for (auto& e: matched) {
            mTimer.cancel(e.timerId);
            e.promise.resolve(value);
        }
    }

    void cancelKey(const Key& key, const Error& err) {
        std::vector<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mBuckets.find(key); it != mBuckets.end()) {
                matched = std::move(it->second);
                mBuckets.erase(it);
            }
        }
        for (auto& e: matched) {
            mTimer.cancel(e.timerId);
            e.promise.reject(err);
        }
    }

    void cancelFirst(const Key& key, const Error& err) {
        std::optional<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mBuckets.find(key); it != mBuckets.end() && !it->second.empty()) {
                matched.emplace(std::move(it->second.front()));
                it->second.erase(it->second.begin());
                if (it->second.empty()) {
                    mBuckets.erase(it);
                }
            }
        }
        if (matched) {
            mTimer.cancel(matched->timerId);
            matched->promise.reject(err);
        }
    }

    void cancelKeys(std::span<const Key> keys, const Error& err) {
        std::vector<Entry> matched;
        {
            std::lock_guard lock(mMutex);
            for (const auto& k: keys) {
                if (const auto it = mBuckets.find(k); it != mBuckets.end()) {
                    for (auto& e: it->second) {
                        matched.push_back(std::move(e));
                    }
                    mBuckets.erase(it);
                }
            }
        }
        for (auto& e: matched) {
            mTimer.cancel(e.timerId);
            e.promise.reject(err);
        }
    }

    void cancelAll(const Error& err) {
        std::vector<Entry> all;
        {
            std::lock_guard lock(mMutex);
            for (auto& [_, bucket]: mBuckets) {
                for (auto& e: bucket) {
                    all.push_back(std::move(e));
                }
            }
            mBuckets.clear();
        }
        for (auto& e: all) {
            mTimer.cancel(e.timerId);
            e.promise.reject(err);
        }
    }

private:
    struct Entry {
        std::uint64_t         id{};
        std::uint64_t         timerId{};
        Async::Promise<Value> promise;
    };

    void expireOne(const Key& key, const std::uint64_t id) {
        std::optional<Entry> expired;
        {
            std::lock_guard lock(mMutex);
            if (const auto it = mBuckets.find(key); it != mBuckets.end()) {
                for (auto eIt = it->second.begin(); eIt != it->second.end(); ++eIt) {
                    if (eIt->id == id) {
                        expired.emplace(std::move(*eIt));
                        it->second.erase(eIt);
                        if (it->second.empty()) {
                            mBuckets.erase(it);
                        }
                        break;
                    }
                }
            }
        }
        if (expired) {
            expired->promise.reject(MakeError(ErrorCategory::General, CommonErrorCode::Timeout, mTimeoutMessage));
        }
    }

    DeadlineTimer&                              mTimer;
    std::string                                 mTimeoutMessage;
    std::mutex                                  mMutex;
    std::unordered_map<Key, std::vector<Entry>> mBuckets;
    std::atomic<std::uint64_t>                  mNextId{1};
};

class KernelCallbackCorrelator {
public:
    KernelCallbackCorrelator();
    ~KernelCallbackCorrelator() noexcept;

    KernelCallbackCorrelator(const KernelCallbackCorrelator&)            = delete;
    KernelCallbackCorrelator& operator=(const KernelCallbackCorrelator&) = delete;

    void reset(std::string_view reason = "QQNT session reset") noexcept;
    void shutdown() noexcept;

    [[nodiscard]] auto timer() noexcept -> DeadlineTimer& {
        return mTimer;
    }

    [[nodiscard]] auto awaitGroupFileList(std::int32_t reqId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<GroupFileBatchResult>;
    void cancelGroupFileList(std::int32_t reqId, const Error& err);
    void fulfillGroupFileUpdate(std::int32_t reqId, GroupFileBatchResult batch);
    void rejectGroupFileUpdate(std::int32_t reqId, std::int32_t retCode, std::string_view errMsg);

    [[nodiscard]] auto awaitGroupFileSearch(std::int32_t searchId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupFileInfo>>;
    void fulfillGroupFileSearch(std::int32_t searchId, std::vector<CloverNT::Nt::GroupFileInfo> files);

    [[nodiscard]] auto awaitGroupAnnouncements(std::int64_t groupId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupAnnouncementInfo>>;
    void cancelGroupAnnouncements(std::int64_t groupId, const Error& err);
    void fulfillGroupAnnouncements(std::int64_t groupId, std::vector<CloverNT::Nt::GroupAnnouncementInfo> list);

    [[nodiscard]] auto awaitRichMediaDownload(std::string msgId, std::string elementId, std::uint32_t timeoutMs = 30000)
            -> Async::Future<std::string>;
    void cancelRichMediaDownload(std::string_view msgId, std::string_view elementId, const Error& err);
    void fulfillRichMediaDownload(std::span<const std::string> keys, std::string filePath);
    void rejectRichMediaDownload(std::span<const std::string> keys, std::int64_t errCode, std::string_view errMsg);

    [[nodiscard]] auto awaitRichMediaUpload(const std::string& transferKey, std::uint32_t timeoutMs = 30000)
            -> Async::Future<UploadedRichMediaResult>;
    void cancelRichMediaUpload(std::string_view transferKey, const Error& err);
    void fulfillRichMediaUpload(std::span<const std::string> keys, UploadedRichMediaResult result);

    [[nodiscard]] auto awaitEmojiDownload(std::string emojiKey, std::uint32_t timeoutMs = 15000)
            -> Async::Future<std::string>;
    void cancelEmojiDownload(std::string_view emojiKey, const Error& err);
    void fulfillEmojiDownload(std::span<const std::string> keys, std::string filePath);
    void rejectEmojiDownload(std::span<const std::string> keys, std::int64_t errCode, std::string_view errMsg);

    [[nodiscard]] auto awaitPttTextTranslation(std::string msgId, std::uint32_t timeoutMs = 15000)
            -> Async::Future<std::string>;
    void cancelPttTextTranslation(std::string_view msgId, const Error& err);
    void fulfillPttTextTranslation(std::string_view msgId, std::string text);

    [[nodiscard]] auto awaitQrCode(std::uint32_t timeoutMs = 10000) -> Async::Future<CloverNT::Nt::QrCodeInfo>;
    void               cancelQrCode(const Error& err);
    void               fulfillQrCode(const CloverNT::Nt::QrCodeInfo& info);

    [[nodiscard]] auto awaitAddedSendMsg(std::int32_t chatType, std::string peerUid, std::uint32_t timeoutMs = 10000)
            -> Async::Future<CloverNT::Nt::MessageRecord>;
    void cancelAddedSendMsg(std::int32_t chatType, std::string_view peerUid, const Error& err);
    void fulfillAddedSendMsg(const CloverNT::Nt::MessageRecord& rec);

    [[nodiscard]] auto awaitGroupListUpdate(std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupInfo>>;
    void cancelGroupListUpdate(const Error& err);
    void fulfillGroupListUpdate(const std::vector<CloverNT::Nt::GroupInfo>& list);

    [[nodiscard]] auto awaitGroupDetailChange(std::int64_t groupId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<CloverNT::Nt::GroupInfo>;
    void cancelGroupDetailChange(std::int64_t groupId, const Error& err);
    void fulfillGroupDetailChange(const CloverNT::Nt::GroupInfo& info);

    [[nodiscard]] auto awaitGroupShutUpList(std::int64_t groupId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupMemberInfo>>;
    void cancelGroupShutUpList(std::int64_t groupId, const Error& err);
    void fulfillGroupShutUpList(std::int64_t groupId, const std::vector<CloverNT::Nt::GroupMemberInfo>& members);

    [[nodiscard]] auto awaitGroupMemberSearch(std::string sceneId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupMemberInfo>>;
    void cancelGroupMemberSearch(std::string_view sceneId, const Error& err);
    void fulfillGroupMemberSearch(std::string_view sceneId, const std::vector<CloverNT::Nt::GroupMemberInfo>& members);

    [[nodiscard]] auto awaitBuddyReqChange(std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::FriendRequestInfo>>;
    void cancelBuddyReqChange(const Error& err);
    void fulfillBuddyReqChange(const std::vector<CloverNT::Nt::FriendRequestInfo>& list);

    [[nodiscard]] auto awaitDoubtBuddyReqChange(std::string reqId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::FriendRequestInfo>>;
    void cancelDoubtBuddyReqChange(std::string_view reqId, const Error& err);
    void fulfillDoubtBuddyReqChange(std::string_view reqId, const std::vector<CloverNT::Nt::FriendRequestInfo>& list);

    [[nodiscard]] auto awaitSelfStatus(std::uint32_t timeoutMs = 5000) -> Async::Future<CloverNT::Nt::UserStatusDetail>;
    void               cancelSelfStatus(const Error& err);
    void               fulfillSelfStatus(const CloverNT::Nt::UserStatusDetail& detail);

    [[nodiscard]] auto awaitUserStatus(std::string uid, std::uint32_t timeoutMs = 5000)
            -> Async::Future<CloverNT::Nt::UserStatusDetail>;
    void cancelUserStatus(std::string_view uid, const Error& err);
    void fulfillUserStatus(const CloverNT::Nt::UserStatusDetail& detail);

    [[nodiscard]] auto awaitStrangerSearch(std::string contextId, std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::SearchUserResult>>;
    void cancelStrangerSearch(std::string_view contextId, const Error& err);
    void fulfillStrangerSearch(std::string_view contextId, const std::vector<CloverNT::Nt::SearchUserResult>& results);

    [[nodiscard]] auto awaitGroupSearch(std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::SearchGroupResult>>;
    void cancelGroupSearch(const Error& err);
    void fulfillGroupSearch(const std::vector<CloverNT::Nt::SearchGroupResult>& results);

    [[nodiscard]] auto awaitLocalInfoSearch(std::uint32_t timeoutMs = 8000) -> Async::Future<std::string>;
    void               cancelLocalInfoSearch(const Error& err);
    void               fulfillLocalInfoSearch(const std::string& jsonText);

    [[nodiscard]] auto awaitCollectionCreated(std::uint32_t timeoutMs = 8000) -> Async::Future<std::string>;
    void               cancelCollectionCreated(const Error& err);
    void               fulfillCollectionCreated(const std::string& cid);

    [[nodiscard]] auto awaitNumSettings(std::uint32_t timeoutMs = 3000) -> Async::Future<void>;
    void               updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch);
    [[nodiscard]] auto getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t>;

private:
    DeadlineTimer mTimer;

    WaiterTable<std::int32_t, GroupFileBatchResult>                             mGroupFileWaiters;
    WaiterTable<std::int32_t, std::vector<CloverNT::Nt::GroupFileInfo>>         mGroupFileSearchWaiters;
    WaiterTable<std::int64_t, std::vector<CloverNT::Nt::GroupAnnouncementInfo>> mBulletinWaiters;
    WaiterTable<std::string, std::string>                                       mDownloadWaiters;
    WaiterTable<std::string, UploadedRichMediaResult>                           mUploadWaiters;
    WaiterTable<std::string, std::string>                                       mEmojiDownloadWaiters;
    WaiterTable<std::string, std::string>                                       mPttWaiters;
    WaiterTable<int, CloverNT::Nt::QrCodeInfo>                                  mQrCodeWaiters;
    WaiterTable<std::string, CloverNT::Nt::MessageRecord>                       mAddedSendMsgWaiters;
    WaiterTable<int, std::vector<CloverNT::Nt::GroupInfo>>                      mGroupListWaiters;
    WaiterTable<std::int64_t, CloverNT::Nt::GroupInfo>                          mGroupDetailWaiters;
    WaiterTable<std::int64_t, std::vector<CloverNT::Nt::GroupMemberInfo>>       mGroupShutUpWaiters;
    WaiterTable<std::string, std::vector<CloverNT::Nt::GroupMemberInfo>>        mGroupMemberSearchWaiters;
    WaiterTable<int, std::vector<CloverNT::Nt::FriendRequestInfo>>              mBuddyReqWaiters;
    WaiterTable<std::string, std::vector<CloverNT::Nt::FriendRequestInfo>>      mDoubtBuddyReqWaiters;
    WaiterTable<int, CloverNT::Nt::UserStatusDetail>                            mSelfStatusWaiters;
    WaiterTable<std::string, CloverNT::Nt::UserStatusDetail>                    mUserStatusWaiters;
    WaiterTable<std::string, std::vector<CloverNT::Nt::SearchUserResult>>       mStrangerSearchWaiters;
    WaiterTable<int, std::vector<CloverNT::Nt::SearchGroupResult>>              mGroupSearchWaiters;
    WaiterTable<int, std::string>                                               mLocalInfoSearchWaiters;
    WaiterTable<int, std::string>                                               mCollectionCreateWaiters;
    WaiterTable<int, void>                                                      mNumSettingsWaiters;

    mutable std::mutex                             mSettingsMutex;
    std::unordered_map<std::int32_t, std::int32_t> mCachedNumSettings;
};

} // namespace CloverNT::Core::Nt
