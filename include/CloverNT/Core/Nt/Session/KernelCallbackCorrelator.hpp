#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/Nt/Segments.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <concepts>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt {

struct UploadedRichMediaResult {
    std::int32_t              errCode{};
    std::string               errMsg;
    std::string               fileId;
    std::string               filePath;
    std::int64_t              totalSize{};
    std::string               md5;
    std::string               sha1;
    std::string               fileName;
    std::vector<std::uint8_t> clientMsg;
};

struct GroupFileBatchResult {
    CloverNT::Nt::GroupFileListResult            items;
    bool                                         isEnd{true};
    std::int32_t                                 nextIndex{0};
    std::unordered_map<std::string, std::string> fileModelIds;
};

class WaitCanceller final {
public:
    WaitCanceller() = default;

    template <class Fn>
        requires(!std::same_as<std::remove_cvref_t<Fn>, WaitCanceller> && std::invocable<std::decay_t<Fn>&, Error>)
    explicit WaitCanceller(Fn&& fn)
        : mState(std::make_shared<std::decay_t<Fn>>(std::forward<Fn>(fn))),
          mInvoke(+[](void* const ptr, Error err) { (*static_cast<std::decay_t<Fn>*>(ptr))(std::move(err)); }) {}

    void operator()(Error err) const {
        if (mState && mInvoke != nullptr) {
            mInvoke(mState.get(), std::move(err));
        }
    }

private:
    std::shared_ptr<void> mState;
    void (*mInvoke)(void*, Error){nullptr};
};

template <class T>
struct WaitHandle {
    Async::Future<T> future;
    WaitCanceller    cancel;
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
            -> WaitHandle<GroupFileBatchResult>;
    void settleGroupFileUpdate(std::int32_t reqId, Expected<GroupFileBatchResult> outcome);

    [[nodiscard]] auto awaitGroupFileSearch(std::int32_t searchId, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupFileInfo>>;
    void settleGroupFileSearch(std::int32_t searchId, Expected<std::vector<CloverNT::Nt::GroupFileInfo>> outcome);

    [[nodiscard]] auto awaitGroupAnnouncements(std::int64_t groupId, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupAnnouncementInfo>>;
    void fulfillGroupAnnouncements(std::int64_t groupId, const std::vector<CloverNT::Nt::GroupAnnouncementInfo>& list);

    [[nodiscard]] auto awaitRichMediaDownload(std::string msgId, std::string elementId, std::uint32_t timeoutMs = 30000)
            -> WaitHandle<std::string>;
    void touchRichMediaDownload(std::span<const std::string> keys);
    void settleRichMediaDownload(std::span<const std::string> keys, Expected<std::string> outcome);

    [[nodiscard]] auto awaitRichMediaUpload(const std::string& transferKey, std::uint32_t timeoutMs = 30000)
            -> WaitHandle<UploadedRichMediaResult>;
    void               touchRichMediaUpload(std::span<const std::string> keys);
    [[nodiscard]] auto activeRichMediaWaiters() const -> std::pair<bool, bool>;
    void settleRichMediaUpload(std::span<const std::string> keys, Expected<UploadedRichMediaResult> outcome);

    [[nodiscard]] auto awaitEmojiDownload(std::string emojiKey, std::uint32_t timeoutMs = 15000)
            -> WaitHandle<std::string>;
    void settleEmojiDownload(std::span<const std::string> keys, Expected<std::string> outcome);

    [[nodiscard]] auto awaitPttTextTranslation(std::string msgId, std::uint32_t timeoutMs = 15000)
            -> WaitHandle<std::string>;
    void settlePttTextTranslation(std::string_view msgId, Expected<std::string> outcome);

    [[nodiscard]] auto awaitQrCode(std::uint32_t timeoutMs = 10000) -> WaitHandle<CloverNT::Nt::QrCodeInfo>;
    void               settleQrCode(Expected<CloverNT::Nt::QrCodeInfo> outcome);

    [[nodiscard]] auto awaitAddedSendMsgIf(std::int32_t                                            chatType,
                                           std::string                                             peerUid,
                                           std::function<bool(const CloverNT::Nt::MessageRecord&)> predicate,
                                           std::uint32_t timeoutMs = 10000) -> WaitHandle<CloverNT::Nt::MessageRecord>;
    void               fulfillAddedSendMsg(const CloverNT::Nt::MessageRecord& rec);

    [[nodiscard]] auto awaitGroupListUpdate(std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupInfo>>;
    void fulfillGroupListUpdate(const std::vector<CloverNT::Nt::GroupInfo>& list);

    [[nodiscard]] auto awaitGroupDetailChange(std::int64_t groupId, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<CloverNT::Nt::GroupInfo>;
    void fulfillGroupDetailChange(const CloverNT::Nt::GroupInfo& info);

    [[nodiscard]] auto awaitGroupShutUpList(std::int64_t groupId, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupMemberInfo>>;
    void fulfillGroupShutUpList(std::int64_t groupId, const std::vector<CloverNT::Nt::GroupMemberInfo>& members);

    [[nodiscard]] auto awaitGroupMemberSearch(std::string sceneId, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupMemberInfo>>;
    void fulfillGroupMemberSearch(std::string_view sceneId, const std::vector<CloverNT::Nt::GroupMemberInfo>& members);

    [[nodiscard]] auto awaitBuddyReqChange(std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::FriendRequestInfo>>;
    void fulfillBuddyReqChange(const std::vector<CloverNT::Nt::FriendRequestInfo>& list);

    [[nodiscard]] auto awaitDoubtBuddyReqChange(std::string reqId, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::FriendRequestInfo>>;
    [[nodiscard]] bool hasDoubtBuddyReqWaiter(std::string_view reqId) const;
    void fulfillDoubtBuddyReqChange(std::string_view reqId, const std::vector<CloverNT::Nt::FriendRequestInfo>& list);

    [[nodiscard]] auto awaitSelfStatus(std::uint32_t timeoutMs = 5000) -> WaitHandle<CloverNT::Nt::UserStatusDetail>;
    void               fulfillSelfStatus(const CloverNT::Nt::UserStatusDetail& detail);

    [[nodiscard]] auto awaitUserStatus(std::string uid, std::uint32_t timeoutMs = 5000)
            -> WaitHandle<CloverNT::Nt::UserStatusDetail>;
    void fulfillUserStatus(std::string_view uid, const CloverNT::Nt::UserStatusDetail& detail);

    [[nodiscard]] auto awaitStrangerSearch(std::string contextId, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::SearchUserResult>>;
    void fulfillStrangerSearch(std::string_view contextId, const std::vector<CloverNT::Nt::SearchUserResult>& results);

    [[nodiscard]] auto awaitGroupSearch(std::string keyword, std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::SearchGroupResult>>;
    void settleGroupSearch(std::string_view keyword, Expected<std::vector<CloverNT::Nt::SearchGroupResult>> outcome);

    [[nodiscard]] auto awaitLocalInfoSearch(std::uint32_t searchId,
                                            std::int32_t  searchType,
                                            std::uint32_t timeoutMs = 8000) -> WaitHandle<std::string>;
    [[nodiscard]] bool hasLocalInfoSearchWaiters() const;
    [[nodiscard]] bool hasLocalInfoSearchWaiter(std::uint32_t searchId) const;
    void               appendLocalInfoSearch(std::uint32_t searchId, std::int32_t resultType, nlohmann::json payload);

    [[nodiscard]] auto awaitCollectionCreated(std::uint32_t timeoutMs = 8000) -> WaitHandle<std::string>;
    void               settleCollectionCreated(Expected<std::string> outcome);

    [[nodiscard]] auto awaitNumSettings(std::uint32_t timeoutMs = 3000) -> WaitHandle<void>;
    void               updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch);
    [[nodiscard]] auto getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t>;
    void               fulfillNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch);

private:
    struct Impl;

    std::unique_ptr<Impl> mImpl;
    DeadlineTimer         mTimer;
};

} // namespace CloverNT::Core::Nt
