#include <CloverNT/Core/Nt/Session/KernelCallbackCorrelator.hpp>

#include <format>
#include <utility>

namespace CloverNT::Core::Nt {

namespace {

    [[nodiscard]] auto NormalizePathKey(const std::string_view raw) -> std::string {
        std::string out;
        out.reserve(raw.size());
        for (const char ch: raw) {
            out.push_back(ch == '\\' ? '/' : ch);
        }
        return out;
    }

    [[nodiscard]] auto MakeDownloadKey(const std::string_view msgId, const std::string_view elementId) -> std::string {
        return elementId.empty() ? std::string{msgId} : std::format("{}:{}", msgId, elementId);
    }

    [[nodiscard]] auto MakeSendPeerKey(const std::int32_t chatType, const std::string_view peerUid) -> std::string {
        return std::format("{}:{}", chatType, peerUid);
    }

} // namespace

DeadlineTimer::DeadlineTimer() : mThread(&DeadlineTimer::runLoop, this) {}

DeadlineTimer::~DeadlineTimer() noexcept {
    shutdown();
}

auto DeadlineTimer::schedule(const std::uint32_t timeoutMs, std::function<void()> onTimeout) -> std::uint64_t {
    if (!onTimeout) {
        return 0;
    }
    const auto deadline = Clock::now() + std::chrono::milliseconds{timeoutMs > 0 ? timeoutMs : 1u};
    std::uint64_t id    = 0;
    {
        std::lock_guard lock(mMutex);
        if (mStopping) {
            return 0;
        }
        id              = mNextId++;
        mCallbacks[id]  = std::move(onTimeout);
        mHeap.push(Entry{.deadline = deadline, .id = id});
    }
    mCv.notify_one();
    return id;
}

void DeadlineTimer::cancel(const std::uint64_t timerId) noexcept {
    if (timerId == 0) {
        return;
    }
    std::lock_guard lock(mMutex);
    mCallbacks.erase(timerId);
}

void DeadlineTimer::cancelAll() noexcept {
    std::lock_guard lock(mMutex);
    mCallbacks.clear();
    while (!mHeap.empty()) {
        mHeap.pop();
    }
}

void DeadlineTimer::shutdown() noexcept {
    {
        std::lock_guard lock(mMutex);
        if (mStopping) {
            return;
        }
        mStopping = true;
        mCallbacks.clear();
        while (!mHeap.empty()) {
            mHeap.pop();
        }
    }
    mCv.notify_all();
    if (mThread.joinable()) {
        mThread.join();
    }
}

void DeadlineTimer::runLoop() {
    for (;;) {
        std::vector<std::function<void()>> ready;
        {
            std::unique_lock lock(mMutex);
            while (!mStopping && mHeap.empty()) {
                mCv.wait(lock);
            }
            if (mStopping) {
                return;
            }
            const auto now = Clock::now();
            while (!mHeap.empty() && mHeap.top().deadline <= now) {
                const auto entry = mHeap.top();
                mHeap.pop();
                if (const auto it = mCallbacks.find(entry.id); it != mCallbacks.end()) {
                    ready.push_back(std::move(it->second));
                    mCallbacks.erase(it);
                }
            }
            if (ready.empty() && !mHeap.empty()) {
                const auto nextDeadline = mHeap.top().deadline;
                mCv.wait_until(lock, nextDeadline);
                continue;
            }
        }
        for (auto& cb: ready) {
            try {
                cb();
            } catch (...) {}
        }
    }
}

KernelCallbackCorrelator::KernelCallbackCorrelator()
    : mGroupFileWaiters(mTimer, "Timed out waiting for onGroupFileInfoUpdate"),
      mGroupFileSearchWaiters(mTimer, "Timed out waiting for onSearchGroupFileInfoUpdate"),
      mBulletinWaiters(mTimer, "Timed out waiting for onGetGroupBulletinListResult"),
      mDownloadWaiters(mTimer, "Timed out waiting for onRichMediaDownloadComplete"),
      mUploadWaiters(mTimer, "Timed out waiting for onRichMediaUploadComplete"),
      mEmojiDownloadWaiters(mTimer, "Timed out waiting for onEmojiDownloadComplete"),
      mPttWaiters(mTimer, "Timed out waiting for onPtt2TextUpdate"),
      mQrCodeWaiters(mTimer, "Timed out waiting for onQRCodeGetPicture"),
      mAddedSendMsgWaiters(mTimer, "Timed out waiting for onAddSendMsg"),
      mGroupListWaiters(mTimer, "Timed out waiting for onGroupListUpdate"),
      mGroupDetailWaiters(mTimer, "Timed out waiting for onGroupDetailInfoChange"),
      mGroupShutUpWaiters(mTimer, "Timed out waiting for onShutUpMemberListChanged"),
      mGroupMemberSearchWaiters(mTimer, "Timed out waiting for onSearchMemberChange"),
      mBuddyReqWaiters(mTimer, "Timed out waiting for onBuddyReqChange"),
      mDoubtBuddyReqWaiters(mTimer, "Timed out waiting for onDoubtBuddyReqChange"),
      mSelfStatusWaiters(mTimer, "Timed out waiting for onSelfStatusChanged"),
      mUserStatusWaiters(mTimer, "Timed out waiting for onUserOnlineStatusChanged"),
      mStrangerSearchWaiters(mTimer, "Timed out waiting for onSearchStrangerResult"),
      mGroupSearchWaiters(mTimer, "Timed out waiting for onSearchGroupResult"),
      mLocalInfoSearchWaiters(mTimer, "Timed out waiting for onSearchLocalInfoResult"),
      mCollectionCreateWaiters(mTimer, "Timed out waiting for onCollectionCreated"),
      mNumSettingsWaiters(mTimer, "Timed out waiting for onNumSettingChange") {}

KernelCallbackCorrelator::~KernelCallbackCorrelator() noexcept {
    shutdown();
}

void KernelCallbackCorrelator::reset(const std::string_view reason) noexcept {
    const auto err = MakeError(ErrorCategory::System, CommonErrorCode::Cancelled, std::string{reason});
    mGroupFileWaiters.cancelAll(err);
    mGroupFileSearchWaiters.cancelAll(err);
    mBulletinWaiters.cancelAll(err);
    mDownloadWaiters.cancelAll(err);
    mUploadWaiters.cancelAll(err);
    mEmojiDownloadWaiters.cancelAll(err);
    mPttWaiters.cancelAll(err);
    mQrCodeWaiters.cancelAll(err);
    mAddedSendMsgWaiters.cancelAll(err);
    mGroupListWaiters.cancelAll(err);
    mGroupDetailWaiters.cancelAll(err);
    mGroupShutUpWaiters.cancelAll(err);
    mGroupMemberSearchWaiters.cancelAll(err);
    mBuddyReqWaiters.cancelAll(err);
    mDoubtBuddyReqWaiters.cancelAll(err);
    mSelfStatusWaiters.cancelAll(err);
    mUserStatusWaiters.cancelAll(err);
    mStrangerSearchWaiters.cancelAll(err);
    mGroupSearchWaiters.cancelAll(err);
    mLocalInfoSearchWaiters.cancelAll(err);
    mCollectionCreateWaiters.cancelAll(err);
    mNumSettingsWaiters.cancelAll(err);
    {
        std::lock_guard lock(mSettingsMutex);
        mCachedNumSettings.clear();
    }
    mTimer.cancelAll();
}

void KernelCallbackCorrelator::shutdown() noexcept {
    reset("QQNT correlator shutting down");
    mTimer.shutdown();
}

auto KernelCallbackCorrelator::awaitGroupFileList(const std::int32_t reqId, const std::uint32_t timeoutMs)
        -> Async::Future<GroupFileBatchResult> {
    return mGroupFileWaiters.await(reqId, timeoutMs);
}

void KernelCallbackCorrelator::cancelGroupFileList(const std::int32_t reqId, const Error& err) {
    mGroupFileWaiters.cancelKey(reqId, err);
}

void KernelCallbackCorrelator::fulfillGroupFileUpdate(const std::int32_t reqId, GroupFileBatchResult batch) {
    mGroupFileWaiters.fulfillAll(reqId, batch);
}

void KernelCallbackCorrelator::rejectGroupFileUpdate(const std::int32_t     reqId,
                                                     const std::int32_t     retCode,
                                                     const std::string_view errMsg) {
    cancelGroupFileList(reqId,
                        MakeError(ErrorCategory::General,
                                  CommonErrorCode::OperationFailed,
                                  std::format("getGroupFileList failed (retCode={}): {}", retCode, errMsg)));
}

auto KernelCallbackCorrelator::awaitGroupFileSearch(const std::int32_t searchId, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::GroupFileInfo>> {
    return mGroupFileSearchWaiters.await(searchId, timeoutMs);
}

void KernelCallbackCorrelator::fulfillGroupFileSearch(const std::int32_t               searchId,
                                                      std::vector<CloverNT::Nt::GroupFileInfo>   files) {
    if (searchId < 0) {
        (void) mGroupFileSearchWaiters.fulfillSingleAnyKey(searchId, files);
    } else {
        mGroupFileSearchWaiters.fulfillAll(searchId, files);
    }
}

auto KernelCallbackCorrelator::awaitGroupAnnouncements(const std::int64_t groupId, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::GroupAnnouncementInfo>> {
    return mBulletinWaiters.await(groupId, timeoutMs);
}

void KernelCallbackCorrelator::cancelGroupAnnouncements(const std::int64_t groupId, const Error& err) {
    mBulletinWaiters.cancelKey(groupId, err);
}

void KernelCallbackCorrelator::fulfillGroupAnnouncements(const std::int64_t                     groupId,
                                                         std::vector<CloverNT::Nt::GroupAnnouncementInfo> list) {
    mBulletinWaiters.fulfillAll(groupId, list);
}

auto KernelCallbackCorrelator::awaitRichMediaDownload(std::string         msgId,
                                                      std::string         elementId,
                                                      const std::uint32_t timeoutMs) -> Async::Future<std::string> {
    return mDownloadWaiters.await(MakeDownloadKey(msgId, elementId), timeoutMs);
}

void KernelCallbackCorrelator::cancelRichMediaDownload(const std::string_view msgId,
                                                       const std::string_view elementId,
                                                       const Error&           err) {
    mDownloadWaiters.cancelKey(MakeDownloadKey(msgId, elementId), err);
}

void KernelCallbackCorrelator::fulfillRichMediaDownload(const std::span<const std::string> keys, std::string filePath) {
    if (filePath.empty()) {
        mDownloadWaiters.cancelKeys(keys,
                                    MakeError(ErrorCategory::General,
                                              CommonErrorCode::OperationFailed,
                                              "onRichMediaDownloadComplete returned empty filePath"));
        return;
    }
    mDownloadWaiters.fulfillKeys(keys, filePath);
}

void KernelCallbackCorrelator::rejectRichMediaDownload(const std::span<const std::string> keys,
                                                       const std::int64_t                 errCode,
                                                       const std::string_view             errMsg) {
    mDownloadWaiters.cancelKeys(keys,
                                MakeError(ErrorCategory::General,
                                          CommonErrorCode::OperationFailed,
                                          std::format("RichMedia download failed (code={}): {}", errCode, errMsg)));
}

auto KernelCallbackCorrelator::awaitRichMediaUpload(const std::string& transferKey, const std::uint32_t timeoutMs)
        -> Async::Future<UploadedRichMediaResult> {
    return mUploadWaiters.await(NormalizePathKey(transferKey), timeoutMs);
}

void KernelCallbackCorrelator::cancelRichMediaUpload(const std::string_view transferKey, const Error& err) {
    mUploadWaiters.cancelKey(NormalizePathKey(transferKey), err);
}

void KernelCallbackCorrelator::fulfillRichMediaUpload(const std::span<const std::string> keys,
                                                      UploadedRichMediaResult            result) {
    std::vector<std::string> normalized;
    normalized.reserve(keys.size());
    for (const auto& k: keys) {
        normalized.push_back(NormalizePathKey(k));
    }
    mUploadWaiters.fulfillKeys(normalized, result);
}

auto KernelCallbackCorrelator::awaitEmojiDownload(std::string emojiKey, const std::uint32_t timeoutMs)
        -> Async::Future<std::string> {
    return mEmojiDownloadWaiters.await(std::move(emojiKey), timeoutMs);
}

void KernelCallbackCorrelator::cancelEmojiDownload(const std::string_view emojiKey, const Error& err) {
    mEmojiDownloadWaiters.cancelKey(std::string{emojiKey}, err);
}

void KernelCallbackCorrelator::fulfillEmojiDownload(const std::span<const std::string> keys, std::string filePath) {
    if (filePath.empty()) {
        mEmojiDownloadWaiters.cancelKeys(keys,
                                         MakeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "onEmojiDownloadComplete returned empty filePath"));
        return;
    }
    mEmojiDownloadWaiters.fulfillKeys(keys, filePath);
}

void KernelCallbackCorrelator::rejectEmojiDownload(const std::span<const std::string> keys,
                                                   const std::int64_t                 errCode,
                                                   const std::string_view             errMsg) {
    mEmojiDownloadWaiters.cancelKeys(keys,
                                     MakeError(ErrorCategory::General,
                                               CommonErrorCode::OperationFailed,
                                               std::format("Emoji download failed (code={}): {}", errCode, errMsg)));
}

auto KernelCallbackCorrelator::awaitPttTextTranslation(std::string msgId, const std::uint32_t timeoutMs)
        -> Async::Future<std::string> {
    return mPttWaiters.await(std::move(msgId), timeoutMs);
}

void KernelCallbackCorrelator::cancelPttTextTranslation(const std::string_view msgId, const Error& err) {
    mPttWaiters.cancelKey(std::string{msgId}, err);
}

void KernelCallbackCorrelator::fulfillPttTextTranslation(const std::string_view msgId, std::string text) {
    mPttWaiters.fulfillAll(std::string{msgId}, text);
}

auto KernelCallbackCorrelator::awaitQrCode(const std::uint32_t timeoutMs) -> Async::Future<CloverNT::Nt::QrCodeInfo> {
    return mQrCodeWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::cancelQrCode(const Error& err) {
    mQrCodeWaiters.cancelKey(0, err);
}

void KernelCallbackCorrelator::fulfillQrCode(const CloverNT::Nt::QrCodeInfo& info) {
    mQrCodeWaiters.fulfillAll(0, info);
}

auto KernelCallbackCorrelator::awaitAddedSendMsg(const std::int32_t  chatType,
                                                 std::string         peerUid,
                                                 const std::uint32_t timeoutMs) -> Async::Future<CloverNT::Nt::MessageRecord> {
    return mAddedSendMsgWaiters.await(MakeSendPeerKey(chatType, peerUid), timeoutMs);
}

void KernelCallbackCorrelator::cancelAddedSendMsg(const std::int32_t     chatType,
                                                  const std::string_view peerUid,
                                                  const Error&           err) {
    mAddedSendMsgWaiters.cancelFirst(MakeSendPeerKey(chatType, peerUid), err);
}

void KernelCallbackCorrelator::fulfillAddedSendMsg(const CloverNT::Nt::MessageRecord& rec) {
    (void) mAddedSendMsgWaiters.fulfillFirst(MakeSendPeerKey(rec.chatType, rec.peerUid), rec);
}

auto KernelCallbackCorrelator::awaitGroupListUpdate(const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::GroupInfo>> {
    return mGroupListWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::cancelGroupListUpdate(const Error& err) {
    mGroupListWaiters.cancelKey(0, err);
}

void KernelCallbackCorrelator::fulfillGroupListUpdate(const std::vector<CloverNT::Nt::GroupInfo>& list) {
    mGroupListWaiters.fulfillAll(0, list);
}

auto KernelCallbackCorrelator::awaitGroupDetailChange(const std::int64_t groupId, const std::uint32_t timeoutMs)
        -> Async::Future<CloverNT::Nt::GroupInfo> {
    return mGroupDetailWaiters.await(groupId, timeoutMs);
}

void KernelCallbackCorrelator::cancelGroupDetailChange(const std::int64_t groupId, const Error& err) {
    mGroupDetailWaiters.cancelKey(groupId, err);
}

void KernelCallbackCorrelator::fulfillGroupDetailChange(const CloverNT::Nt::GroupInfo& info) {
    mGroupDetailWaiters.fulfillAll(info.groupId, info);
}

auto KernelCallbackCorrelator::awaitGroupShutUpList(const std::int64_t groupId, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::GroupMemberInfo>> {
    return mGroupShutUpWaiters.await(groupId, timeoutMs);
}

void KernelCallbackCorrelator::cancelGroupShutUpList(const std::int64_t groupId, const Error& err) {
    mGroupShutUpWaiters.cancelKey(groupId, err);
}

void KernelCallbackCorrelator::fulfillGroupShutUpList(const std::int64_t                     groupId,
                                                      const std::vector<CloverNT::Nt::GroupMemberInfo>& members) {
    mGroupShutUpWaiters.fulfillAll(groupId, members);
}

auto KernelCallbackCorrelator::awaitGroupMemberSearch(std::string sceneId, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::GroupMemberInfo>> {
    return mGroupMemberSearchWaiters.await(std::move(sceneId), timeoutMs);
}

void KernelCallbackCorrelator::cancelGroupMemberSearch(const std::string_view sceneId, const Error& err) {
    mGroupMemberSearchWaiters.cancelKey(std::string{sceneId}, err);
}

void KernelCallbackCorrelator::fulfillGroupMemberSearch(const std::string_view                  sceneId,
                                                        const std::vector<CloverNT::Nt::GroupMemberInfo>& members) {
    (void) mGroupMemberSearchWaiters.fulfillSingleAnyKey(std::string{sceneId}, members);
}

auto KernelCallbackCorrelator::awaitBuddyReqChange(const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::FriendRequestInfo>> {
    return mBuddyReqWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::cancelBuddyReqChange(const Error& err) {
    mBuddyReqWaiters.cancelKey(0, err);
}

void KernelCallbackCorrelator::fulfillBuddyReqChange(const std::vector<CloverNT::Nt::FriendRequestInfo>& list) {
    mBuddyReqWaiters.fulfillAll(0, list);
}

auto KernelCallbackCorrelator::awaitDoubtBuddyReqChange(std::string reqId, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::FriendRequestInfo>> {
    return mDoubtBuddyReqWaiters.await(std::move(reqId), timeoutMs);
}

void KernelCallbackCorrelator::cancelDoubtBuddyReqChange(const std::string_view reqId, const Error& err) {
    mDoubtBuddyReqWaiters.cancelKey(std::string{reqId}, err);
}

void KernelCallbackCorrelator::fulfillDoubtBuddyReqChange(const std::string_view                    reqId,
                                                          const std::vector<CloverNT::Nt::FriendRequestInfo>& list) {
    (void) mDoubtBuddyReqWaiters.fulfillSingleAnyKey(std::string{reqId}, list);
}

auto KernelCallbackCorrelator::awaitSelfStatus(const std::uint32_t timeoutMs) -> Async::Future<CloverNT::Nt::UserStatusDetail> {
    return mSelfStatusWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::cancelSelfStatus(const Error& err) {
    mSelfStatusWaiters.cancelKey(0, err);
}

void KernelCallbackCorrelator::fulfillSelfStatus(const CloverNT::Nt::UserStatusDetail& detail) {
    mSelfStatusWaiters.fulfillAll(0, detail);
}

auto KernelCallbackCorrelator::awaitUserStatus(std::string uid, const std::uint32_t timeoutMs)
        -> Async::Future<CloverNT::Nt::UserStatusDetail> {
    return mUserStatusWaiters.await(std::move(uid), timeoutMs);
}

void KernelCallbackCorrelator::cancelUserStatus(const std::string_view uid, const Error& err) {
    mUserStatusWaiters.cancelKey(std::string{uid}, err);
}

void KernelCallbackCorrelator::fulfillUserStatus(const CloverNT::Nt::UserStatusDetail& detail) {
    if (!detail.uid.empty()) {
        mUserStatusWaiters.fulfillAll(detail.uid, detail);
    }
}

auto KernelCallbackCorrelator::awaitStrangerSearch(std::string contextId, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::SearchUserResult>> {
    return mStrangerSearchWaiters.await(std::move(contextId), timeoutMs);
}

void KernelCallbackCorrelator::cancelStrangerSearch(const std::string_view contextId, const Error& err) {
    mStrangerSearchWaiters.cancelKey(std::string{contextId}, err);
}

void KernelCallbackCorrelator::fulfillStrangerSearch(const std::string_view                   contextId,
                                                     const std::vector<CloverNT::Nt::SearchUserResult>& results) {
    (void) mStrangerSearchWaiters.fulfillSingleAnyKey(std::string{contextId}, results);
}

auto KernelCallbackCorrelator::awaitGroupSearch(const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<CloverNT::Nt::SearchGroupResult>> {
    return mGroupSearchWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::cancelGroupSearch(const Error& err) {
    mGroupSearchWaiters.cancelKey(0, err);
}

void KernelCallbackCorrelator::fulfillGroupSearch(const std::vector<CloverNT::Nt::SearchGroupResult>& results) {
    mGroupSearchWaiters.fulfillAll(0, results);
}

auto KernelCallbackCorrelator::awaitLocalInfoSearch(const std::uint32_t timeoutMs) -> Async::Future<std::string> {
    return mLocalInfoSearchWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::cancelLocalInfoSearch(const Error& err) {
    mLocalInfoSearchWaiters.cancelKey(0, err);
}

void KernelCallbackCorrelator::fulfillLocalInfoSearch(const std::string& jsonText) {
    mLocalInfoSearchWaiters.fulfillAll(0, jsonText);
}

auto KernelCallbackCorrelator::awaitCollectionCreated(const std::uint32_t timeoutMs) -> Async::Future<std::string> {
    return mCollectionCreateWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::cancelCollectionCreated(const Error& err) {
    mCollectionCreateWaiters.cancelKey(0, err);
}

void KernelCallbackCorrelator::fulfillCollectionCreated(const std::string& cid) {
    mCollectionCreateWaiters.fulfillAll(0, cid);
}

auto KernelCallbackCorrelator::awaitNumSettings(const std::uint32_t timeoutMs) -> Async::Future<void> {
    return mNumSettingsWaiters.await(0, timeoutMs);
}

void KernelCallbackCorrelator::updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
    {
        std::lock_guard lock(mSettingsMutex);
        for (const auto& [k, v]: patch) {
            mCachedNumSettings[k] = v;
        }
    }
    mNumSettingsWaiters.fulfillAllVoid(0);
}

auto KernelCallbackCorrelator::getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t> {
    std::lock_guard lock(mSettingsMutex);
    return mCachedNumSettings;
}

} // namespace CloverNT::Core::Nt
