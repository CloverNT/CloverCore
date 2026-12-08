#pragma once
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/NtEvents.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Nt/Types.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::NtEngine {

struct NtEventRouterAccess {
    template <CloverNT::Event::Detail::IsEventTopic Topic>
    static auto publish(const Topic::Payload& payload) -> Expected<bool> {
        return CloverNT::Event::EventBus::emit<Topic>(payload, CloverNT::Event::KernelPublishToken{});
    }

    template <CloverNT::Event::Detail::IsEventTopic Topic>
    static auto publishMutable(Topic::Payload& payload) -> Expected<bool> {
        return CloverNT::Event::EventBus::emit<Topic>(payload, CloverNT::Event::KernelPublishToken{});
    }
};

struct UploadedRichMediaResult {
    std::int32_t              errCode{};
    std::string               errMsg;
    std::string               fileId;
    std::string               filePath;
    std::int64_t              totalSize{};
    std::vector<std::uint8_t> clientMsg;
};

struct GroupFileBatchResult {
    Nt::GroupFileListResult                      items;
    bool                                         isEnd{true};
    std::int32_t                                 nextIndex{0};
    std::unordered_map<std::string, std::string> fileModelIds;
};

[[nodiscard]] auto parseUserStatusV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> Nt::UserStatusDetail;
[[nodiscard]] auto parseGroupObject(v8::Isolate*           isolate,
                                    v8::Local<v8::Context> ctx,
                                    v8::Local<v8::Object>  obj,
                                    bool*                  outHasRole = nullptr) -> Nt::GroupInfo;
[[nodiscard]] auto parseGroupBulletinFeed(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> f)
        -> Nt::GroupAnnouncementInfo;
[[nodiscard]] auto parseUserVasInfoV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> Nt::UserVasInfo;
[[nodiscard]] auto parseSkinThemeInfoV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> Nt::SkinThemeInfo;
[[nodiscard]] auto parseGroupUpgradeQuotasV8(v8::Isolate*           isolate,
                                             v8::Local<v8::Context> ctx,
                                             v8::Local<v8::Object>  obj) -> Nt::GroupUpgradeQuotaInfo;

class NtEventRouter {
public:
    static auto instance() noexcept -> NtEventRouter&;

    void attachToSession(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> sessionObj);
    void ensureServiceListenersAttached(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void reset() noexcept;

    [[nodiscard]] auto awaitGroupFileList(v8::Isolate*           isolate,
                                          v8::Local<v8::Context> ctx,
                                          std::int32_t           reqId,
                                          std::uint32_t timeoutMs = 8000) -> Async::Future<GroupFileBatchResult>;
    void               cancelGroupFileList(std::int32_t reqId, Error err);

    [[nodiscard]] auto awaitGroupFileSearch(v8::Isolate*           isolate,
                                            v8::Local<v8::Context> ctx,
                                            std::int32_t           searchId,
                                            std::uint32_t          timeoutMs = 8000)
            -> Async::Future<std::vector<Nt::GroupFileInfo>>;

    [[nodiscard]] auto awaitGroupAnnouncements(v8::Isolate*           isolate,
                                               v8::Local<v8::Context> ctx,
                                               std::int64_t           groupId,
                                               std::uint32_t          timeoutMs = 8000)
            -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>>;
    void cancelGroupAnnouncements(std::int64_t groupId, const Error& err);

    [[nodiscard]] auto awaitRichMediaDownload(v8::Isolate*           isolate,
                                              v8::Local<v8::Context> ctx,
                                              std::string            msgId,
                                              std::string            elementId,
                                              std::uint32_t          timeoutMs = 30000) -> Async::Future<std::string>;
    void               cancelRichMediaDownload(std::string_view msgId, std::string_view elementId, const Error& err);

    [[nodiscard]] auto awaitRichMediaUpload(v8::Isolate*           isolate,
                                            v8::Local<v8::Context> ctx,
                                            const std::string&     transferKey,
                                            std::uint32_t timeoutMs = 30000) -> Async::Future<UploadedRichMediaResult>;
    void               cancelRichMediaUpload(std::string_view transferKey, const Error& err);

    [[nodiscard]] auto awaitEmojiDownload(v8::Isolate*           isolate,
                                          v8::Local<v8::Context> ctx,
                                          std::string            emojiKey,
                                          std::uint32_t          timeoutMs = 15000) -> Async::Future<std::string>;
    void               cancelEmojiDownload(std::string_view emojiKey, const Error& err);

    [[nodiscard]] auto awaitPttTextTranslation(v8::Isolate*           isolate,
                                               v8::Local<v8::Context> ctx,
                                               std::string            msgId,
                                               std::uint32_t          timeoutMs = 15000) -> Async::Future<std::string>;
    void               cancelPttTextTranslation(std::string_view msgId, const Error& err);

    [[nodiscard]] auto awaitQrCode(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::uint32_t timeoutMs = 10000)
            -> Async::Future<Nt::QrCodeInfo>;
    void cancelQrCode(const Error& err);

    [[nodiscard]] auto awaitAddedSendMsg(v8::Isolate*           isolate,
                                         v8::Local<v8::Context> ctx,
                                         std::int32_t           chatType,
                                         std::string            peerUid,
                                         std::uint32_t          timeoutMs = 10000) -> Async::Future<Nt::MessageRecord>;
    void               cancelAddedSendMsg(std::int32_t chatType, std::string_view peerUid, const Error& err);

    [[nodiscard]] auto
         awaitGroupListUpdate(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::uint32_t timeoutMs = 8000)
                 -> Async::Future<std::vector<Nt::GroupInfo>>;
    void cancelGroupListUpdate(const Error& err);

    [[nodiscard]] auto awaitGroupDetailChange(v8::Isolate*           isolate,
                                              v8::Local<v8::Context> ctx,
                                              std::int64_t           groupId,
                                              std::uint32_t          timeoutMs = 8000) -> Async::Future<Nt::GroupInfo>;
    void               cancelGroupDetailChange(std::int64_t groupId, const Error& err);

    [[nodiscard]] auto awaitGroupShutUpList(v8::Isolate*           isolate,
                                            v8::Local<v8::Context> ctx,
                                            std::int64_t           groupId,
                                            std::uint32_t          timeoutMs = 8000)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>>;
    void cancelGroupShutUpList(std::int64_t groupId, const Error& err);

    [[nodiscard]] auto awaitGroupMemberSearch(v8::Isolate*           isolate,
                                              v8::Local<v8::Context> ctx,
                                              std::string            sceneId,
                                              std::uint32_t          timeoutMs = 8000)
            -> Async::Future<std::vector<Nt::GroupMemberInfo>>;
    void cancelGroupMemberSearch(std::string_view sceneId, const Error& err);

    [[nodiscard]] auto
         awaitBuddyReqChange(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::uint32_t timeoutMs = 8000)
                 -> Async::Future<std::vector<Nt::FriendRequestInfo>>;
    void cancelBuddyReqChange(const Error& err);

    [[nodiscard]] auto awaitDoubtBuddyReqChange(v8::Isolate*           isolate,
                                                v8::Local<v8::Context> ctx,
                                                std::string            reqId,
                                                std::uint32_t          timeoutMs = 8000)
            -> Async::Future<std::vector<Nt::FriendRequestInfo>>;
    void cancelDoubtBuddyReqChange(std::string_view reqId, const Error& err);

    [[nodiscard]] auto awaitSelfStatus(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::uint32_t timeoutMs = 5000)
            -> Async::Future<Nt::UserStatusDetail>;
    void cancelSelfStatus(const Error& err);

    [[nodiscard]] auto
    awaitUserStatus(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::string uid, std::uint32_t timeoutMs = 5000)
            -> Async::Future<Nt::UserStatusDetail>;
    void cancelUserStatus(std::string_view uid, const Error& err);

    [[nodiscard]] auto awaitStrangerSearch(v8::Isolate*           isolate,
                                           v8::Local<v8::Context> ctx,
                                           std::string            contextId,
                                           std::uint32_t          timeoutMs = 8000)
            -> Async::Future<std::vector<Nt::SearchUserResult>>;
    void cancelStrangerSearch(std::string_view contextId, const Error& err);

    [[nodiscard]] auto
         awaitGroupSearch(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::uint32_t timeoutMs = 8000)
                 -> Async::Future<std::vector<Nt::SearchGroupResult>>;
    void cancelGroupSearch(const Error& err);

    [[nodiscard]] auto awaitLocalInfoSearch(v8::Isolate*           isolate,
                                            v8::Local<v8::Context> ctx,
                                            std::uint32_t          timeoutMs = 8000) -> Async::Future<std::string>;
    void               cancelLocalInfoSearch(const Error& err);

    [[nodiscard]] auto awaitCollectionCreated(v8::Isolate*           isolate,
                                              v8::Local<v8::Context> ctx,
                                              std::uint32_t          timeoutMs = 8000) -> Async::Future<std::string>;
    void               cancelCollectionCreated(const Error& err);

    [[nodiscard]] auto awaitNumSettings(v8::Isolate*           isolate,
                                        v8::Local<v8::Context> ctx,
                                        std::uint32_t          timeoutMs = 3000) -> Async::Future<void>;
    void               updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch);
    [[nodiscard]] auto getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t>;

    void fulfillGroupFileUpdate(std::int32_t reqId, GroupFileBatchResult batch);
    void rejectGroupFileUpdate(std::int32_t reqId, std::int32_t retCode, std::string_view errMsg);
    void fulfillGroupFileSearch(std::int32_t searchId, std::vector<Nt::GroupFileInfo> files);
    void fulfillGroupAnnouncements(std::int64_t groupId, std::vector<Nt::GroupAnnouncementInfo> list);
    void fulfillRichMediaDownload(std::span<const std::string> keys, std::string filePath);
    void rejectRichMediaDownload(std::span<const std::string> keys, std::int64_t errCode, std::string_view errMsg);
    void fulfillRichMediaUpload(std::span<const std::string> keys, const UploadedRichMediaResult& result);
    void fulfillEmojiDownload(std::span<const std::string> keys, std::string filePath);
    void rejectEmojiDownload(std::span<const std::string> keys, std::int32_t errCode, std::string_view errMsg);
    void fulfillPttTextTranslation(std::string_view msgId, std::string text);
    void rejectPttTextTranslation(std::string_view msgId, std::string_view errMsg);
    void fulfillQrCode(const Nt::QrCodeInfo& info);
    void fulfillAddedSendMsg(const Nt::MessageRecord& rec);
    void fulfillGroupListUpdate(const std::vector<Nt::GroupInfo>& list);
    void fulfillGroupDetailChange(const Nt::GroupInfo& info);
    void fulfillGroupShutUpList(std::int64_t groupId, const std::vector<Nt::GroupMemberInfo>& list);
    void fulfillGroupMemberSearch(std::string_view sceneId, std::vector<Nt::GroupMemberInfo> list);
    void fulfillBuddyReqChange(const std::vector<Nt::FriendRequestInfo>& pending);
    void fulfillDoubtBuddyReqChange(std::string_view reqId, const std::vector<Nt::FriendRequestInfo>& list);
    void fulfillSelfStatus(const Nt::UserStatusDetail& st);
    void fulfillUserStatus(std::string_view uid, const Nt::UserStatusDetail& st);
    void fulfillStrangerSearch(std::string_view contextId, std::vector<Nt::SearchUserResult> list);
    void fulfillGroupSearch(std::vector<Nt::SearchGroupResult> list);
    void fulfillLocalInfoSearch(std::string json);
    void fulfillCollectionCreated(std::string cid);
    void fulfillNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch);

private:
    NtEventRouter() = default;

    mutable std::mutex                                                     mWaitMutex;
    std::unordered_map<std::int32_t, Async::Promise<GroupFileBatchResult>> mGroupFileWaiters;
    std::unordered_map<std::int32_t, std::vector<Async::Promise<std::vector<Nt::GroupFileInfo>>>>
            mGroupFileSearchWaiters;
    std::unordered_map<std::int64_t, std::vector<Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>>>
                                                                                                    mBulletinWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::string>>>                       mDownloadWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<UploadedRichMediaResult>>>           mUploadWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::string>>>                       mEmojiWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::string>>>                       mPttWaiters;
    std::vector<Async::Promise<Nt::QrCodeInfo>>                                                     mQrWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<Nt::MessageRecord>>>                 mAddSendMsgWaiters;
    std::vector<Async::Promise<std::vector<Nt::GroupInfo>>>                                         mGroupListWaiters;
    std::unordered_map<std::int64_t, std::vector<Async::Promise<Nt::GroupInfo>>>                    mGroupDetailWaiters;
    std::unordered_map<std::int64_t, std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>>> mGroupShutUpWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>>>
                                                                    mGroupMemberSearchWaiters;
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> mBuddyReqWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>>>
                                                                                       mDoubtBuddyReqWaiters;
    std::vector<Async::Promise<Nt::UserStatusDetail>>                                  mSelfStatusWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<Nt::UserStatusDetail>>> mUserStatusWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::vector<Nt::SearchUserResult>>>>
                                                                    mStrangerSearchWaiters;
    std::vector<Async::Promise<std::vector<Nt::SearchGroupResult>>> mGroupSearchWaiters;
    std::vector<Async::Promise<std::string>>                        mLocalInfoSearchWaiters;
    std::vector<Async::Promise<std::string>>                        mCollectionCreateWaiters;
    std::vector<Async::Promise<>>                                   mNumSettingWaiters;
    std::unordered_map<std::int32_t, std::int32_t>                  mCachedNumSettings;
    bool                                                            mAttached{false};
    bool                                                            mProfileAttached{false};
    bool                                                            mSearchAttached{false};
    bool                                                            mCollectionAttached{false};
    bool                                                            mSettingAttached{false};
    bool                                                            mVasAttached{false};
};

} // namespace CloverNT::Core::NtEngine
