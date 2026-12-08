#include <CloverNT/Core/Nt/Session/NtEventRouterInternal.hpp>

namespace CloverNT::Core::NtEngine {

using namespace RouterDetail;

auto NtEventRouter::awaitGroupFileList(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       const std::int32_t           reqId,
                                       const std::uint32_t          timeoutMs) -> Async::Future<GroupFileBatchResult> {
    Async::Promise<GroupFileBatchResult> p;
    auto                                 fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupFileWaiters[reqId] = std::move(p);
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, reqId] {
        std::optional<Async::Promise<GroupFileBatchResult>> expired;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mGroupFileWaiters.find(reqId); it != mGroupFileWaiters.end()) {
                expired = std::move(it->second);
                mGroupFileWaiters.erase(it);
            }
        }
        if (expired) {
            expired->reject(makeError(
                    ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onGroupFileInfoUpdate"));
        }
    });
    return fut;
}

void NtEventRouter::cancelGroupFileList(const std::int32_t reqId, Error err) {
    std::optional<Async::Promise<GroupFileBatchResult>> waiter;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupFileWaiters.find(reqId); it != mGroupFileWaiters.end()) {
            waiter = std::move(it->second);
            mGroupFileWaiters.erase(it);
        }
    }
    if (waiter) {
        waiter->reject(std::move(err));
    }
}

void NtEventRouter::fulfillGroupFileUpdate(const std::int32_t reqId, GroupFileBatchResult batch) {
    std::optional<Async::Promise<GroupFileBatchResult>> done;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupFileWaiters.find(reqId); it != mGroupFileWaiters.end()) {
            done = std::move(it->second);
            mGroupFileWaiters.erase(it);
        }
    }
    if (done) {
        done->resolve(std::move(batch));
    }
}

void NtEventRouter::rejectGroupFileUpdate(const std::int32_t     reqId,
                                          const std::int32_t     retCode,
                                          const std::string_view errMsg) {
    cancelGroupFileList(reqId,
                        makeError(ErrorCategory::General,
                                  CommonErrorCode::OperationFailed,
                                  std::format("getGroupFileList failed (retCode={}): {}", retCode, errMsg)));
}

auto NtEventRouter::awaitGroupFileSearch(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::int32_t           searchId,
                                         const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupFileInfo>> {
    Async::Promise<std::vector<Nt::GroupFileInfo>> p;
    auto                                           fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupFileSearchWaiters[searchId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, searchId] {
        std::vector<Async::Promise<std::vector<Nt::GroupFileInfo>>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mGroupFileSearchWaiters.find(searchId); it != mGroupFileSearchWaiters.end()) {
                waiters = std::move(it->second);
                mGroupFileSearchWaiters.erase(it);
            }
        }
        for (auto& w: waiters) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::Timeout,
                               "Timed out waiting for onSearchGroupFileInfoUpdate"));
        }
    });
    return fut;
}

void NtEventRouter::fulfillGroupFileSearch(const std::int32_t searchId, std::vector<Nt::GroupFileInfo> files) {
    std::vector<Async::Promise<std::vector<Nt::GroupFileInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupFileSearchWaiters.find(searchId); it != mGroupFileSearchWaiters.end()) {
            waiters = std::move(it->second);
            mGroupFileSearchWaiters.erase(it);
        } else if (searchId < 0 && mGroupFileSearchWaiters.size() == 1) {
            const auto singleIt = mGroupFileSearchWaiters.begin();
            waiters             = std::move(singleIt->second);
            mGroupFileSearchWaiters.erase(singleIt);
        }
    }
    for (auto& w: waiters) {
        w.resolve(files);
    }
}

auto NtEventRouter::awaitGroupAnnouncements(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> ctx,
                                            const std::int64_t           groupId,
                                            const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>> {
    Async::Promise<std::vector<Nt::GroupAnnouncementInfo>> p;
    auto                                                   fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mBulletinWaiters[groupId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, groupId] {
        cancelGroupAnnouncements(groupId,
                                 makeError(ErrorCategory::General,
                                           CommonErrorCode::Timeout,
                                           "Timed out waiting for onGetGroupBulletinListResult"));
    });
    return fut;
}

void NtEventRouter::cancelGroupAnnouncements(const std::int64_t groupId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mBulletinWaiters.find(groupId); it != mBulletinWaiters.end()) {
            waiters = std::move(it->second);
            mBulletinWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupAnnouncements(const std::int64_t groupId, std::vector<Nt::GroupAnnouncementInfo> list) {
    std::vector<Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mBulletinWaiters.find(groupId); it != mBulletinWaiters.end()) {
            waiters = std::move(it->second);
            mBulletinWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitRichMediaDownload(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           std::string                  msgId,
                                           std::string                  elementId,
                                           const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    const std::string           key = elementId.empty() ? msgId : std::format("{}:{}", msgId, elementId);
    {
        std::lock_guard lock(mWaitMutex);
        mDownloadWaiters[key].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, key] {
        std::vector<Async::Promise<std::string>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            if (const auto it = mDownloadWaiters.find(key); it != mDownloadWaiters.end()) {
                waiters = std::move(it->second);
                mDownloadWaiters.erase(it);
            }
        }
        for (auto& w: waiters) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::Timeout,
                               "Timed out waiting for onRichMediaDownloadComplete"));
        }
    });
    return fut;
}

void NtEventRouter::cancelRichMediaDownload(const std::string_view msgId,
                                            const std::string_view elementId,
                                            const Error&           err) {
    const std::string key = elementId.empty() ? std::string{msgId} : std::format("{}:{}", msgId, elementId);
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mDownloadWaiters.find(key); it != mDownloadWaiters.end()) {
            waiters = std::move(it->second);
            mDownloadWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillRichMediaDownload(const std::span<const std::string> keys, std::string filePath) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mDownloadWaiters.find(k); it != mDownloadWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mDownloadWaiters.erase(it);
            }
        }
    }
    for (auto& w: waiters) {
        if (filePath.empty()) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "onRichMediaDownloadComplete returned empty filePath"));
        } else {
            w.resolve(filePath);
        }
    }
}

void NtEventRouter::rejectRichMediaDownload(const std::span<const std::string> keys,
                                            const std::int64_t                 errCode,
                                            const std::string_view             errMsg) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mDownloadWaiters.find(k); it != mDownloadWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mDownloadWaiters.erase(it);
            }
        }
    }
    const auto err = makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               std::format("RichMedia download failed (code={}): {}", errCode, errMsg));
    for (auto& w: waiters) {
        w.reject(err);
    }
}

auto NtEventRouter::awaitRichMediaUpload(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::string&           transferKey,
                                         const std::uint32_t timeoutMs) -> Async::Future<UploadedRichMediaResult> {
    Async::Promise<UploadedRichMediaResult> p;
    auto                                    fut     = p.getFuture();
    const auto                              normKey = normalizePathKey(transferKey);
    {
        std::lock_guard lock(mWaitMutex);
        mUploadWaiters[normKey].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, normKey] {
        cancelRichMediaUpload(normKey,
                              makeError(ErrorCategory::General,
                                        CommonErrorCode::Timeout,
                                        "Timed out waiting for onRichMediaUploadComplete"));
    });
    return fut;
}

void NtEventRouter::cancelRichMediaUpload(const std::string_view transferKey, const Error& err) {
    const auto                                           normKey = normalizePathKey(transferKey);
    std::vector<Async::Promise<UploadedRichMediaResult>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mUploadWaiters.find(normKey); it != mUploadWaiters.end()) {
            waiters = std::move(it->second);
            mUploadWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillRichMediaUpload(const std::span<const std::string> keys,
                                           const UploadedRichMediaResult&     result) {
    std::vector<Async::Promise<UploadedRichMediaResult>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mUploadWaiters.find(k); it != mUploadWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mUploadWaiters.erase(it);
            }
        }
    }
    for (auto& w: waiters) {
        if (result.errCode != 0) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               std::format("RichMedia upload failed (code={}): {}", result.errCode, result.errMsg)));
        } else {
            w.resolve(result);
        }
    }
}

auto NtEventRouter::awaitEmojiDownload(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       std::string                  emojiKey,
                                       const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mEmojiWaiters[emojiKey].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, emojiKey] {
        cancelEmojiDownload(emojiKey,
                            makeError(ErrorCategory::General,
                                      CommonErrorCode::Timeout,
                                      "Timed out waiting for onEmojiDownloadComplete"));
    });
    return fut;
}

void NtEventRouter::cancelEmojiDownload(const std::string_view emojiKey, const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mEmojiWaiters.find(std::string{emojiKey}); it != mEmojiWaiters.end()) {
            waiters = std::move(it->second);
            mEmojiWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillEmojiDownload(const std::span<const std::string> keys, std::string filePath) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mEmojiWaiters.find(k); it != mEmojiWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mEmojiWaiters.erase(it);
            }
        }
    }
    for (auto& w: waiters) {
        if (filePath.empty()) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "Emoji download completed with empty path"));
        } else {
            w.resolve(filePath);
        }
    }
}

void NtEventRouter::rejectEmojiDownload(const std::span<const std::string> keys,
                                        const std::int32_t                 errCode,
                                        const std::string_view             errMsg) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& k: keys) {
            if (const auto it = mEmojiWaiters.find(k); it != mEmojiWaiters.end()) {
                for (auto& w: it->second)
                    waiters.push_back(std::move(w));
                mEmojiWaiters.erase(it);
            }
        }
    }
    const auto err = makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               std::format("Emoji download failed (code={}): {}", errCode, errMsg));
    for (auto& w: waiters) {
        w.reject(err);
    }
}

auto NtEventRouter::awaitPttTextTranslation(v8::Isolate*                 isolate,
                                            const v8::Local<v8::Context> ctx,
                                            std::string                  msgId,
                                            const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mPttWaiters[msgId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, msgId] {
        cancelPttTextTranslation(
                msgId,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for PTT translation"));
    });
    return fut;
}

void NtEventRouter::cancelPttTextTranslation(const std::string_view msgId, const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mPttWaiters.find(std::string{msgId}); it != mPttWaiters.end()) {
            waiters = std::move(it->second);
            mPttWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillPttTextTranslation(const std::string_view msgId, std::string text) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mPttWaiters.find(std::string{msgId}); it != mPttWaiters.end()) {
            waiters = std::move(it->second);
            mPttWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(text);
    }
}

void NtEventRouter::rejectPttTextTranslation(const std::string_view msgId, const std::string_view errMsg) {
    cancelPttTextTranslation(msgId,
                             makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, std::string{errMsg}));
}

auto NtEventRouter::awaitQrCode(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::uint32_t timeoutMs)
        -> Async::Future<Nt::QrCodeInfo> {
    Async::Promise<Nt::QrCodeInfo> p;
    auto                           fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mQrWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        cancelQrCode(
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for QR code picture"));
    });
    return fut;
}

void NtEventRouter::cancelQrCode(const Error& err) {
    std::vector<Async::Promise<Nt::QrCodeInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mQrWaiters);
        mQrWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillQrCode(const Nt::QrCodeInfo& info) {
    std::vector<Async::Promise<Nt::QrCodeInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mQrWaiters);
        mQrWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(info);
    }
}

auto NtEventRouter::awaitAddedSendMsg(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> ctx,
                                      const std::int32_t           chatType,
                                      std::string                  peerUid,
                                      const std::uint32_t          timeoutMs) -> Async::Future<Nt::MessageRecord> {
    Async::Promise<Nt::MessageRecord> p;
    auto                              fut = p.getFuture();
    {
        const auto      key = std::format("{}:{}", chatType, peerUid);
        std::lock_guard lock(mWaitMutex);
        mAddSendMsgWaiters[key].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, chatType, peerUid] {
        cancelAddedSendMsg(
                chatType,
                peerUid,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onAddSendMsg"));
    });
    return fut;
}

void NtEventRouter::cancelAddedSendMsg(const std::int32_t chatType, const std::string_view peerUid, const Error& err) {
    std::vector<Async::Promise<Nt::MessageRecord>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mAddSendMsgWaiters.find(std::format("{}:{}", chatType, peerUid));
            it != mAddSendMsgWaiters.end()) {
            waiters = std::move(it->second);
            mAddSendMsgWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillAddedSendMsg(const Nt::MessageRecord& rec) {
    std::optional<Async::Promise<Nt::MessageRecord>> waiter;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mAddSendMsgWaiters.find(std::format("{}:{}", rec.chatType, rec.peerUid));
            it != mAddSendMsgWaiters.end() && !it->second.empty()) {
            waiter = std::move(it->second.front());
            it->second.erase(it->second.begin());
            if (it->second.empty()) {
                mAddSendMsgWaiters.erase(it);
            }
        }
    }
    if (waiter) {
        waiter->resolve(rec);
    }
}

auto NtEventRouter::awaitGroupListUpdate(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::uint32_t timeoutMs) -> Async::Future<std::vector<Nt::GroupInfo>> {
    Async::Promise<std::vector<Nt::GroupInfo>> p;
    auto                                       fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupListWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        cancelGroupListUpdate(
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onGroupListUpdate"));
    });
    return fut;
}

void NtEventRouter::cancelGroupListUpdate(const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupListWaiters);
        mGroupListWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupListUpdate(const std::vector<Nt::GroupInfo>& list) {
    std::vector<Async::Promise<std::vector<Nt::GroupInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupListWaiters);
        mGroupListWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitGroupDetailChange(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const std::int64_t           groupId,
                                           const std::uint32_t          timeoutMs) -> Async::Future<Nt::GroupInfo> {
    Async::Promise<Nt::GroupInfo> p;
    auto                          fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupDetailWaiters[groupId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, groupId] {
        cancelGroupDetailChange(groupId,
                                makeError(ErrorCategory::General,
                                          CommonErrorCode::Timeout,
                                          "Timed out waiting for onGroupDetailInfoChange"));
    });
    return fut;
}

void NtEventRouter::cancelGroupDetailChange(const std::int64_t groupId, const Error& err) {
    std::vector<Async::Promise<Nt::GroupInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupDetailWaiters.find(groupId); it != mGroupDetailWaiters.end()) {
            waiters = std::move(it->second);
            mGroupDetailWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupDetailChange(const Nt::GroupInfo& info) {
    std::vector<Async::Promise<Nt::GroupInfo>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupDetailWaiters.find(info.groupId); it != mGroupDetailWaiters.end()) {
            waiters = std::move(it->second);
            mGroupDetailWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(info);
    }
}

auto NtEventRouter::awaitGroupShutUpList(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::int64_t           groupId,
                                         const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    Async::Promise<std::vector<Nt::GroupMemberInfo>> p;
    auto                                             fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupShutUpWaiters[groupId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, groupId] {
        cancelGroupShutUpList(groupId,
                              makeError(ErrorCategory::General,
                                        CommonErrorCode::Timeout,
                                        "Timed out waiting for onShutUpMemberListChanged"));
    });
    return fut;
}

void NtEventRouter::cancelGroupShutUpList(const std::int64_t groupId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupShutUpWaiters.find(groupId); it != mGroupShutUpWaiters.end()) {
            waiters = std::move(it->second);
            mGroupShutUpWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupShutUpList(const std::int64_t groupId, const std::vector<Nt::GroupMemberInfo>& list) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupShutUpWaiters.find(groupId); it != mGroupShutUpWaiters.end()) {
            waiters = std::move(it->second);
            mGroupShutUpWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitGroupMemberSearch(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           std::string                  sceneId,
                                           const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::GroupMemberInfo>> {
    Async::Promise<std::vector<Nt::GroupMemberInfo>> p;
    auto                                             fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupMemberSearchWaiters[sceneId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, sceneId] {
        cancelGroupMemberSearch(sceneId,
                                makeError(ErrorCategory::General,
                                          CommonErrorCode::Timeout,
                                          "Timed out waiting for onSearchMemberChange"));
    });
    return fut;
}

void NtEventRouter::cancelGroupMemberSearch(const std::string_view sceneId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupMemberSearchWaiters.find(std::string{sceneId});
            it != mGroupMemberSearchWaiters.end()) {
            waiters = std::move(it->second);
            mGroupMemberSearchWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupMemberSearch(const std::string_view sceneId, std::vector<Nt::GroupMemberInfo> list) {
    std::vector<Async::Promise<std::vector<Nt::GroupMemberInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mGroupMemberSearchWaiters.find(std::string{sceneId});
            it != mGroupMemberSearchWaiters.end()) {
            waiters = std::move(it->second);
            mGroupMemberSearchWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitBuddyReqChange(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    Async::Promise<std::vector<Nt::FriendRequestInfo>> p;
    auto                                               fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mBuddyReqWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        cancelBuddyReqChange(
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onBuddyReqChange"));
    });
    return fut;
}

void NtEventRouter::cancelBuddyReqChange(const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mBuddyReqWaiters);
        mBuddyReqWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillBuddyReqChange(const std::vector<Nt::FriendRequestInfo>& pending) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mBuddyReqWaiters);
        mBuddyReqWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(pending);
    }
}

auto NtEventRouter::awaitDoubtBuddyReqChange(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             std::string                  reqId,
                                             const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    Async::Promise<std::vector<Nt::FriendRequestInfo>> p;
    auto                                               fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mDoubtBuddyReqWaiters[reqId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, reqId] {
        cancelDoubtBuddyReqChange(reqId,
                                  makeError(ErrorCategory::General,
                                            CommonErrorCode::Timeout,
                                            "Timed out waiting for onDoubtBuddyReqChange"));
    });
    return fut;
}

void NtEventRouter::cancelDoubtBuddyReqChange(const std::string_view reqId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mDoubtBuddyReqWaiters.find(std::string{reqId}); it != mDoubtBuddyReqWaiters.end()) {
            waiters = std::move(it->second);
            mDoubtBuddyReqWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillDoubtBuddyReqChange(const std::string_view                    reqId,
                                               const std::vector<Nt::FriendRequestInfo>& list) {
    std::vector<Async::Promise<std::vector<Nt::FriendRequestInfo>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mDoubtBuddyReqWaiters.find(std::string{reqId}); it != mDoubtBuddyReqWaiters.end()) {
            waiters = std::move(it->second);
            mDoubtBuddyReqWaiters.erase(it);
        } else if (reqId.empty() && mDoubtBuddyReqWaiters.size() == 1) {
            const auto singleIt = mDoubtBuddyReqWaiters.begin();
            waiters             = std::move(singleIt->second);
            mDoubtBuddyReqWaiters.erase(singleIt);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitSelfStatus(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> ctx,
                                    const std::uint32_t          timeoutMs) -> Async::Future<Nt::UserStatusDetail> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<Nt::UserStatusDetail> p;
    auto                                 fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mSelfStatusWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        cancelSelfStatus(makeError(
                ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSelfStatusChanged"));
    });
    return fut;
}

void NtEventRouter::cancelSelfStatus(const Error& err) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mSelfStatusWaiters);
        mSelfStatusWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillSelfStatus(const Nt::UserStatusDetail& st) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mSelfStatusWaiters);
        mSelfStatusWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(st);
    }
}

auto NtEventRouter::awaitUserStatus(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> ctx,
                                    std::string                  uid,
                                    const std::uint32_t          timeoutMs) -> Async::Future<Nt::UserStatusDetail> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<Nt::UserStatusDetail> p;
    auto                                 fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mUserStatusWaiters[uid].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, uid] {
        cancelUserStatus(
                uid,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onStatusUpdate"));
    });
    return fut;
}

void NtEventRouter::cancelUserStatus(const std::string_view uid, const Error& err) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mUserStatusWaiters.find(std::string{uid}); it != mUserStatusWaiters.end()) {
            waiters = std::move(it->second);
            mUserStatusWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillUserStatus(const std::string_view uid, const Nt::UserStatusDetail& st) {
    std::vector<Async::Promise<Nt::UserStatusDetail>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mUserStatusWaiters.find(std::string{uid}); it != mUserStatusWaiters.end()) {
            waiters = std::move(it->second);
            mUserStatusWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.resolve(st);
    }
}

auto NtEventRouter::awaitStrangerSearch(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        std::string                  contextId,
                                        const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::SearchUserResult>> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::vector<Nt::SearchUserResult>> p;
    auto                                              fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mStrangerSearchWaiters[contextId].push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this, contextId] {
        cancelStrangerSearch(
                contextId,
                makeError(ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSearchResult"));
    });
    return fut;
}

void NtEventRouter::cancelStrangerSearch(const std::string_view contextId, const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::SearchUserResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mStrangerSearchWaiters.find(std::string{contextId}); it != mStrangerSearchWaiters.end()) {
            waiters = std::move(it->second);
            mStrangerSearchWaiters.erase(it);
        }
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillStrangerSearch(const std::string_view contextId, std::vector<Nt::SearchUserResult> list) {
    std::vector<Async::Promise<std::vector<Nt::SearchUserResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        if (const auto it = mStrangerSearchWaiters.find(std::string{contextId}); it != mStrangerSearchWaiters.end()) {
            waiters = std::move(it->second);
            mStrangerSearchWaiters.erase(it);
        } else if (mStrangerSearchWaiters.size() == 1) {
            const auto singleIt = mStrangerSearchWaiters.begin();
            waiters             = std::move(singleIt->second);
            mStrangerSearchWaiters.erase(singleIt);
        }
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitGroupSearch(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const std::uint32_t          timeoutMs)
        -> Async::Future<std::vector<Nt::SearchGroupResult>> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::vector<Nt::SearchGroupResult>> p;
    auto                                               fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mGroupSearchWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        cancelGroupSearch(makeError(
                ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSearchGroupResult"));
    });
    return fut;
}

void NtEventRouter::cancelGroupSearch(const Error& err) {
    std::vector<Async::Promise<std::vector<Nt::SearchGroupResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupSearchWaiters);
        mGroupSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillGroupSearch(std::vector<Nt::SearchGroupResult> list) {
    std::vector<Async::Promise<std::vector<Nt::SearchGroupResult>>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mGroupSearchWaiters);
        mGroupSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(list);
    }
}

auto NtEventRouter::awaitLocalInfoSearch(v8::Isolate*                 isolate,
                                         const v8::Local<v8::Context> ctx,
                                         const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mLocalInfoSearchWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        cancelLocalInfoSearch(makeError(
                ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSearchLocalInfoResult"));
    });
    return fut;
}

void NtEventRouter::cancelLocalInfoSearch(const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mLocalInfoSearchWaiters);
        mLocalInfoSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillLocalInfoSearch(std::string json) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mLocalInfoSearchWaiters);
        mLocalInfoSearchWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve(json);
    }
}

auto NtEventRouter::awaitCollectionCreated(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const std::uint32_t          timeoutMs) -> Async::Future<std::string> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<std::string> p;
    auto                        fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mCollectionCreateWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        cancelCollectionCreated(makeError(ErrorCategory::General,
                                          CommonErrorCode::Timeout,
                                          "Timed out waiting for onCreateNewCollectionItemSuccess"));
    });
    return fut;
}

void NtEventRouter::cancelCollectionCreated(const Error& err) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mCollectionCreateWaiters);
        mCollectionCreateWaiters.clear();
    }
    for (auto& w: waiters) {
        w.reject(err);
    }
}

void NtEventRouter::fulfillCollectionCreated(std::string cid) {
    std::vector<Async::Promise<std::string>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        waiters = std::move(mCollectionCreateWaiters);
        mCollectionCreateWaiters.clear();
    }
    for (auto& w: waiters) {
        if (cid.empty()) {
            w.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "onCreateNewCollectionItemSuccess returned empty cid"));
        } else {
            w.resolve(cid);
        }
    }
}

auto NtEventRouter::awaitNumSettings(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const std::uint32_t          timeoutMs) -> Async::Future<void> {
    ensureServiceListenersAttached(isolate, ctx);
    Async::Promise<> p;
    auto             fut = p.getFuture();
    {
        std::lock_guard lock(mWaitMutex);
        mNumSettingWaiters.push_back(std::move(p));
    }
    scheduleJsTimeout(isolate, ctx, timeoutMs, [this] {
        std::vector<Async::Promise<>> waiters;
        {
            std::lock_guard lock(mWaitMutex);
            waiters = std::move(mNumSettingWaiters);
            mNumSettingWaiters.clear();
        }
        for (auto& w: waiters) {
            w.resolve();
        }
    });
    return fut;
}

void NtEventRouter::updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
    std::lock_guard lock(mWaitMutex);
    for (const auto& [k, v]: patch) {
        mCachedNumSettings[k] = v;
    }
}

auto NtEventRouter::getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t> {
    std::lock_guard lock(mWaitMutex);
    return mCachedNumSettings;
}

void NtEventRouter::fulfillNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
    std::vector<Async::Promise<>> waiters;
    {
        std::lock_guard lock(mWaitMutex);
        for (const auto& [k, v]: patch) {
            mCachedNumSettings[k] = v;
        }
        waiters = std::move(mNumSettingWaiters);
        mNumSettingWaiters.clear();
    }
    for (auto& w: waiters) {
        w.resolve();
    }
}

} // namespace CloverNT::Core::NtEngine
