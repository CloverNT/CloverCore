#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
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

    [[nodiscard]] auto ComputeDeterministicMessageId(const std::string_view compositeKey) noexcept -> std::int32_t {
        std::uint64_t h = 0xCBF29CE484222325ull;
        for (const unsigned char ch: compositeKey) {
            h ^= ch;
            h *= 0x100000001B3ull;
        }
        h ^= h >> 30;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 27;
        h *= 0x94D049BB133111EBull;
        h ^= h >> 31;

        constexpr std::uint32_t kMinId = 1'000'000u;
        constexpr std::uint32_t kSpan  = 0x7FFFFFFEu - kMinId;
        const auto              folded = static_cast<std::uint32_t>((h ^ (h >> 32)) & 0xFFFFFFFFu);
        return static_cast<std::int32_t>(kMinId + (folded % kSpan));
    }

    [[nodiscard]] auto StepCollisionProbe(const std::int32_t cur) noexcept -> std::int32_t {
        constexpr std::uint32_t kMinId = 1'000'000u;
        constexpr std::uint32_t kSpan  = 0x7FFFFFFEu - kMinId;
        const auto              next   = static_cast<std::uint32_t>(cur) * 1664525u + 1013904223u;
        return static_cast<std::int32_t>(kMinId + (next % kSpan));
    }

    [[nodiscard]] auto ParseI64(const std::string_view sv, const std::int64_t def = 0) noexcept -> std::int64_t {
        if (sv.empty()) {
            return def;
        }
        std::int64_t v       = def;
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
        return (ec == std::errc{} && ptr == sv.data() + sv.size()) ? v : def;
    }

    [[nodiscard]] auto MessageIndexDbPath() -> std::filesystem::path {
        const auto dataDir = Host::GetDataDirectory();
        if (dataDir.empty()) {
            return {};
        }
        return dataDir / "nt" / "message_index.sqlite";
    }

    [[nodiscard]] auto LegacyTsvIndexPath() -> std::filesystem::path {
        const auto dataDir = Host::GetDataDirectory();
        if (dataDir.empty()) {
            return {};
        }
        return dataDir / "nt" / "message_index.tsv";
    }

    [[nodiscard]] auto ColumnText(sqlite3_stmt* stmt, const int col) -> std::string {
        const auto* ptr = reinterpret_cast<const char*>(sqlite3_column_text(stmt, col));
        const int   len = sqlite3_column_bytes(stmt, col);
        return (ptr != nullptr && len > 0) ? std::string{ptr, static_cast<std::size_t>(len)} : std::string{};
    }

} // namespace

NtStore::NtStore() : mStartTime(std::chrono::steady_clock::now()) {}

NtStore::~NtStore() noexcept {
    std::lock_guard lock(mMessageMutex);
    closeMessageDbLocked();
}

auto NtStore::instance() noexcept -> NtStore& {
    static NtStore sInstance{};
    return sInstance;
}

void NtStore::closeMessageDbLocked() noexcept {
    if (mUpsertMsgStmt != nullptr) {
        sqlite3_finalize(mUpsertMsgStmt);
        mUpsertMsgStmt = nullptr;
    }
    if (mMsgDb != nullptr) {
        sqlite3_close_v2(mMsgDb);
        mMsgDb = nullptr;
    }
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
        closeMessageDbLocked();
        mDbInitialized    = false;
        mWritesSincePrune = 0;
        mMessageLru.clear();
        mMessageLruPos.clear();
        mByShortId.clear();
        mByRawMsgId.clear();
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
        mGroupMembers.clear();
        mGroupMutedUids.clear();
        mAnnouncementsLru.clear();
        mGroupAnnouncements.clear();
        mEmojiLikesOrder.clear();
        mEmojiLikesByMsgId.clear();
        mFriendRequests.clear();
        mPendingFriendFlags.clear();
        mDoubtFriendRequests.clear();
        mDoubtGroupCodes.clear();
        mGroupRequests.clear();
        mPinnedContactsOrder.clear();
        mPinnedContacts.clear();
    }
    mMessagesReceived.store(0, std::memory_order_relaxed);
    mMessagesSent.store(0, std::memory_order_relaxed);
    mLastMessageTime.store(0, std::memory_order_relaxed);
    mStartTime = std::chrono::steady_clock::now();
}

void NtStore::evictOldestMessageLocked() const {
    if (mMessageLru.empty()) {
        return;
    }
    const auto oldest = mMessageLru.front();
    mMessageLru.pop_front();
    mMessageLruPos.erase(oldest);
    if (const auto oldIt = mByShortId.find(oldest); oldIt != mByShortId.end()) {
        mByCompositeKey.erase(MakeMsgCompositeKey(oldIt->second.chatType, oldIt->second.peerUid, oldIt->second.msgId));
        if (const auto rIt = mByRawMsgId.find(oldIt->second.msgId); rIt != mByRawMsgId.end() && rIt->second == oldest) {
            mByRawMsgId.erase(rIt);
        }
        if (oldIt->second.msgSeq != 0) {
            if (const auto sIt = mBySeqKey.find(
                        MakeMsgSeqKey(oldIt->second.chatType, oldIt->second.peerUid, oldIt->second.msgSeq));
                sIt != mBySeqKey.end() && sIt->second == oldest) {
                mBySeqKey.erase(sIt);
            }
        }
        mByShortId.erase(oldIt);
    }
}

void NtStore::insertMessageInMemoryLocked(StoredMessageRef ref) const {
    const auto compKey = MakeMsgCompositeKey(ref.chatType, ref.peerUid, ref.msgId);
    if (const auto posIt = mMessageLruPos.find(ref.messageId); posIt != mMessageLruPos.end()) {
        mMessageLru.splice(mMessageLru.end(), mMessageLru, posIt->second);
    } else {
        if (mMessageLru.size() >= kMaxMessageIndex) {
            evictOldestMessageLocked();
        }
        mMessageLru.push_back(ref.messageId);
        mMessageLruPos[ref.messageId] = std::prev(mMessageLru.end());
    }
    mByCompositeKey[compKey] = ref.messageId;
    mByRawMsgId[ref.msgId]   = ref.messageId;
    if (ref.msgSeq != 0) {
        mBySeqKey[MakeMsgSeqKey(ref.chatType, ref.peerUid, ref.msgSeq)] = ref.messageId;
    }
    mByShortId[ref.messageId] = std::move(ref);
}

void NtStore::ensureMessageDbReadyLocked() const {
    if (mDbInitialized) {
        return;
    }
    mDbInitialized = true;

    const auto dbPath = MessageIndexDbPath();
    if (dbPath.empty()) {
        return;
    }
    std::error_code ec;
    if (dbPath.has_parent_path()) {
        std::filesystem::create_directories(dbPath.parent_path(), ec);
    }
    const std::string dbUtf8 = CloverNT::Utils::PathToUtf8(dbPath);
    if (sqlite3_open_v2(
                dbUtf8.c_str(), &mMsgDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr) !=
        SQLITE_OK) {
        if (mMsgDb != nullptr) {
            sqlite3_close_v2(mMsgDb);
            mMsgDb = nullptr;
        }
        return;
    }

    static constexpr auto kInitSql = "PRAGMA journal_mode=WAL;"
                                     "PRAGMA synchronous=NORMAL;"
                                     "PRAGMA busy_timeout=2000;"
                                     "CREATE TABLE IF NOT EXISTS message_index ("
                                     "  seq_order INTEGER PRIMARY KEY AUTOINCREMENT,"
                                     "  message_id INTEGER NOT NULL UNIQUE,"
                                     "  chat_type INTEGER NOT NULL,"
                                     "  peer_uid TEXT NOT NULL,"
                                     "  group_id INTEGER NOT NULL,"
                                     "  msg_id TEXT NOT NULL,"
                                     "  msg_seq INTEGER NOT NULL,"
                                     "  msg_random INTEGER NOT NULL,"
                                     "  sender_uin INTEGER NOT NULL,"
                                     "  sender_uid TEXT NOT NULL,"
                                     "  timestamp INTEGER NOT NULL"
                                     ");";
    if (sqlite3_exec(mMsgDb, kInitSql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close_v2(mMsgDb);
        mMsgDb = nullptr;
        return;
    }

    static constexpr auto kUpsertSql =
            "INSERT INTO message_index "
            "(message_id, chat_type, peer_uid, group_id, msg_id, msg_seq, msg_random, sender_uin, sender_uid, "
            "timestamp) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
            "ON CONFLICT(message_id) DO UPDATE SET "
            "chat_type=excluded.chat_type, peer_uid=excluded.peer_uid, group_id=excluded.group_id, "
            "msg_id=excluded.msg_id, msg_seq=excluded.msg_seq, msg_random=excluded.msg_random, "
            "sender_uin=excluded.sender_uin, sender_uid=excluded.sender_uid, timestamp=excluded.timestamp;";
    (void) sqlite3_prepare_v2(mMsgDb, kUpsertSql, -1, &mUpsertMsgStmt, nullptr);

    sqlite3_stmt* loadStmt = nullptr;
    const auto    loadSql  = std::format(
            "SELECT message_id, chat_type, peer_uid, group_id, msg_id, msg_seq, msg_random, sender_uin, sender_uid, "
            "timestamp FROM ("
            "  SELECT * FROM message_index ORDER BY seq_order DESC LIMIT {}"
            ") ORDER BY seq_order ASC;",
            kMaxMessageIndex);
    std::size_t loadedCount = 0;
    if (sqlite3_prepare_v2(mMsgDb, loadSql.c_str(), -1, &loadStmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(loadStmt) == SQLITE_ROW) {
            StoredMessageRef ref{};
            ref.messageId = sqlite3_column_int(loadStmt, 0);
            ref.chatType  = sqlite3_column_int(loadStmt, 1);
            ref.peerUid   = ColumnText(loadStmt, 2);
            ref.groupId   = sqlite3_column_int64(loadStmt, 3);
            ref.msgId     = ColumnText(loadStmt, 4);
            ref.msgSeq    = sqlite3_column_int64(loadStmt, 5);
            ref.msgRandom = sqlite3_column_int64(loadStmt, 6);
            ref.senderUin = sqlite3_column_int64(loadStmt, 7);
            ref.senderUid = ColumnText(loadStmt, 8);
            ref.timestamp = sqlite3_column_int64(loadStmt, 9);
            if (ref.messageId > 0 && !ref.msgId.empty()) {
                insertMessageInMemoryLocked(std::move(ref));
                ++loadedCount;
            }
        }
        sqlite3_finalize(loadStmt);
    }

    if (loadedCount == 0) {
        const auto legacyPath = LegacyTsvIndexPath();
        if (!legacyPath.empty() && std::filesystem::is_regular_file(legacyPath, ec) && !ec) {
            if (std::ifstream ifs(legacyPath); ifs) {
                (void) sqlite3_exec(mMsgDb, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);
                std::string line;
                while (std::getline(ifs, line)) {
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    if (line.empty()) {
                        continue;
                    }
                    std::vector<std::string_view> cols;
                    cols.reserve(10);
                    std::size_t start = 0;
                    while (start <= line.size()) {
                        const auto tab = line.find('\t', start);
                        if (tab == std::string::npos) {
                            cols.emplace_back(line.data() + start, line.size() - start);
                            break;
                        }
                        cols.emplace_back(line.data() + start, tab - start);
                        start = tab + 1;
                    }
                    if (cols.size() < 6) {
                        continue;
                    }
                    StoredMessageRef ref{};
                    ref.messageId = static_cast<std::int32_t>(ParseI64(cols[0], 0));
                    ref.chatType  = static_cast<std::int32_t>(ParseI64(cols[1], 0));
                    ref.peerUid.assign(cols[2]);
                    ref.groupId = ParseI64(cols[3], 0);
                    ref.msgId.assign(cols[4]);
                    ref.msgSeq = ParseI64(cols[5], 0);
                    if (cols.size() >= 7) {
                        ref.msgRandom = ParseI64(cols[6], 0);
                    }
                    if (cols.size() >= 8) {
                        ref.senderUin = ParseI64(cols[7], 0);
                    }
                    if (cols.size() >= 9) {
                        ref.senderUid.assign(cols[8]);
                    }
                    if (cols.size() >= 10) {
                        ref.timestamp = ParseI64(cols[9], 0);
                    }
                    if (ref.messageId > 0 && !ref.msgId.empty()) {
                        persistMessageLocked(ref);
                        insertMessageInMemoryLocked(std::move(ref));
                    }
                }
                (void) sqlite3_exec(mMsgDb, "COMMIT;", nullptr, nullptr, nullptr);
            }
        }
    }
}

void NtStore::persistMessageLocked(const StoredMessageRef& ref) const {
    if (mMsgDb == nullptr || mUpsertMsgStmt == nullptr || ref.messageId <= 0 || ref.msgId.empty()) {
        return;
    }
    sqlite3_reset(mUpsertMsgStmt);
    sqlite3_clear_bindings(mUpsertMsgStmt);
    sqlite3_bind_int(mUpsertMsgStmt, 1, ref.messageId);
    sqlite3_bind_int(mUpsertMsgStmt, 2, ref.chatType);
    sqlite3_bind_text(mUpsertMsgStmt, 3, ref.peerUid.data(), static_cast<int>(ref.peerUid.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int64(mUpsertMsgStmt, 4, ref.groupId);
    sqlite3_bind_text(mUpsertMsgStmt, 5, ref.msgId.data(), static_cast<int>(ref.msgId.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int64(mUpsertMsgStmt, 6, ref.msgSeq);
    sqlite3_bind_int64(mUpsertMsgStmt, 7, ref.msgRandom);
    sqlite3_bind_int64(mUpsertMsgStmt, 8, ref.senderUin);
    sqlite3_bind_text(
            mUpsertMsgStmt, 9, ref.senderUid.data(), static_cast<int>(ref.senderUid.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int64(mUpsertMsgStmt, 10, ref.timestamp);
    (void) sqlite3_step(mUpsertMsgStmt);
    sqlite3_reset(mUpsertMsgStmt);

    if (++mWritesSincePrune >= 2048) {
        mWritesSincePrune   = 0;
        const auto pruneSql = std::format("DELETE FROM message_index WHERE seq_order NOT IN ("
                                          "  SELECT seq_order FROM message_index ORDER BY seq_order DESC LIMIT {}"
                                          ");",
                                          kMaxMessageIndex);
        (void) sqlite3_exec(mMsgDb, pruneSql.c_str(), nullptr, nullptr, nullptr);
    }
}

void NtStore::recordIdentityLocked(const std::string& uid, const std::int64_t uin) {
    if (uid.empty() || uin <= 0) {
        return;
    }
    if (const auto posIt = mIdentityLruPos.find(uin); posIt != mIdentityLruPos.end()) {
        mIdentityLru.splice(mIdentityLru.end(), mIdentityLru, posIt->second);
    } else {
        if (mIdentityLru.size() >= kMaxIdentityCache) {
            const auto oldUin = mIdentityLru.front();
            mIdentityLru.pop_front();
            mIdentityLruPos.erase(oldUin);
            if (const auto uIt = mUinToUid.find(oldUin); uIt != mUinToUid.end()) {
                mUidToUin.erase(uIt->second);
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
    std::lock_guard lock(mAccountMutex);
    if (mSelf.uin != 0 && uin != 0 && mSelf.uin != uin) {
        mCachedSkeyUin = 0;
        mCachedSkey.clear();
        mCachedSkeyExpiresAt = {};
    }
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

auto NtStore::internMessage(const std::int32_t     chatType,
                            const std::string_view peerUid,
                            const std::int64_t     groupId,
                            const std::string_view msgId,
                            const std::int64_t     msgSeq,
                            const std::int64_t     msgRandom,
                            const std::int64_t     senderUin,
                            const std::string_view senderUid,
                            const std::int64_t     timestamp) -> std::int32_t {
    if (msgId.empty()) {
        return 0;
    }
    recordLastMessageTime(timestamp);

    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();

    const std::string compKey = MakeMsgCompositeKey(chatType, peerUid, msgId);
    if (const auto it = mByCompositeKey.find(compKey); it != mByCompositeKey.end()) {
        if (const auto refIt = mByShortId.find(it->second); refIt != mByShortId.end()) {
            bool updated = false;
            if (msgSeq != 0 && refIt->second.msgSeq != msgSeq) {
                refIt->second.msgSeq                                = msgSeq;
                mBySeqKey[MakeMsgSeqKey(chatType, peerUid, msgSeq)] = it->second;
                updated                                             = true;
            }
            if (msgRandom != 0 && refIt->second.msgRandom == 0) {
                refIt->second.msgRandom = msgRandom;
                updated                 = true;
            }
            if (groupId != 0 && refIt->second.groupId == 0) {
                refIt->second.groupId = groupId;
                updated               = true;
            }
            if (senderUin != 0 && refIt->second.senderUin == 0) {
                refIt->second.senderUin = senderUin;
                updated                 = true;
            }
            if (!senderUid.empty() && refIt->second.senderUid.empty()) {
                refIt->second.senderUid = std::string{senderUid};
                updated                 = true;
            }
            if (timestamp > 0 && refIt->second.timestamp == 0) {
                refIt->second.timestamp = timestamp;
                updated                 = true;
            }
            if (const auto posIt = mMessageLruPos.find(it->second); posIt != mMessageLruPos.end()) {
                mMessageLru.splice(mMessageLru.end(), mMessageLru, posIt->second);
            }
            if (updated) {
                persistMessageLocked(refIt->second);
            }
        }
        return it->second;
    }

    if (mMessageLru.size() >= kMaxMessageIndex) {
        evictOldestMessageLocked();
    }

    std::int32_t shortId = ComputeDeterministicMessageId(compKey);
    while (mByShortId.contains(shortId)) {
        shortId = StepCollisionProbe(shortId);
    }

    StoredMessageRef ref{
            .messageId = shortId,
            .chatType  = chatType,
            .peerUid   = std::string{peerUid},
            .groupId   = groupId,
            .msgId     = std::string{msgId},
            .msgSeq    = msgSeq,
            .msgRandom = msgRandom,
            .senderUin = senderUin,
            .senderUid = std::string{senderUid},
            .timestamp = timestamp,
    };
    persistMessageLocked(ref);
    insertMessageInMemoryLocked(std::move(ref));
    return shortId;
}

auto NtStore::lookupMessageById(const std::int32_t messageId) const -> std::optional<StoredMessageRef> {
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    if (const auto it = mByShortId.find(messageId); it != mByShortId.end()) {
        return it->second;
    }
    return std::nullopt;
}

auto NtStore::lookupMessageByRawMsgId(const std::string_view msgId) const -> std::optional<StoredMessageRef> {
    if (msgId.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    if (const auto it = mByRawMsgId.find(std::string{msgId}); it != mByRawMsgId.end()) {
        if (const auto refIt = mByShortId.find(it->second); refIt != mByShortId.end()) {
            return refIt->second;
        }
    }
    return std::nullopt;
}

auto NtStore::lookupMessageByMsgId(const std::int32_t     chatType,
                                   const std::string_view peerUid,
                                   const std::string_view msgId) const -> std::optional<StoredMessageRef> {
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    if (const auto it = mByCompositeKey.find(MakeMsgCompositeKey(chatType, peerUid, msgId));
        it != mByCompositeKey.end()) {
        if (const auto refIt = mByShortId.find(it->second); refIt != mByShortId.end()) {
            return refIt->second;
        }
    }
    return std::nullopt;
}

auto NtStore::lookupMessageBySeq(const std::int32_t     chatType,
                                 const std::string_view peerUid,
                                 const std::int64_t     msgSeq) const -> std::optional<StoredMessageRef> {
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    if (const auto it = mBySeqKey.find(MakeMsgSeqKey(chatType, peerUid, msgSeq)); it != mBySeqKey.end()) {
        if (const auto refIt = mByShortId.find(it->second); refIt != mByShortId.end()) {
            return refIt->second;
        }
    }
    return std::nullopt;
}

void NtStore::recordForwardResId(const std::string_view resId, const std::int32_t messageId) {
    if (resId.empty() || messageId <= 0) {
        return;
    }
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    StoredForwardRef fref{.messageId = messageId};
    if (const auto refIt = mByShortId.find(messageId); refIt != mByShortId.end()) {
        fref.chatType    = refIt->second.chatType;
        fref.peerUid     = refIt->second.peerUid;
        fref.rootMsgId   = refIt->second.msgId;
        fref.parentMsgId = refIt->second.msgId;
    }
    const std::string key{resId};
    if (!mByForwardResId.contains(key)) {
        if (mForwardResIdOrder.size() >= kMaxMessageIndex) {
            mByForwardResId.erase(mForwardResIdOrder.front());
            mForwardResIdOrder.pop_front();
        }
        mForwardResIdOrder.push_back(key);
    }
    mByForwardResId[key] = std::move(fref);
}

void NtStore::recordForwardResId(const std::string_view resId, StoredForwardRef ref) {
    if (resId.empty()) {
        return;
    }
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    const std::string key{resId};
    if (!mByForwardResId.contains(key)) {
        if (mForwardResIdOrder.size() >= kMaxMessageIndex) {
            mByForwardResId.erase(mForwardResIdOrder.front());
            mForwardResIdOrder.pop_front();
        }
        mForwardResIdOrder.push_back(key);
    } else {
        const auto& [chatType, peerUid, rootMsgId, parentMsgId, messageId] = mByForwardResId[key];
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
        if (ref.messageId <= 0) {
            ref.messageId = messageId;
        }
    }
    mByForwardResId[key] = std::move(ref);
}

auto NtStore::lookupForwardResId(const std::string_view resId) const -> std::optional<StoredForwardRef> {
    if (resId.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    if (const auto it = mByForwardResId.find(std::string{resId}); it != mByForwardResId.end()) {
        return it->second;
    }
    return std::nullopt;
}

auto NtStore::lookupMessageByForwardResId(const std::string_view resId) const -> std::optional<StoredMessageRef> {
    if (resId.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(mMessageMutex);
    ensureMessageDbReadyLocked();
    if (const auto it = mByForwardResId.find(std::string{resId}); it != mByForwardResId.end()) {
        if (it->second.messageId > 0) {
            if (const auto refIt = mByShortId.find(it->second.messageId); refIt != mByShortId.end()) {
                return refIt->second;
            }
        }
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
    } else if (!elem.sourcePath.empty() || !mMediaByPrimaryKey[pk].sourcePath.empty()) {
        if (elem.sourcePath.empty()) {
            elem.sourcePath = mMediaByPrimaryKey[pk].sourcePath;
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

    std::int64_t maybeShortId = 0;
    if (const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), maybeShortId);
        ec == std::errc{} && ptr == token.data() + token.size() && maybeShortId > 0 &&
        maybeShortId <= std::numeric_limits<std::int32_t>::max()) {
        if (const auto msgRef = lookupMessageById(static_cast<std::int32_t>(maybeShortId))) {
            std::lock_guard lock(mMediaMutex);
            if (const auto msgIt = mMediaKeysByMsgId.find(msgRef->msgId); msgIt != mMediaKeysByMsgId.end()) {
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
    mGroups[group.groupId] = std::move(group);
}

void NtStore::removeGroup(const std::int64_t groupId) {
    std::lock_guard lock(mDomainMutex);
    mGroups.erase(groupId);
    mGroupIsConf.erase(groupId);
    mGroupMembers.erase(groupId);
    std::erase(mGroupMembersLru, groupId);
    mGroupMutedUids.erase(groupId);
    mGroupAnnouncements.erase(groupId);
    std::erase(mAnnouncementsLru, groupId);
}

void NtStore::clearGroups() {
    std::lock_guard lock(mDomainMutex);
    mGroups.clear();
    mGroupIsConf.clear();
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
        return it->second;
    }
    return std::nullopt;
}

auto NtStore::listGroups() const -> std::vector<CloverNT::Nt::GroupInfo> {
    std::lock_guard                      lock(mDomainMutex);
    std::vector<CloverNT::Nt::GroupInfo> out;
    out.reserve(mGroups.size());
    for (const auto& grp: mGroups | std::views::values) {
        out.push_back(grp);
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
    std::lock_guard lock(mDomainMutex);
    if (!mGroupMembers.contains(groupId)) {
        if (mGroupMembersLru.size() >= kMaxGroupMemberCaches) {
            const auto oldGroup = mGroupMembersLru.front();
            mGroupMembersLru.pop_front();
            mGroupMembers.erase(oldGroup);
            mGroupMutedUids.erase(oldGroup);
        }
        mGroupMembersLru.push_back(groupId);
    }
    auto&                                        grpMap = mGroupMembers[groupId];
    std::optional<CloverNT::Nt::GroupMemberInfo> prev;
    if (const auto it = grpMap.find(member.uid); it != grpMap.end()) {
        prev = it->second;
    }
    if (member.shutUpTimestamp > 0) {
        mGroupMutedUids[groupId].insert(member.uid);
    } else if (const auto muIt = mGroupMutedUids.find(groupId); muIt != mGroupMutedUids.end()) {
        muIt->second.erase(member.uid);
    }
    grpMap[member.uid] = std::move(member);
    return prev;
}

auto NtStore::syncGroupShutUpMembers(const std::int64_t                                groupId,
                                     const std::vector<CloverNT::Nt::GroupMemberInfo>& currentMuted)
        -> std::vector<CloverNT::Nt::GroupMemberInfo> {
    std::vector<CloverNT::Nt::GroupMemberInfo> unmuted;
    if (groupId <= 0) {
        return unmuted;
    }
    std::lock_guard                 lock(mDomainMutex);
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
                it->second.shutUpTimestamp = 0;
                unmuted.push_back(it->second);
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
            return mIt->second;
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
    if (!mGroupAnnouncements.contains(groupId)) {
        if (mAnnouncementsLru.size() >= kMaxAnnouncementCaches) {
            mGroupAnnouncements.erase(mAnnouncementsLru.front());
            mAnnouncementsLru.pop_front();
        }
        mAnnouncementsLru.push_back(groupId);
    }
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
    mFriendRequests.clear();
    for (auto& r: allReqs) {
        if (!r.flag.empty()) {
            mFriendRequests[r.flag] = std::move(r);
        }
    }
    mPendingFriendFlags = std::move(pendingFlags);
}

void NtStore::removeFriendRequest(const std::string_view flag) {
    if (flag.empty()) {
        return;
    }
    std::lock_guard   lock(mDomainMutex);
    const std::string k{flag};
    mPendingFriendFlags.erase(k);
    mFriendRequests.erase(k);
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
    if (!req.initiatorUid.empty() && !groupCode.empty() && groupCode != "0") {
        mDoubtGroupCodes[req.initiatorUid] = std::string{groupCode};
    }
    mDoubtFriendRequests[req.flag] = std::move(req);
}

void NtStore::replaceDoubtFriendRequests(std::vector<CloverNT::Nt::FriendRequestInfo> reqs,
                                         std::unordered_map<std::string, std::string> uidToGroupCode) {
    std::lock_guard lock(mDomainMutex);
    mDoubtFriendRequests.clear();
    for (auto& r: reqs) {
        if (!r.flag.empty()) {
            mDoubtFriendRequests[r.flag] = std::move(r);
        }
    }
    mDoubtGroupCodes = std::move(uidToGroupCode);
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
        return;
    }
    for (auto it = mDoubtFriendRequests.begin(); it != mDoubtFriendRequests.end();) {
        if (it->second.initiatorUid == flagOrUid) {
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
    mGroupRequests[req.flag] = std::move(req);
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
