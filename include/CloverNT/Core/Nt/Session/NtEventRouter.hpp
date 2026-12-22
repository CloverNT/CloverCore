#pragma once

#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/NtEvents.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/Core/Nt/Session/KernelCallbackCorrelator.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>
#include <CloverNT/Core/Subsystems/KernelPublishAccess.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <cstdint>
#include <deque>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::Nt {

struct NtEventRouterAccess {
    template <Event::Detail::IsEventTopic Topic>
    static auto publish(const Topic::Payload& payload) -> Expected<bool> {
        return Event::EventBus::emit<Topic>(payload, Event::Detail::KernelPublishAccess::token());
    }

    template <Event::Detail::IsEventTopic Topic>
    static auto publishMutable(Topic::Payload& payload) -> Expected<bool> {
        return Event::EventBus::emit<Topic>(payload, Event::Detail::KernelPublishAccess::token());
    }
};

[[nodiscard]] auto ParseUserStatusV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> CloverNT::Nt::UserStatusDetail;
[[nodiscard]] auto ParseGroupObject(v8::Isolate*           isolate,
                                    v8::Local<v8::Context> ctx,
                                    v8::Local<v8::Object>  obj,
                                    bool*                  outHasRole = nullptr) -> CloverNT::Nt::GroupInfo;
[[nodiscard]] auto ParseGroupBulletinFeed(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> f)
        -> CloverNT::Nt::GroupAnnouncementInfo;
[[nodiscard]] auto ParseUserVasInfoV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> CloverNT::Nt::UserVasInfo;
[[nodiscard]] auto ParseSkinThemeInfoV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> CloverNT::Nt::SkinThemeInfo;
[[nodiscard]] auto ParseGroupUpgradeQuotasV8(v8::Isolate*           isolate,
                                             v8::Local<v8::Context> ctx,
                                             v8::Local<v8::Object>  obj) -> CloverNT::Nt::GroupUpgradeQuotaInfo;

class BoundedDedupRing {
public:
    explicit BoundedDedupRing(const std::size_t capacity = 256u) noexcept : mCapacity(capacity) {}

    [[nodiscard]] bool markSeen(const std::string_view key) {
        if (key.empty()) {
            return true;
        }
        std::lock_guard lock(mMutex);
        for (const auto& item: mRing) {
            if (item == key) {
                return false;
            }
        }
        if (mRing.size() >= mCapacity) {
            mRing.pop_front();
        }
        mRing.emplace_back(key);
        return true;
    }

    void clear() noexcept {
        std::lock_guard lock(mMutex);
        mRing.clear();
    }

private:
    std::size_t             mCapacity;
    std::mutex              mMutex;
    std::deque<std::string> mRing;
};

class NtEventRouter {
public:
    explicit NtEventRouter(KernelCallbackCorrelator& correlator) noexcept : mCorrelator(correlator) {}
    ~NtEventRouter() noexcept = default;

    NtEventRouter(const NtEventRouter&)            = delete;
    NtEventRouter& operator=(const NtEventRouter&) = delete;

    static auto instance() noexcept -> NtEventRouter&;

    [[nodiscard]] auto correlator() noexcept -> KernelCallbackCorrelator& {
        return mCorrelator;
    }

    void attachToSession(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> sessionObj);
    void ensureServiceListenersAttached(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void reset() noexcept;

    [[nodiscard]] bool markSentMsgSeen(const std::string_view msgId) {
        return mSentMsgSeen.markSeen(msgId);
    }
    [[nodiscard]] bool markRecallSeen(const std::int32_t     chatType,
                                      const std::string_view peerUid,
                                      const std::int64_t     msgSeq,
                                      const std::string_view msgId) {
        const auto key = msgSeq > 0 ? std::format("{}:{}:seq:{}", chatType, peerUid, msgSeq)
                                    : std::format("{}:{}:id:{}", chatType, peerUid, msgId);
        return mRecallSeen.markSeen(key);
    }
    [[nodiscard]] bool markFileUploadSeen(const std::int32_t     chatType,
                                          const std::string_view peerUid,
                                          const std::string_view msgId,
                                          const std::string_view fileUuid) {
        return mFileUploadSeen.markSeen(std::format("{}:{}:{}:{}", chatType, peerUid, msgId, fileUuid));
    }
    [[nodiscard]] bool
    markGroupNotifySeen(const std::int64_t groupId, const std::string_view seq, const int type, const int status) {
        return mGroupNotifySeen.markSeen(std::format("{}:{}:{}:{}", groupId, seq, type, status));
    }
    [[nodiscard]] bool markFriendReqSeen(const std::string_view flag) {
        return mFriendReqSeen.markSeen(flag);
    }
    [[nodiscard]] bool markGroupMuteSeen(const std::int64_t     groupId,
                                         const std::string_view uid,
                                         const bool             muted,
                                         const std::int64_t     bucket) {
        return mGroupMuteSeen.markSeen(std::format("{}:{}:{}:{}", groupId, uid, muted ? 1 : 0, bucket));
    }

    // Correlation delegations to KernelCallbackCorrelator (pure C++ cancellable timers, zero JS setTimeout leaks)
    [[nodiscard]] auto awaitGroupFileList(v8::Isolate*,
                                          v8::Local<v8::Context>,
                                          const std::int32_t  reqId,
                                          const std::uint32_t timeoutMs = 8000) -> Async::Future<GroupFileBatchResult> {
        return mCorrelator.awaitGroupFileList(reqId, timeoutMs);
    }
    void cancelGroupFileList(const std::int32_t reqId, const Error& err) {
        mCorrelator.cancelGroupFileList(reqId, err);
    }
    [[nodiscard]] auto awaitGroupFileSearch(v8::Isolate*,
                                            v8::Local<v8::Context>,
                                            const std::int32_t  searchId,
                                            const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupFileInfo>> {
        return mCorrelator.awaitGroupFileSearch(searchId, timeoutMs);
    }
    [[nodiscard]] auto awaitGroupAnnouncements(v8::Isolate*,
                                               v8::Local<v8::Context>,
                                               const std::int64_t  groupId,
                                               const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupAnnouncementInfo>> {
        return mCorrelator.awaitGroupAnnouncements(groupId, timeoutMs);
    }
    void cancelGroupAnnouncements(const std::int64_t groupId, const Error& err) {
        mCorrelator.cancelGroupAnnouncements(groupId, err);
    }
    [[nodiscard]] auto awaitRichMediaDownload(v8::Isolate*,
                                              v8::Local<v8::Context>,
                                              std::string         msgId,
                                              std::string         elementId,
                                              const std::uint32_t timeoutMs = 30000) -> Async::Future<std::string> {
        return mCorrelator.awaitRichMediaDownload(std::move(msgId), std::move(elementId), timeoutMs);
    }
    void cancelRichMediaDownload(const std::string_view msgId, const std::string_view elementId, const Error& err) {
        mCorrelator.cancelRichMediaDownload(msgId, elementId, err);
    }
    [[nodiscard]] auto awaitRichMediaUpload(v8::Isolate*,
                                            v8::Local<v8::Context>,
                                            const std::string&  transferKey,
                                            const std::uint32_t timeoutMs = 30000)
            -> Async::Future<UploadedRichMediaResult> {
        return mCorrelator.awaitRichMediaUpload(transferKey, timeoutMs);
    }
    void cancelRichMediaUpload(const std::string_view transferKey, const Error& err) {
        mCorrelator.cancelRichMediaUpload(transferKey, err);
    }
    [[nodiscard]] auto awaitEmojiDownload(v8::Isolate*,
                                          v8::Local<v8::Context>,
                                          std::string         emojiKey,
                                          const std::uint32_t timeoutMs = 15000) -> Async::Future<std::string> {
        return mCorrelator.awaitEmojiDownload(std::move(emojiKey), timeoutMs);
    }
    void cancelEmojiDownload(const std::string_view emojiKey, const Error& err) {
        mCorrelator.cancelEmojiDownload(emojiKey, err);
    }
    [[nodiscard]] auto awaitPttTextTranslation(v8::Isolate*,
                                               v8::Local<v8::Context>,
                                               std::string         msgId,
                                               const std::uint32_t timeoutMs = 15000) -> Async::Future<std::string> {
        return mCorrelator.awaitPttTextTranslation(std::move(msgId), timeoutMs);
    }
    void cancelPttTextTranslation(const std::string_view msgId, const Error& err) {
        mCorrelator.cancelPttTextTranslation(msgId, err);
    }
    [[nodiscard]] auto awaitQrCode(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 10000)
            -> Async::Future<CloverNT::Nt::QrCodeInfo> {
        return mCorrelator.awaitQrCode(timeoutMs);
    }
    void cancelQrCode(const Error& err) {
        mCorrelator.cancelQrCode(err);
    }
    [[nodiscard]] auto awaitAddedSendMsg(v8::Isolate*,
                                         v8::Local<v8::Context>,
                                         const std::int32_t  chatType,
                                         std::string         peerUid,
                                         const std::uint32_t timeoutMs = 10000)
            -> Async::Future<CloverNT::Nt::MessageRecord> {
        return mCorrelator.awaitAddedSendMsg(chatType, std::move(peerUid), timeoutMs);
    }
    void cancelAddedSendMsg(const std::int32_t chatType, const std::string_view peerUid, const Error& err) {
        mCorrelator.cancelAddedSendMsg(chatType, peerUid, err);
    }
    [[nodiscard]] auto awaitGroupListUpdate(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupInfo>> {
        return mCorrelator.awaitGroupListUpdate(timeoutMs);
    }
    void cancelGroupListUpdate(const Error& err) {
        mCorrelator.cancelGroupListUpdate(err);
    }
    [[nodiscard]] auto awaitGroupDetailChange(v8::Isolate*,
                                              v8::Local<v8::Context>,
                                              const std::int64_t  groupId,
                                              const std::uint32_t timeoutMs = 8000)
            -> Async::Future<CloverNT::Nt::GroupInfo> {
        return mCorrelator.awaitGroupDetailChange(groupId, timeoutMs);
    }
    void cancelGroupDetailChange(const std::int64_t groupId, const Error& err) {
        mCorrelator.cancelGroupDetailChange(groupId, err);
    }
    [[nodiscard]] auto awaitGroupShutUpList(v8::Isolate*,
                                            v8::Local<v8::Context>,
                                            const std::int64_t  groupId,
                                            const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupMemberInfo>> {
        return mCorrelator.awaitGroupShutUpList(groupId, timeoutMs);
    }
    void cancelGroupShutUpList(const std::int64_t groupId, const Error& err) {
        mCorrelator.cancelGroupShutUpList(groupId, err);
    }
    [[nodiscard]] auto awaitGroupMemberSearch(v8::Isolate*,
                                              v8::Local<v8::Context>,
                                              std::string         sceneId,
                                              const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::GroupMemberInfo>> {
        return mCorrelator.awaitGroupMemberSearch(std::move(sceneId), timeoutMs);
    }
    void cancelGroupMemberSearch(const std::string_view sceneId, const Error& err) {
        mCorrelator.cancelGroupMemberSearch(sceneId, err);
    }
    [[nodiscard]] auto awaitBuddyReqChange(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::FriendRequestInfo>> {
        return mCorrelator.awaitBuddyReqChange(timeoutMs);
    }
    void cancelBuddyReqChange(const Error& err) {
        mCorrelator.cancelBuddyReqChange(err);
    }
    [[nodiscard]] auto awaitDoubtBuddyReqChange(v8::Isolate*,
                                                v8::Local<v8::Context>,
                                                std::string         reqId,
                                                const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::FriendRequestInfo>> {
        return mCorrelator.awaitDoubtBuddyReqChange(std::move(reqId), timeoutMs);
    }
    void cancelDoubtBuddyReqChange(const std::string_view reqId, const Error& err) {
        mCorrelator.cancelDoubtBuddyReqChange(reqId, err);
    }
    [[nodiscard]] auto awaitSelfStatus(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 5000)
            -> Async::Future<CloverNT::Nt::UserStatusDetail> {
        return mCorrelator.awaitSelfStatus(timeoutMs);
    }
    void cancelSelfStatus(const Error& err) {
        mCorrelator.cancelSelfStatus(err);
    }
    [[nodiscard]] auto
    awaitUserStatus(v8::Isolate*, v8::Local<v8::Context>, std::string uid, const std::uint32_t timeoutMs = 5000)
            -> Async::Future<CloverNT::Nt::UserStatusDetail> {
        return mCorrelator.awaitUserStatus(std::move(uid), timeoutMs);
    }
    void cancelUserStatus(const std::string_view uid, const Error& err) {
        mCorrelator.cancelUserStatus(uid, err);
    }
    [[nodiscard]] auto awaitStrangerSearch(v8::Isolate*,
                                           v8::Local<v8::Context>,
                                           std::string         contextId,
                                           const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::SearchUserResult>> {
        return mCorrelator.awaitStrangerSearch(std::move(contextId), timeoutMs);
    }
    void cancelStrangerSearch(const std::string_view contextId, const Error& err) {
        mCorrelator.cancelStrangerSearch(contextId, err);
    }
    [[nodiscard]] auto awaitGroupSearch(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::vector<CloverNT::Nt::SearchGroupResult>> {
        return mCorrelator.awaitGroupSearch(timeoutMs);
    }
    void cancelGroupSearch(const Error& err) {
        mCorrelator.cancelGroupSearch(err);
    }
    [[nodiscard]] auto awaitLocalInfoSearch(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 8000)
            -> Async::Future<std::string> {
        return mCorrelator.awaitLocalInfoSearch(timeoutMs);
    }
    void cancelLocalInfoSearch(const Error& err) {
        mCorrelator.cancelLocalInfoSearch(err);
    }
    [[nodiscard]] auto awaitCollectionCreated(v8::Isolate*,
                                              v8::Local<v8::Context>,
                                              const std::uint32_t timeoutMs = 8000) -> Async::Future<std::string> {
        return mCorrelator.awaitCollectionCreated(timeoutMs);
    }
    void cancelCollectionCreated(const Error& err) {
        mCorrelator.cancelCollectionCreated(err);
    }
    [[nodiscard]] auto awaitNumSettings(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 3000)
            -> Async::Future<void> {
        return mCorrelator.awaitNumSettings(timeoutMs);
    }
    void updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
        mCorrelator.updateCachedNumSettings(patch);
    }
    [[nodiscard]] auto getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t> {
        return mCorrelator.getCachedNumSettings();
    }

    void fulfillGroupFileUpdate(const std::int32_t reqId, GroupFileBatchResult batch) {
        mCorrelator.fulfillGroupFileUpdate(reqId, std::move(batch));
    }
    void rejectGroupFileUpdate(const std::int32_t reqId, const std::int32_t retCode, const std::string_view errMsg) {
        mCorrelator.rejectGroupFileUpdate(reqId, retCode, errMsg);
    }
    void fulfillGroupFileSearch(const std::int32_t searchId, std::vector<CloverNT::Nt::GroupFileInfo> files) {
        mCorrelator.fulfillGroupFileSearch(searchId, std::move(files));
    }
    void fulfillGroupAnnouncements(const std::int64_t groupId, std::vector<CloverNT::Nt::GroupAnnouncementInfo> list) {
        mCorrelator.fulfillGroupAnnouncements(groupId, std::move(list));
    }
    void fulfillRichMediaDownload(const std::span<const std::string> keys, std::string filePath) {
        mCorrelator.fulfillRichMediaDownload(keys, std::move(filePath));
    }
    void rejectRichMediaDownload(const std::span<const std::string> keys,
                                 const std::int64_t                 errCode,
                                 const std::string_view             errMsg) {
        mCorrelator.rejectRichMediaDownload(keys, errCode, errMsg);
    }
    void fulfillRichMediaUpload(const std::span<const std::string> keys, const UploadedRichMediaResult& result) {
        mCorrelator.fulfillRichMediaUpload(keys, result);
    }
    void fulfillEmojiDownload(const std::span<const std::string> keys, std::string filePath) {
        mCorrelator.fulfillEmojiDownload(keys, std::move(filePath));
    }
    void rejectEmojiDownload(const std::span<const std::string> keys,
                             const std::int32_t                 errCode,
                             const std::string_view             errMsg) {
        mCorrelator.rejectEmojiDownload(keys, errCode, errMsg);
    }
    void fulfillPttTextTranslation(const std::string_view msgId, std::string text) {
        mCorrelator.fulfillPttTextTranslation(msgId, std::move(text));
    }
    void rejectPttTextTranslation(const std::string_view msgId, const std::string_view errMsg) {
        mCorrelator.cancelPttTextTranslation(
                msgId, MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, std::string{errMsg}));
    }
    void fulfillQrCode(const CloverNT::Nt::QrCodeInfo& info) {
        mCorrelator.fulfillQrCode(info);
    }
    void fulfillAddedSendMsg(const CloverNT::Nt::MessageRecord& rec) {
        mCorrelator.fulfillAddedSendMsg(rec);
    }
    void fulfillGroupListUpdate(const std::vector<CloverNT::Nt::GroupInfo>& list) {
        mCorrelator.fulfillGroupListUpdate(list);
    }
    void fulfillGroupDetailChange(const CloverNT::Nt::GroupInfo& info) {
        mCorrelator.fulfillGroupDetailChange(info);
    }
    void fulfillGroupShutUpList(const std::int64_t groupId, const std::vector<CloverNT::Nt::GroupMemberInfo>& list) {
        mCorrelator.fulfillGroupShutUpList(groupId, list);
    }
    void fulfillGroupMemberSearch(const std::string_view                            sceneId,
                                  const std::vector<CloverNT::Nt::GroupMemberInfo>& list) {
        mCorrelator.fulfillGroupMemberSearch(sceneId, list);
    }
    void fulfillBuddyReqChange(const std::vector<CloverNT::Nt::FriendRequestInfo>& pending) {
        mCorrelator.fulfillBuddyReqChange(pending);
    }
    void fulfillDoubtBuddyReqChange(const std::string_view                              reqId,
                                    const std::vector<CloverNT::Nt::FriendRequestInfo>& list) {
        mCorrelator.fulfillDoubtBuddyReqChange(reqId, list);
    }
    void fulfillSelfStatus(const CloverNT::Nt::UserStatusDetail& st) {
        mCorrelator.fulfillSelfStatus(st);
    }
    void fulfillUserStatus(const std::string_view uid, CloverNT::Nt::UserStatusDetail st) {
        if (st.uid.empty()) {
            st.uid = std::string{uid};
        }
        mCorrelator.fulfillUserStatus(st);
    }
    void fulfillStrangerSearch(const std::string_view                             contextId,
                               const std::vector<CloverNT::Nt::SearchUserResult>& list) {
        mCorrelator.fulfillStrangerSearch(contextId, list);
    }
    void fulfillGroupSearch(const std::vector<CloverNT::Nt::SearchGroupResult>& list) {
        mCorrelator.fulfillGroupSearch(list);
    }
    void fulfillLocalInfoSearch(const std::string& json) {
        mCorrelator.fulfillLocalInfoSearch(json);
    }
    void fulfillCollectionCreated(const std::string& cid) {
        mCorrelator.fulfillCollectionCreated(cid);
    }
    void fulfillNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
        mCorrelator.updateCachedNumSettings(patch);
    }

private:
    KernelCallbackCorrelator& mCorrelator;
    BoundedDedupRing          mSentMsgSeen;
    BoundedDedupRing          mRecallSeen;
    BoundedDedupRing          mFileUploadSeen;
    BoundedDedupRing          mGroupNotifySeen;
    BoundedDedupRing          mFriendReqSeen;
    BoundedDedupRing          mGroupMuteSeen;
    bool                      mAttached{false};
    bool                      mProfileAttached{false};
    bool                      mSearchAttached{false};
    bool                      mCollectionAttached{false};
    bool                      mSettingAttached{false};
    bool                      mVasAttached{false};
};

} // namespace CloverNT::Core::Nt
