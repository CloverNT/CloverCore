#pragma once

#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/NtEvents.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/Core/Nt/Session/KernelCallbackCorrelator.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>
#include <CloverNT/Core/Subsystems/KernelPublishAccess.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <Alka/Js/Value.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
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
    void detachFromSession(v8::Isolate* isolate, v8::Local<v8::Context> ctx) noexcept;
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
                                          const std::uint32_t timeoutMs = 8000) -> WaitHandle<GroupFileBatchResult> {
        return mCorrelator.awaitGroupFileList(reqId, timeoutMs);
    }
    [[nodiscard]] auto awaitGroupFileSearch(v8::Isolate*,
                                            v8::Local<v8::Context>,
                                            const std::int32_t  searchId,
                                            const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupFileInfo>> {
        return mCorrelator.awaitGroupFileSearch(searchId, timeoutMs);
    }
    [[nodiscard]] auto awaitGroupAnnouncements(v8::Isolate*,
                                               v8::Local<v8::Context>,
                                               const std::int64_t  groupId,
                                               const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupAnnouncementInfo>> {
        return mCorrelator.awaitGroupAnnouncements(groupId, timeoutMs);
    }
    [[nodiscard]] auto awaitRichMediaDownload(v8::Isolate*,
                                              v8::Local<v8::Context>,
                                              std::string         msgId,
                                              std::string         elementId,
                                              const std::uint32_t timeoutMs = 30000) -> WaitHandle<std::string> {
        return mCorrelator.awaitRichMediaDownload(std::move(msgId), std::move(elementId), timeoutMs);
    }
    void touchRichMediaDownload(const std::span<const std::string> keys) {
        mCorrelator.touchRichMediaDownload(keys);
    }
    [[nodiscard]] auto awaitRichMediaUpload(v8::Isolate*,
                                            v8::Local<v8::Context>,
                                            const std::string&  transferKey,
                                            const std::uint32_t timeoutMs = 30000)
            -> WaitHandle<UploadedRichMediaResult> {
        return mCorrelator.awaitRichMediaUpload(transferKey, timeoutMs);
    }
    void touchRichMediaUpload(const std::span<const std::string> keys) {
        mCorrelator.touchRichMediaUpload(keys);
    }
    [[nodiscard]] auto activeRichMediaWaiters() const -> std::pair<bool, bool> {
        return mCorrelator.activeRichMediaWaiters();
    }
    [[nodiscard]] auto awaitEmojiDownload(v8::Isolate*,
                                          v8::Local<v8::Context>,
                                          std::string         emojiKey,
                                          const std::uint32_t timeoutMs = 15000) -> WaitHandle<std::string> {
        return mCorrelator.awaitEmojiDownload(std::move(emojiKey), timeoutMs);
    }
    [[nodiscard]] auto awaitPttTextTranslation(v8::Isolate*,
                                               v8::Local<v8::Context>,
                                               std::string         msgId,
                                               const std::uint32_t timeoutMs = 15000) -> WaitHandle<std::string> {
        return mCorrelator.awaitPttTextTranslation(std::move(msgId), timeoutMs);
    }
    [[nodiscard]] auto awaitQrCode(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 10000)
            -> WaitHandle<CloverNT::Nt::QrCodeInfo> {
        return mCorrelator.awaitQrCode(timeoutMs);
    }
    [[nodiscard]] auto awaitAddedSendMsgIf(v8::Isolate*,
                                           v8::Local<v8::Context>,
                                           const std::int32_t                                      chatType,
                                           std::string                                             peerUid,
                                           std::function<bool(const CloverNT::Nt::MessageRecord&)> predicate,
                                           const std::uint32_t                                     timeoutMs = 10000)
            -> WaitHandle<CloverNT::Nt::MessageRecord> {
        return mCorrelator.awaitAddedSendMsgIf(chatType, std::move(peerUid), std::move(predicate), timeoutMs);
    }
    [[nodiscard]] auto awaitGroupListUpdate(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupInfo>> {
        return mCorrelator.awaitGroupListUpdate(timeoutMs);
    }
    [[nodiscard]] auto awaitGroupDetailChange(v8::Isolate*,
                                              v8::Local<v8::Context>,
                                              const std::int64_t  groupId,
                                              const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<CloverNT::Nt::GroupInfo> {
        return mCorrelator.awaitGroupDetailChange(groupId, timeoutMs);
    }
    [[nodiscard]] auto awaitGroupShutUpList(v8::Isolate*,
                                            v8::Local<v8::Context>,
                                            const std::int64_t  groupId,
                                            const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupMemberInfo>> {
        return mCorrelator.awaitGroupShutUpList(groupId, timeoutMs);
    }
    [[nodiscard]] auto awaitGroupMemberSearch(v8::Isolate*,
                                              v8::Local<v8::Context>,
                                              std::string         sceneId,
                                              const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::GroupMemberInfo>> {
        return mCorrelator.awaitGroupMemberSearch(std::move(sceneId), timeoutMs);
    }
    [[nodiscard]] auto awaitBuddyReqChange(v8::Isolate*, v8::Local<v8::Context>, const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::FriendRequestInfo>> {
        return mCorrelator.awaitBuddyReqChange(timeoutMs);
    }
    [[nodiscard]] auto awaitDoubtBuddyReqChange(v8::Isolate*,
                                                v8::Local<v8::Context>,
                                                std::string         reqId,
                                                const std::uint32_t timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::FriendRequestInfo>> {
        return mCorrelator.awaitDoubtBuddyReqChange(std::move(reqId), timeoutMs);
    }
    [[nodiscard]] bool hasDoubtBuddyReqWaiter(const std::string_view reqId) const {
        return mCorrelator.hasDoubtBuddyReqWaiter(reqId);
    }
    [[nodiscard]] auto
    awaitSelfStatus(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::uint32_t timeoutMs = 5000)
            -> WaitHandle<CloverNT::Nt::UserStatusDetail> {
        ensureServiceListenersAttached(isolate, ctx);
        return mCorrelator.awaitSelfStatus(timeoutMs);
    }
    [[nodiscard]] auto awaitUserStatus(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       std::string                  uid,
                                       const std::uint32_t          timeoutMs = 5000)
            -> WaitHandle<CloverNT::Nt::UserStatusDetail> {
        ensureServiceListenersAttached(isolate, ctx);
        return mCorrelator.awaitUserStatus(std::move(uid), timeoutMs);
    }
    [[nodiscard]] auto awaitStrangerSearch(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           std::string                  contextId,
                                           const std::uint32_t          timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::SearchUserResult>> {
        ensureServiceListenersAttached(isolate, ctx);
        return mCorrelator.awaitStrangerSearch(std::move(contextId), timeoutMs);
    }
    [[nodiscard]] auto awaitGroupSearch(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        std::string                  keyword,
                                        const std::uint32_t          timeoutMs = 8000)
            -> WaitHandle<std::vector<CloverNT::Nt::SearchGroupResult>> {
        ensureServiceListenersAttached(isolate, ctx);
        return mCorrelator.awaitGroupSearch(std::move(keyword), timeoutMs);
    }
    [[nodiscard]] auto awaitLocalInfoSearch(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> ctx,
                                            const std::uint32_t          searchId,
                                            const std::int32_t           searchType,
                                            const std::uint32_t          timeoutMs = 8000) -> WaitHandle<std::string> {
        ensureServiceListenersAttached(isolate, ctx);
        return mCorrelator.awaitLocalInfoSearch(searchId, searchType, timeoutMs);
    }
    [[nodiscard]] bool hasLocalInfoSearchWaiters() const {
        return mCorrelator.hasLocalInfoSearchWaiters();
    }
    [[nodiscard]] bool hasLocalInfoSearchWaiter(const std::uint32_t searchId) const {
        return mCorrelator.hasLocalInfoSearchWaiter(searchId);
    }
    [[nodiscard]] auto awaitCollectionCreated(v8::Isolate*                 isolate,
                                              const v8::Local<v8::Context> ctx,
                                              const std::uint32_t timeoutMs = 8000) -> WaitHandle<std::string> {
        ensureServiceListenersAttached(isolate, ctx);
        return mCorrelator.awaitCollectionCreated(timeoutMs);
    }
    [[nodiscard]] auto awaitNumSettings(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        const std::uint32_t          timeoutMs = 3000) -> WaitHandle<void> {
        ensureServiceListenersAttached(isolate, ctx);
        return mCorrelator.awaitNumSettings(timeoutMs);
    }
    void updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
        mCorrelator.updateCachedNumSettings(patch);
    }
    [[nodiscard]] auto getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t> {
        return mCorrelator.getCachedNumSettings();
    }

    void settleGroupFileUpdate(const std::int32_t reqId, Expected<GroupFileBatchResult> outcome) {
        mCorrelator.settleGroupFileUpdate(reqId, std::move(outcome));
    }
    void settleGroupFileSearch(const std::int32_t                                 searchId,
                               Expected<std::vector<CloverNT::Nt::GroupFileInfo>> outcome) {
        mCorrelator.settleGroupFileSearch(searchId, std::move(outcome));
    }
    void fulfillGroupAnnouncements(const std::int64_t                                      groupId,
                                   const std::vector<CloverNT::Nt::GroupAnnouncementInfo>& list) {
        mCorrelator.fulfillGroupAnnouncements(groupId, list);
    }
    void settleRichMediaDownload(const std::span<const std::string> keys, Expected<std::string> outcome) {
        mCorrelator.settleRichMediaDownload(keys, std::move(outcome));
    }
    void settleRichMediaUpload(const std::span<const std::string> keys, Expected<UploadedRichMediaResult> outcome) {
        mCorrelator.settleRichMediaUpload(keys, std::move(outcome));
    }
    void settleEmojiDownload(const std::span<const std::string> keys, Expected<std::string> outcome) {
        mCorrelator.settleEmojiDownload(keys, std::move(outcome));
    }
    void settlePttTextTranslation(const std::string_view msgId, Expected<std::string> outcome) {
        mCorrelator.settlePttTextTranslation(msgId, std::move(outcome));
    }
    void settleQrCode(Expected<CloverNT::Nt::QrCodeInfo> outcome) {
        mCorrelator.settleQrCode(std::move(outcome));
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
    void fulfillUserStatus(const std::string_view uid, const CloverNT::Nt::UserStatusDetail& st) {
        mCorrelator.fulfillUserStatus(uid, st);
    }
    void fulfillStrangerSearch(const std::string_view                             contextId,
                               const std::vector<CloverNT::Nt::SearchUserResult>& list) {
        mCorrelator.fulfillStrangerSearch(contextId, list);
    }
    void settleGroupSearch(const std::string_view                                 keyword,
                           Expected<std::vector<CloverNT::Nt::SearchGroupResult>> outcome) {
        mCorrelator.settleGroupSearch(keyword, std::move(outcome));
    }
    void appendLocalInfoSearch(const std::uint32_t searchId, const std::int32_t resultType, nlohmann::json payload) {
        mCorrelator.appendLocalInfoSearch(searchId, resultType, std::move(payload));
    }
    void settleCollectionCreated(Expected<std::string> outcome) {
        mCorrelator.settleCollectionCreated(std::move(outcome));
    }
    void fulfillNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
        mCorrelator.fulfillNumSettings(patch);
    }

private:
    struct RegisteredKernelListener {
        Alka::Value service;
        std::string removeMethod;
        Alka::Value token;
    };

    bool registerKernelListener(v8::Isolate*           isolate,
                                v8::Local<v8::Context> ctx,
                                v8::Local<v8::Object>  svcObj,
                                std::string_view       addMethod,
                                std::string_view       removeMethod,
                                v8::Local<v8::Value>   proxy);

    KernelCallbackCorrelator&             mCorrelator;
    BoundedDedupRing                      mSentMsgSeen;
    BoundedDedupRing                      mRecallSeen;
    BoundedDedupRing                      mFileUploadSeen;
    BoundedDedupRing                      mGroupNotifySeen;
    BoundedDedupRing                      mFriendReqSeen;
    BoundedDedupRing                      mGroupMuteSeen;
    std::mutex                            mListenersMutex;
    std::vector<RegisteredKernelListener> mRegisteredListeners;
    std::atomic<bool>                     mAttached{false};
    std::atomic<bool>                     mProfileAttached{false};
    std::atomic<bool>                     mSearchAttached{false};
    std::atomic<bool>                     mCollectionAttached{false};
    std::atomic<bool>                     mSettingAttached{false};
    std::atomic<bool>                     mVasAttached{false};
};

} // namespace CloverNT::Core::Nt
