#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>
#include <ranges>

namespace CloverNT::Core::Nt {

namespace {

    [[nodiscard]] auto MakeMsgCompositeKey(const std::int32_t     chatType,
                                           const std::string_view peerUid,
                                           const std::string_view msgId) -> std::string {
        return std::format("{}:{}:{}", chatType, peerUid, msgId);
    }

    [[nodiscard]] auto MakeMsgSeqKey(const std::int32_t     chatType,
                                     const std::string_view peerUid,
                                     const std::int64_t     msgSeq) -> std::string {
        return std::format("{}:{}#{}", chatType, peerUid, msgSeq);
    }

    [[nodiscard]] auto ToLowerAscii(const std::string_view sv) -> std::string {
        std::string out;
        out.reserve(sv.size());
        for (const unsigned char ch: sv) {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
        return out;
    }

    [[nodiscard]] auto NormalizeMediaLookupToken(std::string_view raw) -> std::string {
        while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) {
            raw.remove_prefix(1);
        }
        while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) {
            raw.remove_suffix(1);
        }
        if (raw.starts_with("file:///")) {
            if (raw.size() >= 10 && std::isalpha(static_cast<unsigned char>(raw[8])) && raw[9] == ':') {
                raw.remove_prefix(8);
            } else {
                raw.remove_prefix(7);
            }
        } else if (raw.starts_with("file://")) {
            raw.remove_prefix(7);
        }
        return std::string{raw};
    }

    [[nodiscard]] auto ExtractStemHexMd5(const std::string_view token) -> std::string {
        auto clean = token;
        if (const auto q = clean.find('?'); q != std::string_view::npos) {
            clean = clean.substr(0, q);
        }
        if (const auto slash = clean.find_last_of("/\\"); slash != std::string_view::npos) {
            clean = clean.substr(slash + 1);
        }
        if (const auto dot = clean.find('.'); dot != std::string_view::npos) {
            clean = clean.substr(0, dot);
        }
        if (clean.size() == 32) {
            bool allHex = true;
            for (const unsigned char ch: clean) {
                if (!std::isxdigit(ch)) {
                    allHex = false;
                    break;
                }
            }
            if (allHex) {
                return ToLowerAscii(clean);
            }
        }
        return {};
    }

} // namespace

NtStore::NtStore() : mStartTime(std::chrono::steady_clock::now()) {}

NtStore::~NtStore() noexcept = default;

auto NtStore::instance() noexcept -> NtStore& {
    static NtStore sInstance{};
    return sInstance;
}

void NtStore::reset() noexcept {
    {
        std::lock_guard lock(mAccountMutex);
        mSelf = CloverNT::Nt::AccountInfo{};
        mOnline.store(false, std::memory_order_release);
        mSelfStatus.store(0, std::memory_order_release);
        mLastQrCode.reset();
        mSmsChallenge.reset();
        mGuildSelfTinyId.clear();
        mCachedSkeyUin = 0;
        mCachedSkey.clear();
        mCachedSkeyExpiresAt = {};
        mIdentityLru.clear();
        mIdentityLruPos.clear();
        mUidToUin.clear();
        mUinToUid.clear();
    }
    {
        std::lock_guard lock(mMessageMutex);
        mMessageLru.clear();
        mMessageLruPos.clear();
        mByCompositeKey.clear();
        mBySeqKey.clear();
        mForwardResIdOrder.clear();
        mByForwardResId.clear();
    }
    {
        std::lock_guard lock(mMediaMutex);
        mMediaOrder.clear();
        mMediaByPrimaryKey.clear();
        mMediaByUuid.clear();
        mMediaByMd5Lower.clear();
        mMediaByFileName.clear();
        mMediaKeysByMsgId.clear();
        mGroupFileModelIdOrder.clear();
        mGroupFileModelIds.clear();
    }
    {
        std::lock_guard lock(mDomainMutex);
        mGroups.clear();
        mGroupIsConf.clear();
        mGroupMembersLru.clear();
        mGroupMembersLruPos.clear();
        mGroupMembers.clear();
        mGroupMutedUids.clear();
        mAnnouncementsLru.clear();
        mAnnouncementsLruPos.clear();
        mGroupAnnouncements.clear();
        mEmojiLikesOrder.clear();
        mEmojiLikesByMsgId.clear();
        mFriendRequestOrder.clear();
        mFriendRequests.clear();
        mPendingFriendFlags.clear();
        mDoubtFriendRequestOrder.clear();
        mDoubtFriendRequests.clear();
        mDoubtGroupCodes.clear();
        mGroupRequestOrder.clear();
        mGroupRequests.clear();
        mPinnedContactsOrder.clear();
        mPinnedContacts.clear();
    }
    mMessagesReceived.store(0, std::memory_order_relaxed);
    mMessagesSent.store(0, std::memory_order_relaxed);
    mLastMessageTime.store(0, std::memory_order_relaxed);
    mStartTime = std::chrono::steady_clock::now();
}

void NtStore::evictOldestMessageLocked() {
    if (mMessageLru.empty()) {
        return;
    }
    const auto oldestKey = mMessageLru.front();
    mMessageLru.pop_front();
    mMessageLruPos.erase(oldestKey);
    if (const auto oldIt = mByCompositeKey.find(oldestKey); oldIt != mByCompositeKey.end()) {
        if (oldIt->second.msgSeq != 0) {
            if (const auto sIt = mBySeqKey.find(
                        MakeMsgSeqKey(oldIt->second.chatType, oldIt->second.peerUid, oldIt->second.msgSeq));
                sIt != mBySeqKey.end() && sIt->second == oldestKey) {
                mBySeqKey.erase(sIt);
            }
        }
        mByCompositeKey.erase(oldIt);
    }
}

void NtStore::recordIdentityLocked(const std::string& uid, const std::int64_t uin) {
    if (uid.empty() || uin <= 0) {
        return;
    }
    if (const auto oldUidIt = mUinToUid.find(uin); oldUidIt != mUinToUid.end() && oldUidIt->second != uid) {
        if (const auto revIt = mUidToUin.find(oldUidIt->second); revIt != mUidToUin.end() && revIt->second == uin) {
            mUidToUin.erase(revIt);
        }
    }
    if (const auto oldUinIt = mUidToUin.find(uid); oldUinIt != mUidToUin.end() && oldUinIt->second != uin) {
        const auto oldUin = oldUinIt->second;
        if (const auto revIt = mUinToUid.find(oldUin); revIt != mUinToUid.end() && revIt->second == uid) {
            mUinToUid.erase(revIt);
            if (const auto posIt = mIdentityLruPos.find(oldUin); posIt != mIdentityLruPos.end()) {
                mIdentityLru.erase(posIt->second);
                mIdentityLruPos.erase(posIt);
            }
        }
    }
    if (const auto posIt = mIdentityLruPos.find(uin); posIt != mIdentityLruPos.end()) {
        mIdentityLru.splice(mIdentityLru.end(), mIdentityLru, posIt->second);
    } else {
        if (mIdentityLru.size() >= kMaxIdentityCache) {
            const auto oldUin = mIdentityLru.front();
            mIdentityLru.pop_front();
            mIdentityLruPos.erase(oldUin);
            if (const auto uIt = mUinToUid.find(oldUin); uIt != mUinToUid.end()) {
                if (const auto revIt = mUidToUin.find(uIt->second);
                    revIt != mUidToUin.end() && revIt->second == oldUin) {
                    mUidToUin.erase(revIt);
                }
                mUinToUid.erase(uIt);
            }
        }
        mIdentityLru.push_back(uin);
        mIdentityLruPos[uin] = std::prev(mIdentityLru.end());
    }
    mUidToUin[uid] = uin;
    mUinToUid[uin] = uid;
}

void NtStore::setSelfAccount(const std::int64_t uin, std::string uid, std::string nickname, const bool online) {
    bool switchedAccount;
    {
        std::lock_guard lock(mAccountMutex);
        switchedAccount = (mSelf.uin != 0 && uin != 0 && mSelf.uin != uin);
    }
    if (switchedAccount) {
        reset();
    }
    std::lock_guard lock(mAccountMutex);
    mSelf.uin      = uin;
    mSelf.uid      = uid;
    mSelf.nickname = std::move(nickname);
    mSelf.online   = online;
    if (uin > 0) {
        mSelf.avatarUrl = FormatUserAvatarUrl(uin);
    }
    recordIdentityLocked(uid, uin);
    mOnline.store(online, std::memory_order_release);
    if (online) {
        std::int32_t expected = 0;
        (void) mSelfStatus.compare_exchange_strong(expected, 10, std::memory_order_acq_rel);
    } else {
        mSelfStatus.store(0, std::memory_order_release);
    }
}

void NtStore::setOnline(const bool online) noexcept {
    std::lock_guard lock(mAccountMutex);
    mSelf.online = online;
    mOnline.store(online, std::memory_order_release);
    if (online) {
        std::int32_t expected = 0;
        (void) mSelfStatus.compare_exchange_strong(expected, 10, std::memory_order_acq_rel);
    } else {
        mSelfStatus.store(0, std::memory_order_release);
        mCachedSkeyUin = 0;
        mCachedSkey.clear();
        mCachedSkeyExpiresAt = {};
    }
}

void NtStore::setSelfStatus(const std::int32_t status) noexcept {
    mSelfStatus.store(status, std::memory_order_release);
}

auto NtStore::getSelfAccount() const -> CloverNT::Nt::AccountInfo {
    std::lock_guard lock(mAccountMutex);
    return mSelf;
}

bool NtStore::isOnline() const noexcept {
    return mOnline.load(std::memory_order_acquire);
}

auto NtStore::selfStatus() const noexcept -> std::int32_t {
    return mSelfStatus.load(std::memory_order_acquire);
}

auto NtStore::getCachedSkey(const std::int64_t uin) const -> std::string {
    if (uin <= 0) {
        return {};
    }
    std::lock_guard lock(mAccountMutex);
    if (mCachedSkeyUin == uin && !mCachedSkey.empty() && std::chrono::steady_clock::now() < mCachedSkeyExpiresAt) {
        return mCachedSkey;
    }
    return {};
}

void NtStore::setCachedSkey(const std::int64_t uin, std::string skey, const std::chrono::seconds ttl) {
    if (uin <= 0 || skey.empty()) {
        return;
    }
    std::lock_guard lock(mAccountMutex);
    mCachedSkeyUin       = uin;
    mCachedSkey          = std::move(skey);
    mCachedSkeyExpiresAt = std::chrono::steady_clock::now() + ttl;
}

void NtStore::clearCachedSkey() noexcept {
    std::lock_guard lock(mAccountMutex);
    mCachedSkeyUin = 0;
    mCachedSkey.clear();
    mCachedSkeyExpiresAt = {};
}

void NtStore::setSmsLoginChallenge(SmsLoginChallenge challenge) {
    std::lock_guard lock(mAccountMutex);
    mSmsChallenge = std::move(challenge);
}

auto NtStore::getSmsLoginChallenge() const -> std::optional<SmsLoginChallenge> {
    std::lock_guard lock(mAccountMutex);
    return mSmsChallenge;
}

void NtStore::recordUidUin(const std::string_view uid, const std::int64_t uin) {
    if (uid.empty() || uin <= 0) {
        return;
    }
    std::lock_guard lock(mAccountMutex);
    recordIdentityLocked(std::string{uid}, uin);
}

auto NtStore::getUin(const std::string_view uid) const -> std::int64_t {
    if (uid.empty()) {
        return 0;
    }
    std::lock_guard lock(mAccountMutex);
    if (const auto it = mUidToUin.find(std::string{uid}); it != mUidToUin.end()) {
        return it->second;
    }
    return 0;
}

auto NtStore::getUid(const std::int64_t uin) const -> std::string {
    if (uin <= 0) {
        return {};
    }
    std::lock_guard lock(mAccountMutex);
    if (const auto it = mUinToUid.find(uin); it != mUinToUid.end()) {
        return it->second;
    }
    return {};
}

void NtStore::cacheMessage(CachedMessageMeta meta) {
    if (meta.msgId.empty()) {
        return;
    }
    recordLastMessageTime(meta.timestamp);

    std::lock_guard   lock(mMessageMutex);
    const std::string compKey = MakeMsgCompositeKey(meta.chatType, meta.peerUid, meta.msgId);
    if (const auto it = mByCompositeKey.find(compKey); it != mByCompositeKey.end()) {
        auto& existing = it->second;
        if (meta.msgSeq != 0 && existing.msgSeq != meta.msgSeq) {
            if (existing.msgSeq != 0) {
                if (const auto oldSeqIt =
                            mBySeqKey.find(MakeMsgSeqKey(existing.chatType, existing.peerUid, existing.msgSeq));
                    oldSeqIt != mBySeqKey.end() && oldSeqIt->second == compKey) {
                    mBySeqKey.erase(oldSeqIt);
                }
            }
            existing.msgSeq                                                    = meta.msgSeq;
            mBySeqKey[MakeMsgSeqKey(meta.chatType, meta.peerUid, meta.msgSeq)] = compKey;
        }
        if (meta.msgRandom != 0 && existing.msgRandom == 0) {
            existing.msgRandom = meta.msgRandom;
        }
        if (meta.groupId != 0 && existing.groupId == 0) {
            existing.groupId = meta.groupId;
        }
        if (meta.senderUin != 0 && existing.senderUin == 0) {
            existing.senderUin = meta.senderUin;
        }
        if (!meta.senderUid.empty() && existing.senderUid.empty()) {
            existing.senderUid = std::move(meta.senderUid);
        }
        if (meta.timestamp > 0 && existing.timestamp == 0) {
            existing.timestamp = meta.timestamp;
        }
        if (const auto posIt = mMessageLruPos.find(compKey); posIt != mMessageLruPos.end()) {
            mMessageLru.splice(mMessageLru.end(), mMessageLru, posIt->second);
        }
        return;
    }

    if (mMessageLru.size() >= kMaxMessageCache) {
        evictOldestMessageLocked();
    }
    mMessageLru.push_back(compKey);
    mMessageLruPos[compKey] = std::prev(mMessageLru.end());
    if (meta.msgSeq != 0) {
        mBySeqKey[MakeMsgSeqKey(meta.chatType, meta.peerUid, meta.msgSeq)] = compKey;
    }
    mByCompositeKey.emplace(compKey, std::move(meta));
}

auto NtStore::lookupMessageByMsgId(const std::int32_t     chatType,
                                   const std::string_view peerUid,
                                   const std::string_view msgId) const -> std::optional<CachedMessageMeta> {
    if (msgId.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(mMessageMutex);
    if (const auto it = mByCompositeKey.find(MakeMsgCompositeKey(chatType, peerUid, msgId));
        it != mByCompositeKey.end()) {
        return it->second;
    }
    return std::nullopt;
}

auto NtStore::lookupMessageBySeq(const std::int32_t     chatType,
                                 const std::string_view peerUid,
                                 const std::int64_t     msgSeq) const -> std::optional<CachedMessageMeta> {
    if (msgSeq == 0) {
        return std::nullopt;
    }
    std::lock_guard lock(mMessageMutex);
    if (const auto it = mBySeqKey.find(MakeMsgSeqKey(chatType, peerUid, msgSeq)); it != mBySeqKey.end()) {
        if (const auto refIt = mByCompositeKey.find(it->second); refIt != mByCompositeKey.end()) {
            return refIt->second;
        }
    }
    return std::nullopt;
}

void NtStore::recordForwardResId(const std::string_view resId, StoredForwardRef ref) {
    if (resId.empty()) {
        return;
    }
    std::lock_guard   lock(mMessageMutex);
    const std::string key{resId};
    if (!mByForwardResId.contains(key)) {
        if (mForwardResIdOrder.size() >= kMaxForwardResIdCache) {
            mByForwardResId.erase(mForwardResIdOrder.front());
            mForwardResIdOrder.pop_front();
        }
        mForwardResIdOrder.push_back(key);
    } else {
        const auto& [chatType, peerUid, rootMsgId, parentMsgId, senderUid] = mByForwardResId[key];
        if (ref.rootMsgId.empty()) {
            ref.rootMsgId = rootMsgId;
        }
        if (ref.parentMsgId.empty()) {
            ref.parentMsgId = parentMsgId;
        }
        if (ref.peerUid.empty()) {
            ref.peerUid  = peerUid;
            ref.chatType = chatType;
        }
        if (ref.senderUid.empty()) {
            ref.senderUid = senderUid;
        }
    }
    mByForwardResId[key] = std::move(ref);
}

auto NtStore::lookupForwardResId(const std::string_view resId) const -> std::optional<StoredForwardRef> {
    if (resId.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(mMessageMutex);
    if (const auto it = mByForwardResId.find(std::string{resId}); it != mByForwardResId.end()) {
        return it->second;
    }
    return std::nullopt;
}

void NtStore::recordMediaElement(StoredMediaElement elem) {
    if (elem.msgId.empty() && elem.fileUuid.empty() && elem.md5.empty()) {
        return;
    }
    std::lock_guard   lock(mMediaMutex);
    const std::string pk = std::format("{}:{}:{}",
                                       elem.msgId,
                                       elem.elementId.empty() ? std::to_string(elem.elementType) : elem.elementId,
                                       elem.fileUuid.empty() ? elem.md5 : elem.fileUuid);
    if (!mMediaByPrimaryKey.contains(pk)) {
        if (mMediaOrder.size() >= kMaxMediaIndex) {
            const auto oldestPk = mMediaOrder.front();
            mMediaOrder.pop_front();
            if (const auto oldIt = mMediaByPrimaryKey.find(oldestPk); oldIt != mMediaByPrimaryKey.end()) {
                if (!oldIt->second.fileUuid.empty()) {
                    if (const auto uIt = mMediaByUuid.find(oldIt->second.fileUuid);
                        uIt != mMediaByUuid.end() && uIt->second == oldestPk) {
                        mMediaByUuid.erase(uIt);
                    }
                }
                if (!oldIt->second.md5.empty()) {
                    if (const auto mdIt = mMediaByMd5Lower.find(ToLowerAscii(oldIt->second.md5));
                        mdIt != mMediaByMd5Lower.end() && mdIt->second == oldestPk) {
                        mMediaByMd5Lower.erase(mdIt);
                    }
                }
                if (!oldIt->second.fileName.empty()) {
                    if (const auto fnIt = mMediaByFileName.find(ToLowerAscii(oldIt->second.fileName));
                        fnIt != mMediaByFileName.end() && fnIt->second == oldestPk) {
                        mMediaByFileName.erase(fnIt);
                    }
                }
                if (!oldIt->second.msgId.empty()) {
                    if (const auto kIt = mMediaKeysByMsgId.find(oldIt->second.msgId); kIt != mMediaKeysByMsgId.end()) {
                        std::erase(kIt->second, oldestPk);
                        if (kIt->second.empty()) {
                            mMediaKeysByMsgId.erase(kIt);
                        }
                    }
                }
                mMediaByPrimaryKey.erase(oldIt);
            }
        }
        mMediaOrder.push_back(pk);
    } else {
        const auto& prev = mMediaByPrimaryKey[pk];
        if (elem.sourcePath.empty() && !prev.sourcePath.empty()) {
            elem.sourcePath = prev.sourcePath;
        }
        if (!prev.fileUuid.empty() && prev.fileUuid != elem.fileUuid) {
            if (const auto uIt = mMediaByUuid.find(prev.fileUuid); uIt != mMediaByUuid.end() && uIt->second == pk) {
                mMediaByUuid.erase(uIt);
            }
        }
        if (const auto prevMd5Lower = ToLowerAscii(prev.md5);
            !prevMd5Lower.empty() && prevMd5Lower != ToLowerAscii(elem.md5)) {
            if (const auto mdIt = mMediaByMd5Lower.find(prevMd5Lower);
                mdIt != mMediaByMd5Lower.end() && mdIt->second == pk) {
                mMediaByMd5Lower.erase(mdIt);
            }
        }
        if (const auto prevFnLower = ToLowerAscii(prev.fileName);
            !prevFnLower.empty() && prevFnLower != ToLowerAscii(elem.fileName)) {
            if (const auto fnIt = mMediaByFileName.find(prevFnLower);
                fnIt != mMediaByFileName.end() && fnIt->second == pk) {
                mMediaByFileName.erase(fnIt);
            }
        }
        if (!prev.msgId.empty() && prev.msgId != elem.msgId) {
            if (const auto kIt = mMediaKeysByMsgId.find(prev.msgId); kIt != mMediaKeysByMsgId.end()) {
                std::erase(kIt->second, pk);
                if (kIt->second.empty()) {
                    mMediaKeysByMsgId.erase(kIt);
                }
            }
        }
    }

    if (!elem.fileUuid.empty()) {
        mMediaByUuid[elem.fileUuid] = pk;
    }
    if (!elem.md5.empty()) {
        mMediaByMd5Lower[ToLowerAscii(elem.md5)] = pk;
    }
    if (!elem.fileName.empty()) {
        mMediaByFileName[ToLowerAscii(elem.fileName)] = pk;
    }
    if (!elem.msgId.empty()) {
        auto& vec = mMediaKeysByMsgId[elem.msgId];
        if (std::ranges::find(vec, pk) == vec.end()) {
            vec.push_back(pk);
        }
    }
    mMediaByPrimaryKey[pk] = std::move(elem);
}

void NtStore::updateMediaElementPath(const std::string_view msgId,
                                     const std::string_view elementId,
                                     const std::string_view localPath) {
    if (msgId.empty() || localPath.empty()) {
        return;
    }
    std::lock_guard lock(mMediaMutex);
    const auto      it = mMediaKeysByMsgId.find(std::string{msgId});
    if (it == mMediaKeysByMsgId.end()) {
        return;
    }
    for (const auto& pk: it->second) {
        if (const auto mIt = mMediaByPrimaryKey.find(pk); mIt != mMediaByPrimaryKey.end()) {
            if (elementId.empty() || mIt->second.elementId == elementId) {
                mIt->second.sourcePath = std::string{localPath};
            }
        }
    }
}

auto NtStore::lookupMediaElement(const std::string_view rawToken, const std::int32_t preferredElementType) const
        -> std::optional<StoredMediaElement> {
    const auto token = NormalizeMediaLookupToken(rawToken);
    if (token.empty()) {
        return std::nullopt;
    }

    {
        std::lock_guard lock(mMediaMutex);
        if (const auto uIt = mMediaByUuid.find(token); uIt != mMediaByUuid.end()) {
            if (const auto mIt = mMediaByPrimaryKey.find(uIt->second); mIt != mMediaByPrimaryKey.end()) {
                return mIt->second;
            }
        }

        const auto lower = ToLowerAscii(token);
        if (const auto mdIt = mMediaByMd5Lower.find(lower); mdIt != mMediaByMd5Lower.end()) {
            if (const auto mIt = mMediaByPrimaryKey.find(mdIt->second); mIt != mMediaByPrimaryKey.end()) {
                return mIt->second;
            }
        }
        if (const auto fnIt = mMediaByFileName.find(lower); fnIt != mMediaByFileName.end()) {
            if (const auto mIt = mMediaByPrimaryKey.find(fnIt->second); mIt != mMediaByPrimaryKey.end()) {
                return mIt->second;
            }
        }

        if (const auto stemMd5 = ExtractStemHexMd5(token); !stemMd5.empty()) {
            if (const auto mdIt = mMediaByMd5Lower.find(stemMd5); mdIt != mMediaByMd5Lower.end()) {
                if (const auto mIt = mMediaByPrimaryKey.find(mdIt->second); mIt != mMediaByPrimaryKey.end()) {
                    return mIt->second;
                }
            }
        }

        if (const auto slash = lower.find_last_of("/\\"); slash != std::string::npos) {
            const auto base = lower.substr(slash + 1);
            if (const auto fnIt = mMediaByFileName.find(base); fnIt != mMediaByFileName.end()) {
                if (const auto mIt = mMediaByPrimaryKey.find(fnIt->second); mIt != mMediaByPrimaryKey.end()) {
                    return mIt->second;
                }
            }
        }

        if (const auto msgIt = mMediaKeysByMsgId.find(token); msgIt != mMediaKeysByMsgId.end()) {
            std::optional<StoredMediaElement> fallback;
            for (const auto& pk: msgIt->second) {
                const auto mIt = mMediaByPrimaryKey.find(pk);
                if (mIt == mMediaByPrimaryKey.end()) {
                    continue;
                }
                if (preferredElementType != 0 && mIt->second.elementType == preferredElementType) {
                    return mIt->second;
                }
                if (!fallback) {
                    fallback = mIt->second;
                }
            }
            if (fallback) {
                return fallback;
            }
        }
    }

    return std::nullopt;
}

auto NtStore::lookupMediaElementsByMsgId(const std::string_view msgId) const -> std::vector<StoredMediaElement> {
    std::vector<StoredMediaElement> out;
    if (msgId.empty()) {
        return out;
    }
    std::lock_guard lock(mMediaMutex);
    if (const auto it = mMediaKeysByMsgId.find(std::string{msgId}); it != mMediaKeysByMsgId.end()) {
        out.reserve(it->second.size());
        for (const auto& pk: it->second) {
            if (const auto mIt = mMediaByPrimaryKey.find(pk); mIt != mMediaByPrimaryKey.end()) {
                out.push_back(mIt->second);
            }
        }
    }
    return out;
}

void NtStore::setLastQrCode(CloverNT::Nt::QrCodeInfo info) {
    std::lock_guard lock(mAccountMutex);
    mLastQrCode = std::move(info);
}

auto NtStore::getLastQrCode() const -> std::optional<CloverNT::Nt::QrCodeInfo> {
    std::lock_guard lock(mAccountMutex);
    return mLastQrCode;
}

void NtStore::setGuildSelfTinyId(std::string tinyId) {
    if (tinyId.empty() || tinyId == "0") {
        return;
    }
    std::lock_guard lock(mAccountMutex);
    mGuildSelfTinyId = std::move(tinyId);
}

auto NtStore::getGuildSelfTinyId() const -> std::string {
    std::lock_guard lock(mAccountMutex);
    return mGuildSelfTinyId;
}

void NtStore::upsertGroup(CloverNT::Nt::GroupInfo group, const bool hasExplicitRole) {
    if (group.groupId <= 0) {
        return;
    }
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mGroups.find(group.groupId); it != mGroups.end()) {
        if (group.groupName.empty() && !it->second.groupName.empty()) {
            group.groupName = it->second.groupName;
        }
        if (group.memberCount == 0 && it->second.memberCount > 0) {
            group.memberCount = it->second.memberCount;
        }
        if (group.maxMemberCount == 0 && it->second.maxMemberCount > 0) {
            group.maxMemberCount = it->second.maxMemberCount;
        }
        if (group.createTime == 0 && it->second.createTime > 0) {
            group.createTime = it->second.createTime;
        }
        if (group.description.empty() && !it->second.description.empty()) {
            group.description = it->second.description;
        }
        if (group.ownerUin == 0 && it->second.ownerUin > 0) {
            group.ownerUin = it->second.ownerUin;
        }
        if (group.ownerUid.empty() && !it->second.ownerUid.empty()) {
            group.ownerUid = it->second.ownerUid;
        }
        if (group.remark.empty() && !it->second.remark.empty()) {
            group.remark = it->second.remark;
        }
        if (group.groupLevel == 0 && it->second.groupLevel > 0) {
            group.groupLevel = it->second.groupLevel;
        }
        if (!hasExplicitRole) {
            group.isOwner = it->second.isOwner;
            group.isAdmin = it->second.isAdmin;
        }
    }
    group.avatarUrl.clear();
    group.avatarUrl.shrink_to_fit();
    mGroups[group.groupId] = std::move(group);
}

void NtStore::removeGroup(const std::int64_t groupId) {
    std::lock_guard lock(mDomainMutex);
    mGroups.erase(groupId);
    mGroupIsConf.erase(groupId);
    mGroupMembers.erase(groupId);
    if (const auto posIt = mGroupMembersLruPos.find(groupId); posIt != mGroupMembersLruPos.end()) {
        mGroupMembersLru.erase(posIt->second);
        mGroupMembersLruPos.erase(posIt);
    }
    mGroupMutedUids.erase(groupId);
    mGroupAnnouncements.erase(groupId);
    if (const auto posIt = mAnnouncementsLruPos.find(groupId); posIt != mAnnouncementsLruPos.end()) {
        mAnnouncementsLru.erase(posIt->second);
        mAnnouncementsLruPos.erase(posIt);
    }
}

void NtStore::clearGroups() {
    std::lock_guard lock(mDomainMutex);
    mGroups.clear();
    mGroupIsConf.clear();
    mGroupMembers.clear();
    mGroupMembersLru.clear();
    mGroupMembersLruPos.clear();
    mGroupMutedUids.clear();
    mGroupAnnouncements.clear();
    mAnnouncementsLru.clear();
    mAnnouncementsLruPos.clear();
}

void NtStore::touchGroupMembersLruLocked(const std::int64_t groupId) {
    if (const auto posIt = mGroupMembersLruPos.find(groupId); posIt != mGroupMembersLruPos.end()) {
        mGroupMembersLru.splice(mGroupMembersLru.end(), mGroupMembersLru, posIt->second);
        return;
    }
    while (mGroupMembersLru.size() >= kMaxGroupMemberCaches) {
        const auto oldGroup = mGroupMembersLru.front();
        mGroupMembersLru.pop_front();
        mGroupMembersLruPos.erase(oldGroup);
        mGroupMembers.erase(oldGroup);
        mGroupMutedUids.erase(oldGroup);
    }
    mGroupMembersLru.push_back(groupId);
    mGroupMembersLruPos[groupId] = std::prev(mGroupMembersLru.end());
}

void NtStore::touchAnnouncementsLruLocked(const std::int64_t groupId) {
    if (const auto posIt = mAnnouncementsLruPos.find(groupId); posIt != mAnnouncementsLruPos.end()) {
        mAnnouncementsLru.splice(mAnnouncementsLru.end(), mAnnouncementsLru, posIt->second);
        return;
    }
    while (mAnnouncementsLru.size() >= kMaxAnnouncementCaches) {
        const auto oldGroup = mAnnouncementsLru.front();
        mAnnouncementsLru.pop_front();
        mAnnouncementsLruPos.erase(oldGroup);
        mGroupAnnouncements.erase(oldGroup);
    }
    mAnnouncementsLru.push_back(groupId);
    mAnnouncementsLruPos[groupId] = std::prev(mAnnouncementsLru.end());
}

void NtStore::setGroupIsConf(const std::int64_t groupId, const bool isConf) {
    if (groupId <= 0) {
        return;
    }
    std::lock_guard lock(mDomainMutex);
    mGroupIsConf[groupId] = isConf;
}

bool NtStore::isGroupConf(const std::int64_t groupId) const {
    if (groupId <= 0) {
        return false;
    }
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mGroupIsConf.find(groupId); it != mGroupIsConf.end()) {
        return it->second;
    }
    return false;
}

void NtStore::recordGroupFileModelId(const std::int64_t     groupId,
                                     const std::string_view fileId,
                                     const std::string_view modelId) {
    if (groupId <= 0 || fileId.empty() || modelId.empty() || modelId == "0") {
        return;
    }
    std::lock_guard   lock(mMediaMutex);
    const std::string key = std::format("{}:{}", groupId, fileId);
    if (!mGroupFileModelIds.contains(key)) {
        if (mGroupFileModelIdOrder.size() >= kMaxMediaIndex) {
            mGroupFileModelIds.erase(mGroupFileModelIdOrder.front());
            mGroupFileModelIdOrder.pop_front();
        }
        mGroupFileModelIdOrder.push_back(key);
    }
    mGroupFileModelIds[key] = std::string{modelId};
}

auto NtStore::getGroupFileModelId(const std::int64_t groupId, const std::string_view fileId) const -> std::string {
    if (groupId <= 0 || fileId.empty()) {
        return {};
    }
    std::lock_guard lock(mMediaMutex);
    if (const auto it = mGroupFileModelIds.find(std::format("{}:{}", groupId, fileId));
        it != mGroupFileModelIds.end()) {
        return it->second;
    }
    return {};
}

auto NtStore::getGroup(const std::int64_t groupId) const -> std::optional<CloverNT::Nt::GroupInfo> {
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mGroups.find(groupId); it != mGroups.end()) {
        auto grp = it->second;
        if (grp.avatarUrl.empty() && grp.groupId > 0) {
            grp.avatarUrl = FormatGroupAvatarUrl(grp.groupId);
        }
        return grp;
    }
    return std::nullopt;
}

auto NtStore::listGroups() const -> std::vector<CloverNT::Nt::GroupInfo> {
    std::lock_guard                      lock(mDomainMutex);
    std::vector<CloverNT::Nt::GroupInfo> out;
    out.reserve(mGroups.size());
    for (const auto& grp: mGroups | std::views::values) {
        auto copy = grp;
        if (copy.avatarUrl.empty() && copy.groupId > 0) {
            copy.avatarUrl = FormatGroupAvatarUrl(copy.groupId);
        }
        out.push_back(std::move(copy));
    }
    return out;
}

auto NtStore::upsertGroupMemberSnapshot(const std::int64_t groupId, CloverNT::Nt::GroupMemberInfo member)
        -> std::optional<CloverNT::Nt::GroupMemberInfo> {
    if (groupId <= 0 || member.uid.empty()) {
        return std::nullopt;
    }
    if (member.uin > 0) {
        recordUidUin(member.uid, member.uin);
    }
    member.avatarUrl.clear();
    member.avatarUrl.shrink_to_fit();
    const auto      now = std::chrono::steady_clock::now();
    std::lock_guard lock(mDomainMutex);
    touchGroupMembersLruLocked(groupId);
    auto&                                        grpMap = mGroupMembers[groupId];
    std::optional<CloverNT::Nt::GroupMemberInfo> prev;
    if (const auto it = grpMap.find(member.uid); it != grpMap.end()) {
        prev = it->second.info;
        if (prev->avatarUrl.empty() && prev->uin > 0) {
            prev->avatarUrl = FormatUserAvatarUrl(prev->uin);
        }
    }
    if (member.shutUpTimestamp > 0) {
        mGroupMutedUids[groupId].insert(member.uid);
    } else if (const auto muIt = mGroupMutedUids.find(groupId); muIt != mGroupMutedUids.end()) {
        muIt->second.erase(member.uid);
    }
    auto uid    = member.uid;
    grpMap[uid] = StoredGroupMember{.info = std::move(member), .updatedAt = now};
    return prev;
}

void NtStore::removeGroupMemberSnapshot(const std::int64_t groupId, const std::string_view uid) {
    if (groupId <= 0 || uid.empty()) {
        return;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string key{uid};
    if (const auto grpIt = mGroupMembers.find(groupId); grpIt != mGroupMembers.end()) {
        grpIt->second.erase(key);
    }
    if (const auto muIt = mGroupMutedUids.find(groupId); muIt != mGroupMutedUids.end()) {
        muIt->second.erase(key);
    }
}

void NtStore::updateGroupMemberRole(const std::int64_t     groupId,
                                    const std::string_view uid,
                                    const std::string_view role) {
    if (groupId <= 0 || uid.empty() || role.empty()) {
        return;
    }
    const auto        now = std::chrono::steady_clock::now();
    std::lock_guard   lock(mDomainMutex);
    const std::string key{uid};
    if (const auto grpIt = mGroupMembers.find(groupId); grpIt != mGroupMembers.end()) {
        if (const auto mIt = grpIt->second.find(key); mIt != grpIt->second.end()) {
            mIt->second.info.role = std::string{role};
            mIt->second.updatedAt = now;
        }
    }
}

auto NtStore::syncGroupShutUpMembers(const std::int64_t                                groupId,
                                     const std::vector<CloverNT::Nt::GroupMemberInfo>& currentMuted)
        -> std::vector<CloverNT::Nt::GroupMemberInfo> {
    std::vector<CloverNT::Nt::GroupMemberInfo> unmuted;
    if (groupId <= 0) {
        return unmuted;
    }
    std::lock_guard lock(mDomainMutex);
    if (currentMuted.empty() && !mGroupMutedUids.contains(groupId) && !mGroupMembers.contains(groupId)) {
        return unmuted;
    }
    touchGroupMembersLruLocked(groupId);
    auto&                           grpMap  = mGroupMembers[groupId];
    auto&                           prevSet = mGroupMutedUids[groupId];
    std::unordered_set<std::string> nextSet;
    for (const auto& m: currentMuted) {
        if (!m.uid.empty()) {
            nextSet.insert(m.uid);
        }
    }
    for (const auto& oldUid: prevSet) {
        if (!nextSet.contains(oldUid)) {
            if (const auto it = grpMap.find(oldUid); it != grpMap.end()) {
                it->second.info.shutUpTimestamp = 0;
                auto copy                       = it->second.info;
                if (copy.avatarUrl.empty() && copy.uin > 0) {
                    copy.avatarUrl = FormatUserAvatarUrl(copy.uin);
                }
                unmuted.push_back(std::move(copy));
            } else {
                unmuted.push_back(
                        CloverNT::Nt::GroupMemberInfo{.groupId = groupId, .uid = oldUid, .shutUpTimestamp = 0});
            }
        }
    }
    prevSet = std::move(nextSet);
    return unmuted;
}

auto NtStore::getGroupMemberSnapshot(const std::int64_t groupId, const std::string_view uid) const
        -> std::optional<CloverNT::Nt::GroupMemberInfo> {
    if (groupId <= 0 || uid.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(mDomainMutex);
    if (const auto gIt = mGroupMembers.find(groupId); gIt != mGroupMembers.end()) {
        if (const auto mIt = gIt->second.find(std::string{uid}); mIt != gIt->second.end()) {
            auto copy = mIt->second.info;
            if (copy.avatarUrl.empty() && copy.uin > 0) {
                copy.avatarUrl = FormatUserAvatarUrl(copy.uin);
            }
            return copy;
        }
    }
    return std::nullopt;
}

auto NtStore::getGroupMemberSnapshotByUin(const std::int64_t groupId, const std::int64_t uin) const
        -> std::optional<CloverNT::Nt::GroupMemberInfo> {
    if (groupId <= 0 || uin <= 0) {
        return std::nullopt;
    }
    const auto      mappedUid = getUid(uin);
    std::lock_guard lock(mDomainMutex);
    const auto      gIt = mGroupMembers.find(groupId);
    if (gIt == mGroupMembers.end()) {
        return std::nullopt;
    }
    if (!mappedUid.empty()) {
        if (const auto mIt = gIt->second.find(mappedUid); mIt != gIt->second.end()) {
            auto copy = mIt->second.info;
            if (copy.avatarUrl.empty() && copy.uin > 0) {
                copy.avatarUrl = FormatUserAvatarUrl(copy.uin);
            }
            return copy;
        }
    }
    for (const auto& entry: gIt->second | std::views::values) {
        if (entry.info.uin == uin) {
            auto copy = entry.info;
            if (copy.avatarUrl.empty() && copy.uin > 0) {
                copy.avatarUrl = FormatUserAvatarUrl(copy.uin);
            }
            return copy;
        }
    }
    return std::nullopt;
}

auto NtStore::getFreshGroupMemberRole(const std::int64_t              groupId,
                                      const std::string_view          uid,
                                      const std::int64_t              uin,
                                      const std::chrono::milliseconds maxAge) const -> std::optional<std::string> {
    if (groupId <= 0 || (uid.empty() && uin <= 0)) {
        return std::nullopt;
    }
    std::string lookupUid{uid};
    if (lookupUid.empty() && uin > 0) {
        lookupUid = getUid(uin);
    }
    const auto      now = std::chrono::steady_clock::now();
    std::lock_guard lock(mDomainMutex);
    const auto      gIt = mGroupMembers.find(groupId);
    if (gIt == mGroupMembers.end()) {
        return std::nullopt;
    }
    auto checkEntry = [&](const StoredGroupMember& entry) -> std::optional<std::string> {
        if (entry.info.role.empty()) {
            return std::nullopt;
        }
        if (maxAge.count() > 0 && now - entry.updatedAt > maxAge) {
            return std::nullopt;
        }
        return entry.info.role;
    };
    if (!lookupUid.empty()) {
        if (const auto mIt = gIt->second.find(lookupUid); mIt != gIt->second.end()) {
            return checkEntry(mIt->second);
        }
    }
    if (uin > 0) {
        for (const auto& entry: gIt->second | std::views::values) {
            if (entry.info.uin == uin) {
                return checkEntry(entry);
            }
        }
    }
    return std::nullopt;
}

void NtStore::seedMessageEmojiLikes(
        const std::string_view                                                  msgId,
        const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>>& initialLikes) {
    if (msgId.empty()) {
        return;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string key{msgId};
    if (mEmojiLikesByMsgId.contains(key)) {
        return;
    }
    if (mEmojiLikesOrder.size() >= kMaxMediaIndex) {
        mEmojiLikesByMsgId.erase(mEmojiLikesOrder.front());
        mEmojiLikesOrder.pop_front();
    }
    mEmojiLikesOrder.push_back(key);
    auto& map = mEmojiLikesByMsgId[key];
    for (const auto& [emojiId, emojiType, cnt]: initialLikes) {
        if (!emojiId.empty() && cnt > 0) {
            map[emojiId] = {emojiType, cnt};
        }
    }
}

auto NtStore::updateMessageEmojiLikes(
        const std::string_view                                                  msgId,
        const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>>& currentLikes)
        -> std::vector<EmojiLikeDiff> {
    std::vector<EmojiLikeDiff> diffs;
    if (msgId.empty()) {
        return diffs;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string key{msgId};
    if (!mEmojiLikesByMsgId.contains(key)) {
        if (mEmojiLikesOrder.size() >= kMaxMediaIndex) {
            mEmojiLikesByMsgId.erase(mEmojiLikesOrder.front());
            mEmojiLikesOrder.pop_front();
        }
        mEmojiLikesOrder.push_back(key);
    }
    auto&                                                                  prevMap = mEmojiLikesByMsgId[key];
    std::unordered_map<std::string, std::pair<std::int32_t, std::int64_t>> nextMap;
    for (const auto& [emojiId, emojiType, cnt]: currentLikes) {
        if (emojiId.empty() || cnt <= 0) {
            continue;
        }
        nextMap[emojiId]   = {emojiType, cnt};
        const auto prevIt  = prevMap.find(emojiId);
        const auto prevCnt = (prevIt != prevMap.end()) ? prevIt->second.second : 0;
        if (cnt > prevCnt) {
            diffs.push_back(EmojiLikeDiff{.emojiId = emojiId, .emojiType = emojiType, .count = cnt, .added = true});
        } else if (cnt < prevCnt) {
            diffs.push_back(EmojiLikeDiff{.emojiId = emojiId, .emojiType = emojiType, .count = cnt, .added = false});
        }
    }
    for (const auto& [emojiId, pairVal]: prevMap) {
        if (!nextMap.contains(emojiId) && pairVal.second > 0) {
            diffs.push_back(EmojiLikeDiff{.emojiId = emojiId, .emojiType = pairVal.first, .count = 0, .added = false});
        }
    }
    prevMap = std::move(nextMap);
    return diffs;
}

void NtStore::setGroupAnnouncements(const std::int64_t                               groupId,
                                    std::vector<CloverNT::Nt::GroupAnnouncementInfo> announcements) {
    if (groupId <= 0) {
        return;
    }
    std::lock_guard lock(mDomainMutex);
    touchAnnouncementsLruLocked(groupId);
    mGroupAnnouncements[groupId] = std::move(announcements);
}

auto NtStore::getGroupAnnouncements(const std::int64_t groupId) const
        -> std::optional<std::vector<CloverNT::Nt::GroupAnnouncementInfo>> {
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mGroupAnnouncements.find(groupId); it != mGroupAnnouncements.end()) {
        return it->second;
    }
    return std::nullopt;
}

void NtStore::upsertFriendRequest(CloverNT::Nt::FriendRequestInfo req, const bool isPendingIncoming) {
    if (req.flag.empty()) {
        return;
    }
    std::lock_guard lock(mDomainMutex);
    if (!mFriendRequests.contains(req.flag)) {
        while (mFriendRequests.size() >= kMaxFriendRequests && !mFriendRequestOrder.empty()) {
            const auto oldFlag = std::move(mFriendRequestOrder.front());
            mFriendRequestOrder.pop_front();
            mFriendRequests.erase(oldFlag);
            mPendingFriendFlags.erase(oldFlag);
        }
        mFriendRequestOrder.push_back(req.flag);
    }
    if (isPendingIncoming) {
        mPendingFriendFlags.insert(req.flag);
    } else {
        mPendingFriendFlags.erase(req.flag);
    }
    mFriendRequests[req.flag] = std::move(req);
}

void NtStore::replaceFriendRequests(std::vector<CloverNT::Nt::FriendRequestInfo> allReqs,
                                    std::unordered_set<std::string>              pendingFlags) {
    std::lock_guard lock(mDomainMutex);
    mFriendRequestOrder.clear();
    mFriendRequests.clear();
    for (auto& r: allReqs) {
        if (!r.flag.empty()) {
            if (!mFriendRequests.contains(r.flag)) {
                while (mFriendRequests.size() >= kMaxFriendRequests && !mFriendRequestOrder.empty()) {
                    const auto oldFlag = std::move(mFriendRequestOrder.front());
                    mFriendRequestOrder.pop_front();
                    mFriendRequests.erase(oldFlag);
                    pendingFlags.erase(oldFlag);
                }
                mFriendRequestOrder.push_back(r.flag);
            }
            mFriendRequests[r.flag] = std::move(r);
        }
    }
    mPendingFriendFlags = std::move(pendingFlags);
}

bool NtStore::patchFriendRequestUin(const std::string_view flag, const std::int64_t initiatorUin) {
    if (flag.empty() || initiatorUin <= 0) {
        return false;
    }
    std::lock_guard lock(mDomainMutex);
    const auto      it = mFriendRequests.find(std::string{flag});
    if (it == mFriendRequests.end() || it->second.initiatorUin > 0) {
        return false;
    }
    it->second.initiatorUin = initiatorUin;
    return true;
}

void NtStore::removeFriendRequest(const std::string_view flag) {
    if (flag.empty()) {
        return;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string k{flag};
    mPendingFriendFlags.erase(k);
    if (mFriendRequests.erase(k) > 0) {
        std::erase(mFriendRequestOrder, k);
    }
}

auto NtStore::getFriendRequest(const std::string_view flag) const -> std::optional<CloverNT::Nt::FriendRequestInfo> {
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mFriendRequests.find(std::string{flag}); it != mFriendRequests.end()) {
        return it->second;
    }
    if (const auto dIt = mDoubtFriendRequests.find(std::string{flag}); dIt != mDoubtFriendRequests.end()) {
        return dIt->second;
    }
    return std::nullopt;
}

auto NtStore::listFriendRequests() const -> std::vector<CloverNT::Nt::FriendRequestInfo> {
    std::lock_guard                              lock(mDomainMutex);
    std::vector<CloverNT::Nt::FriendRequestInfo> out;
    out.reserve(mFriendRequests.size());
    for (const auto& req: mFriendRequests | std::views::values) {
        out.push_back(req);
    }
    return out;
}

auto NtStore::listPendingFriendRequests() const -> std::vector<CloverNT::Nt::FriendRequestInfo> {
    std::lock_guard                              lock(mDomainMutex);
    std::vector<CloverNT::Nt::FriendRequestInfo> out;
    for (const auto& flag: mPendingFriendFlags) {
        if (const auto it = mFriendRequests.find(flag); it != mFriendRequests.end()) {
            out.push_back(it->second);
        }
    }
    return out;
}

void NtStore::upsertDoubtFriendRequest(CloverNT::Nt::FriendRequestInfo req, const std::string_view groupCode) {
    if (req.flag.empty()) {
        return;
    }
    std::lock_guard lock(mDomainMutex);
    if (!mDoubtFriendRequests.contains(req.flag)) {
        while (mDoubtFriendRequests.size() >= kMaxDoubtFriendRequests && !mDoubtFriendRequestOrder.empty()) {
            const auto oldFlag = std::move(mDoubtFriendRequestOrder.front());
            mDoubtFriendRequestOrder.pop_front();
            if (const auto oldIt = mDoubtFriendRequests.find(oldFlag); oldIt != mDoubtFriendRequests.end()) {
                if (!oldIt->second.initiatorUid.empty()) {
                    mDoubtGroupCodes.erase(oldIt->second.initiatorUid);
                }
                mDoubtFriendRequests.erase(oldIt);
            }
        }
        mDoubtFriendRequestOrder.push_back(req.flag);
    }
    if (!req.initiatorUid.empty() && !groupCode.empty() && groupCode != "0") {
        mDoubtGroupCodes[req.initiatorUid] = std::string{groupCode};
    }
    mDoubtFriendRequests[req.flag] = std::move(req);
}

void NtStore::replaceDoubtFriendRequests(std::vector<CloverNT::Nt::FriendRequestInfo> reqs,
                                         std::unordered_map<std::string, std::string> uidToGroupCode) {
    std::lock_guard lock(mDomainMutex);
    mDoubtFriendRequestOrder.clear();
    mDoubtFriendRequests.clear();
    mDoubtGroupCodes.clear();
    for (auto& r: reqs) {
        if (!r.flag.empty()) {
            if (!mDoubtFriendRequests.contains(r.flag)) {
                while (mDoubtFriendRequests.size() >= kMaxDoubtFriendRequests && !mDoubtFriendRequestOrder.empty()) {
                    const auto oldFlag = std::move(mDoubtFriendRequestOrder.front());
                    mDoubtFriendRequestOrder.pop_front();
                    if (const auto oldIt = mDoubtFriendRequests.find(oldFlag); oldIt != mDoubtFriendRequests.end()) {
                        if (!oldIt->second.initiatorUid.empty()) {
                            mDoubtGroupCodes.erase(oldIt->second.initiatorUid);
                        }
                        mDoubtFriendRequests.erase(oldIt);
                    }
                }
                mDoubtFriendRequestOrder.push_back(r.flag);
            }
            if (!r.initiatorUid.empty()) {
                if (const auto gIt = uidToGroupCode.find(r.initiatorUid); gIt != uidToGroupCode.end()) {
                    mDoubtGroupCodes[r.initiatorUid] = gIt->second;
                }
            }
            mDoubtFriendRequests[r.flag] = std::move(r);
        }
    }
}

void NtStore::removeDoubtFriendRequest(const std::string_view flagOrUid) {
    if (flagOrUid.empty()) {
        return;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string key{flagOrUid};
    if (const auto it = mDoubtFriendRequests.find(key); it != mDoubtFriendRequests.end()) {
        mDoubtGroupCodes.erase(it->second.initiatorUid);
        mDoubtFriendRequests.erase(it);
        std::erase(mDoubtFriendRequestOrder, key);
        return;
    }
    for (auto it = mDoubtFriendRequests.begin(); it != mDoubtFriendRequests.end();) {
        if (it->second.initiatorUid == flagOrUid) {
            std::erase(mDoubtFriendRequestOrder, it->first);
            it = mDoubtFriendRequests.erase(it);
        } else {
            ++it;
        }
    }
    mDoubtGroupCodes.erase(key);
}

auto NtStore::getDoubtFriendGroupCode(const std::string_view uid) const -> std::string {
    if (uid.empty()) {
        return {};
    }
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mDoubtGroupCodes.find(std::string{uid}); it != mDoubtGroupCodes.end()) {
        return it->second;
    }
    return {};
}

auto NtStore::listDoubtFriendRequests() const -> std::vector<CloverNT::Nt::FriendRequestInfo> {
    std::lock_guard                              lock(mDomainMutex);
    std::vector<CloverNT::Nt::FriendRequestInfo> out;
    out.reserve(mDoubtFriendRequests.size());
    for (const auto& req: mDoubtFriendRequests | std::views::values) {
        out.push_back(req);
    }
    return out;
}

void NtStore::upsertGroupRequest(CloverNT::Nt::GroupRequestInfo req) {
    if (req.flag.empty()) {
        return;
    }
    std::lock_guard lock(mDomainMutex);
    if (!mGroupRequests.contains(req.flag)) {
        while (mGroupRequests.size() >= kMaxGroupRequests && !mGroupRequestOrder.empty()) {
            const auto oldFlag = std::move(mGroupRequestOrder.front());
            mGroupRequestOrder.pop_front();
            mGroupRequests.erase(oldFlag);
        }
        mGroupRequestOrder.push_back(req.flag);
    }
    mGroupRequests[req.flag] = std::move(req);
}

bool NtStore::patchGroupRequestUins(const std::string_view flag,
                                    const std::int64_t     initiatorUin,
                                    const std::int64_t     invitorUin,
                                    const std::int64_t     actorUin) {
    if (flag.empty()) {
        return false;
    }
    std::lock_guard lock(mDomainMutex);
    const auto      it = mGroupRequests.find(std::string{flag});
    if (it == mGroupRequests.end()) {
        return false;
    }
    bool changed = false;
    if (it->second.initiatorUin <= 0 && initiatorUin > 0) {
        it->second.initiatorUin = initiatorUin;
        changed                 = true;
    }
    if (it->second.invitorUin <= 0 && invitorUin > 0) {
        it->second.invitorUin = invitorUin;
        changed               = true;
    }
    if (it->second.actorUin <= 0 && actorUin > 0) {
        it->second.actorUin = actorUin;
        changed             = true;
    }
    return changed;
}

void NtStore::removeGroupRequest(const std::string_view flag) {
    if (flag.empty()) {
        return;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string k{flag};
    if (mGroupRequests.erase(k) > 0) {
        std::erase(mGroupRequestOrder, k);
    }
}

auto NtStore::getGroupRequest(const std::string_view flag) const -> std::optional<CloverNT::Nt::GroupRequestInfo> {
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mGroupRequests.find(std::string{flag}); it != mGroupRequests.end()) {
        return it->second;
    }
    return std::nullopt;
}

auto NtStore::listGroupRequests() const -> std::vector<CloverNT::Nt::GroupRequestInfo> {
    std::lock_guard                             lock(mDomainMutex);
    std::vector<CloverNT::Nt::GroupRequestInfo> out;
    out.reserve(mGroupRequests.size());
    for (const auto& req: mGroupRequests | std::views::values) {
        out.push_back(req);
    }
    return out;
}

void NtStore::setRecentPinnedState(const std::int32_t chatType, const std::string_view peerUid, const bool pinned) {
    if (peerUid.empty()) {
        return;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string key = std::format("{}:{}", chatType, peerUid);
    if (!mPinnedContacts.contains(key)) {
        if (mPinnedContactsOrder.size() >= kMaxPinnedContactCaches) {
            mPinnedContacts.erase(mPinnedContactsOrder.front());
            mPinnedContactsOrder.pop_front();
        }
        mPinnedContactsOrder.push_back(key);
    }
    mPinnedContacts[key] = pinned;
}

auto NtStore::getRecentPinnedState(const std::int32_t chatType, const std::string_view peerUid) const
        -> std::optional<bool> {
    if (peerUid.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(mDomainMutex);
    if (const auto it = mPinnedContacts.find(std::format("{}:{}", chatType, peerUid)); it != mPinnedContacts.end()) {
        return it->second;
    }
    return std::nullopt;
}

auto NtStore::uptimeMs() const noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - mStartTime).count();
}

} // namespace CloverNT::Core::Nt
