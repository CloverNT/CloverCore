#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Nt/Session/KernelCallbackCorrelator.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt {

DeadlineTimer::DeadlineTimer() : mThread(&DeadlineTimer::runLoop, this) {}

DeadlineTimer::~DeadlineTimer() noexcept {
    shutdown();
}

auto DeadlineTimer::schedule(const std::uint32_t timeoutMs, std::function<void()> onTimeout) -> std::uint64_t {
    if (!onTimeout) {
        return 0;
    }
    const auto    deadline = Clock::now() + std::chrono::milliseconds{timeoutMs > 0 ? timeoutMs : 1u};
    std::uint64_t id{0};
    {
        std::lock_guard lock(mMutex);
        if (mStopping) {
            return 0;
        }
        id             = mNextId++;
        mCallbacks[id] = std::move(onTimeout);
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
    if (mCallbacks.empty()) {
        mHeap = {};
    } else if (mHeap.size() > 64 && mHeap.size() > mCallbacks.size() * 4) {
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> compacted;
        while (!mHeap.empty()) {
            const auto top = mHeap.top();
            mHeap.pop();
            if (mCallbacks.contains(top.id)) {
                compacted.push(top);
            }
        }
        mHeap = std::move(compacted);
    }
}

void DeadlineTimer::cancelAll() noexcept {
    std::lock_guard lock(mMutex);
    mCallbacks.clear();
    mHeap = {};
}

void DeadlineTimer::shutdown() noexcept {
    {
        std::lock_guard lock(mMutex);
        if (mStopping) {
            return;
        }
        mStopping = true;
        mCallbacks.clear();
        mHeap = {};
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
            std::unique_lock  lock(mMutex);
            Clock::time_point now{};
            for (;;) {
                if (mStopping) {
                    return;
                }
                while (!mHeap.empty() && !mCallbacks.contains(mHeap.top().id)) {
                    mHeap.pop();
                }
                if (mHeap.empty()) {
                    mCv.wait(lock);
                    continue;
                }
                now = Clock::now();
                if (mHeap.top().deadline <= now) {
                    break;
                }
                const auto nextDeadline = mHeap.top().deadline;
                mCv.wait_until(lock, nextDeadline);
            }
            while (!mHeap.empty() && mHeap.top().deadline <= now) {
                const auto id = mHeap.top().id;
                mHeap.pop();
                if (const auto it = mCallbacks.find(id); it != mCallbacks.end()) {
                    ready.push_back(std::move(it->second));
                    mCallbacks.erase(it);
                }
            }
            if (mCallbacks.empty()) {
                mHeap = {};
            }
        }
        for (auto& cb: ready) {
            try {
                cb();
            } catch (...) {}
        }
    }
}

namespace {

    template <class Key, class Value>
    using KeyedMap = std::conditional_t<std::same_as<Key, std::string>,
                                        ::CloverNT::Utils::StringMap<Value>,
                                        std::unordered_map<Key, Value>>;

    template <class T>
    struct WaiterEntry {
        std::uint64_t     id{};
        std::uint64_t     timerId{};
        Async::Promise<T> promise;
    };

    template <class T>
    struct IdleWaiterEntry {
        std::uint64_t                    id{};
        std::uint64_t                    timerId{};
        std::uint32_t                    idleMs{};
        DeadlineTimer::Clock::time_point deadline{};
        Async::Promise<T>                promise;
    };

    struct AddSendMsgWaiter {
        std::uint64_t                                           id{};
        std::uint64_t                                           timerId{};
        std::function<bool(const CloverNT::Nt::MessageRecord&)> predicate;
        Async::Promise<CloverNT::Nt::MessageRecord>             promise;
    };

    struct GroupSearchWaiter {
        std::uint64_t                                                id{};
        std::uint64_t                                                timerId{};
        std::string                                                  keyword;
        Async::Promise<std::vector<CloverNT::Nt::SearchGroupResult>> promise;
    };

    struct LocalInfoSearchWaiter {
        std::uint64_t               id{};
        std::uint64_t               hardTimerId{};
        std::uint64_t               quietTimerId{};
        std::uint32_t               searchId{};
        std::int32_t                searchType{};
        std::optional<std::int32_t> expectedSingleType;
        std::uint64_t               quietGen{0};
        nlohmann::json              results{nlohmann::json::object()};
        bool                        receivedAny{false};
        Async::Promise<std::string> promise;
    };

    template <class T>
    using WaiterList = std::vector<WaiterEntry<T>>;

    template <class Key, class T>
    using WaiterMap = KeyedMap<Key, WaiterList<T>>;

    template <class T>
    using IdleWaiterList = std::vector<IdleWaiterEntry<T>>;

    template <class T>
    using IdleWaiterMap = KeyedMap<std::string, IdleWaiterList<T>>;

    struct WaiterTables {
        WaiterMap<std::int32_t, GroupFileBatchResult>                             groupFile;
        WaiterMap<std::int32_t, std::vector<CloverNT::Nt::GroupFileInfo>>         groupFileSearch;
        WaiterMap<std::int64_t, std::vector<CloverNT::Nt::GroupAnnouncementInfo>> bulletin;
        IdleWaiterMap<std::string>                                                download;
        IdleWaiterMap<UploadedRichMediaResult>                                    upload;
        WaiterMap<std::string, std::string>                                       emoji;
        WaiterMap<std::string, std::string>                                       ptt;
        WaiterList<CloverNT::Nt::QrCodeInfo>                                      qr;
        KeyedMap<std::string, std::vector<AddSendMsgWaiter>>                      addSendMsg;
        WaiterList<std::vector<CloverNT::Nt::GroupInfo>>                          groupList;
        WaiterMap<std::int64_t, CloverNT::Nt::GroupInfo>                          groupDetail;
        WaiterMap<std::int64_t, std::vector<CloverNT::Nt::GroupMemberInfo>>       groupShutUp;
        WaiterMap<std::string, std::vector<CloverNT::Nt::GroupMemberInfo>>        groupMemberSearch;
        WaiterList<std::vector<CloverNT::Nt::FriendRequestInfo>>                  buddyReq;
        WaiterMap<std::string, std::vector<CloverNT::Nt::FriendRequestInfo>>      doubtBuddyReq;
        WaiterList<CloverNT::Nt::UserStatusDetail>                                selfStatus;
        WaiterMap<std::string, CloverNT::Nt::UserStatusDetail>                    userStatus;
        WaiterMap<std::string, std::vector<CloverNT::Nt::SearchUserResult>>       strangerSearch;
        std::vector<GroupSearchWaiter>                                            groupSearch;
        std::unordered_map<std::uint32_t, LocalInfoSearchWaiter>                  localInfoSearch;
        WaiterList<std::string>                                                   collectionCreate;
        WaiterList<void>                                                          numSetting;
    };

    template <class PromiseT>
    struct PromiseValue;

    template <class T>
    struct PromiseValue<Async::Promise<T>> {
        using Type = T;
    };

    template <class Entry>
    using WaiterValueT = PromiseValue<decltype(Entry::promise)>::Type;

    template <class Entry>
    void CancelEntryTimers(DeadlineTimer& timer, const Entry& entry) noexcept {
        timer.cancel(entry.timerId);
    }

    void CancelEntryTimers(DeadlineTimer& timer, const LocalInfoSearchWaiter& entry) noexcept {
        timer.cancel(entry.hardTimerId);
        timer.cancel(entry.quietTimerId);
    }

    template <class Entry>
    [[nodiscard]] auto TakeVecWaiterById(std::vector<Entry>& vec, const std::uint64_t waitId) -> std::optional<Entry> {
        const auto it = std::ranges::find_if(vec, [waitId](const Entry& e) { return e.id == waitId; });
        if (it == vec.end()) {
            return std::nullopt;
        }
        auto out = std::move(*it);
        vec.erase(it);
        return out;
    }

    template <class Map, class Key>
    [[nodiscard]] auto TakeMapWaiterById(Map& map, const Key& key, const std::uint64_t waitId)
            -> std::optional<typename Map::mapped_type::value_type> {
        if (map.empty()) {
            return std::nullopt;
        }
        const auto it = map.find(key);
        if (it == map.end()) {
            return std::nullopt;
        }
        auto out = TakeVecWaiterById(it->second, waitId);
        if (it->second.empty()) {
            map.erase(it);
        }
        return out;
    }

    template <class Map, class Key>
    [[nodiscard]] auto TakeMapWaitersByKey(Map& map, const Key& key) -> Map::mapped_type {
        typename Map::mapped_type out;
        if (map.empty()) {
            return out;
        }
        if (const auto it = map.find(key); it != map.end()) {
            out = std::move(it->second);
            map.erase(it);
        }
        return out;
    }

    template <class Map>
    [[nodiscard]] auto TakeMapWaitersByKeys(Map& map, const std::span<const std::string> keys) -> Map::mapped_type {
        typename Map::mapped_type out;
        for (const auto& k: keys) {
            if (map.empty()) {
                break;
            }
            auto batch = TakeMapWaitersByKey(map, k);
            if (batch.empty()) {
                continue;
            }
            if (out.empty()) {
                out = std::move(batch);
            } else {
                out.insert(out.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
            }
        }
        return out;
    }

    template <class Fn>
    auto WithLock(std::mutex& mtx, Fn&& fn) {
        std::lock_guard lock(mtx);
        return std::forward<Fn>(fn)();
    }

    template <class TakeFn>
    [[nodiscard]] auto MakeWaiterCanceller(std::mutex& mtx, DeadlineTimer& timer, TakeFn&& take) -> WaitCanceller {
        return WaitCanceller{[&mtx, &timer, take = std::forward<TakeFn>(take)](Error err) {
            if (auto waiter = WithLock(mtx, take)) {
                CancelEntryTimers(timer, *waiter);
                waiter->promise.reject(std::move(err));
            }
        }};
    }

    template <class Entry, class InsertFn>
    [[nodiscard]] bool ScheduleAndInsertWaiter(std::mutex&           mtx,
                                               DeadlineTimer&        timer,
                                               const std::uint32_t   timeoutMs,
                                               Entry&                entry,
                                               std::function<void()> onTimeout,
                                               InsertFn&&            insert) {
        return WithLock(mtx, [&] {
            const auto tid = timer.schedule(timeoutMs, std::move(onTimeout));
            if (tid == 0) {
                return false;
            }
            entry.timerId = tid;
            insert(std::move(entry));
            return true;
        });
    }

    [[nodiscard]] auto MakeShutdownError() -> Error {
        return MakeError(ErrorCategory::System, CommonErrorCode::Cancelled, "QQNT correlator shutting down");
    }

    template <bool ResolveOnTimeout = false, class Vec>
    [[nodiscard]] auto RegisterVecWaiter(std::mutex&              mtx,
                                         DeadlineTimer&           timer,
                                         const std::uint64_t      waitId,
                                         Vec&                     vec,
                                         const std::uint32_t      timeoutMs,
                                         const char* const        timeoutMsg = nullptr,
                                         typename Vec::value_type entry      = {})
            -> WaitHandle<WaiterValueT<typename Vec::value_type>> {
        using Entry = Vec::value_type;
        using T     = WaiterValueT<Entry>;
        static_assert(!ResolveOnTimeout || std::is_void_v<T>);
        auto fut       = entry.promise.future();
        entry.id       = waitId;
        auto onTimeout = [&]() -> std::function<void()> {
            if constexpr (ResolveOnTimeout) {
                return [&mtx, &vec, waitId] {
                    if (auto expired = WithLock(mtx, [&] { return TakeVecWaiterById(vec, waitId); })) {
                        expired->promise.resolve();
                    }
                };
            } else {
                return [&mtx, &vec, waitId, timeoutMsg] {
                    if (auto expired = WithLock(mtx, [&] { return TakeVecWaiterById(vec, waitId); })) {
                        expired->promise.reject(
                                MakeError(ErrorCategory::General, CommonErrorCode::Timeout, timeoutMsg));
                    }
                };
            }
        }();
        if (!ScheduleAndInsertWaiter(mtx, timer, timeoutMs, entry, std::move(onTimeout), [&](Entry&& e) {
                vec.push_back(std::move(e));
            })) {
            entry.promise.reject(MakeShutdownError());
            return WaitHandle<T>{.future = std::move(fut), .cancel = {}};
        }
        auto cancel = MakeWaiterCanceller(mtx, timer, [&vec, waitId] { return TakeVecWaiterById(vec, waitId); });
        return WaitHandle<T>{.future = std::move(fut), .cancel = std::move(cancel)};
    }

    template <class Map>
    [[nodiscard]] auto RegisterMapWaiter(std::mutex&                           mtx,
                                         DeadlineTimer&                        timer,
                                         const std::uint64_t                   waitId,
                                         Map&                                  map,
                                         typename Map::key_type                key,
                                         const std::uint32_t                   timeoutMs,
                                         const char* const                     timeoutMsg,
                                         typename Map::mapped_type::value_type entry = {})
            -> WaitHandle<WaiterValueT<typename Map::mapped_type::value_type>> {
        using Entry = Map::mapped_type::value_type;
        using T     = WaiterValueT<Entry>;
        auto fut    = entry.promise.future();
        entry.id    = waitId;
        if (!ScheduleAndInsertWaiter(
                    mtx,
                    timer,
                    timeoutMs,
                    entry,
                    [&mtx, &map, key, waitId, timeoutMsg] {
                        if (auto expired = WithLock(mtx, [&] { return TakeMapWaiterById(map, key, waitId); })) {
                            expired->promise.reject(
                                    MakeError(ErrorCategory::General, CommonErrorCode::Timeout, timeoutMsg));
                        }
                    },
                    [&](Entry&& e) { map[key].push_back(std::move(e)); })) {
            entry.promise.reject(MakeShutdownError());
            return WaitHandle<T>{.future = std::move(fut), .cancel = {}};
        }
        auto cancel = MakeWaiterCanceller(
                mtx, timer, [&map, key = std::move(key), waitId] { return TakeMapWaiterById(map, key, waitId); });
        return WaitHandle<T>{.future = std::move(fut), .cancel = std::move(cancel)};
    }

    template <class Map>
    void CheckIdleExpiry(std::mutex&         mtx,
                         DeadlineTimer&      timer,
                         Map&                map,
                         const std::string&  key,
                         const std::uint64_t waitId,
                         const char* const   timeoutMsg) {
        using Entry = Map::mapped_type::value_type;
        std::optional<Entry> expired;
        bool                 shuttingDown{false};
        {
            std::lock_guard lock(mtx);
            if (const auto it = map.find(key); it != map.end()) {
                auto&      vec = it->second;
                const auto wit = std::ranges::find_if(vec, [waitId](const Entry& w) { return w.id == waitId; });
                if (wit != vec.end()) {
                    const auto rem =
                            std::chrono::ceil<std::chrono::milliseconds>(wit->deadline - DeadlineTimer::Clock::now())
                                    .count();
                    if (rem > 0) {
                        const auto nextMs = static_cast<std::uint32_t>(
                                std::min<std::int64_t>(rem, std::numeric_limits<std::uint32_t>::max()));
                        const auto newTid = timer.schedule(nextMs, [&mtx, &timer, &map, key, waitId, timeoutMsg] {
                            CheckIdleExpiry(mtx, timer, map, key, waitId, timeoutMsg);
                        });
                        if (newTid != 0) {
                            wit->timerId = newTid;
                            return;
                        }
                        shuttingDown = true;
                    }
                    expired.emplace(std::move(*wit));
                    vec.erase(wit);
                    if (vec.empty()) {
                        map.erase(it);
                    }
                }
            }
        }
        if (expired) {
            if (shuttingDown) {
                expired->promise.reject(MakeShutdownError());
            } else {
                expired->promise.reject(MakeError(ErrorCategory::General, CommonErrorCode::Timeout, timeoutMsg));
            }
        }
    }

    template <class Map>
    [[nodiscard]] auto RegisterIdleMapWaiter(std::mutex&         mtx,
                                             DeadlineTimer&      timer,
                                             const std::uint64_t waitId,
                                             Map&                map,
                                             std::string         key,
                                             const std::uint32_t idleMs,
                                             const char* const   timeoutMsg)
            -> WaitHandle<WaiterValueT<typename Map::mapped_type::value_type>> {
        using Entry                = Map::mapped_type::value_type;
        using T                    = WaiterValueT<Entry>;
        const auto effectiveIdleMs = idleMs > 0 ? idleMs : 1u;
        Entry      entry{
                .id       = waitId,
                .idleMs   = effectiveIdleMs,
                .deadline = DeadlineTimer::Clock::now() + std::chrono::milliseconds{effectiveIdleMs},
        };
        auto fut = entry.promise.future();
        if (!ScheduleAndInsertWaiter(
                    mtx,
                    timer,
                    effectiveIdleMs,
                    entry,
                    [&mtx, &timer, &map, key, waitId, timeoutMsg] {
                        CheckIdleExpiry(mtx, timer, map, key, waitId, timeoutMsg);
                    },
                    [&](Entry&& e) { map[key].push_back(std::move(e)); })) {
            entry.promise.reject(MakeShutdownError());
            return WaitHandle<T>{.future = std::move(fut), .cancel = {}};
        }
        auto cancel = MakeWaiterCanceller(
                mtx, timer, [&map, key = std::move(key), waitId] { return TakeMapWaiterById(map, key, waitId); });
        return WaitHandle<T>{.future = std::move(fut), .cancel = std::move(cancel)};
    }

    template <class Map>
    void RefreshWaiterDeadlines(std::mutex& mtx, Map& map, const std::span<const std::string> keys) {
        if (keys.empty()) {
            return;
        }
        std::lock_guard lock(mtx);
        if (map.empty()) {
            return;
        }
        const auto now = DeadlineTimer::Clock::now();
        for (const auto& k: keys) {
            if (const auto it = map.find(k); it != map.end()) {
                for (auto& w: it->second) {
                    w.deadline = now + std::chrono::milliseconds{w.idleMs};
                }
            }
        }
    }

    template <class Entry, class T>
    void SettleWaiters(DeadlineTimer& timer, std::vector<Entry>& waiters, Expected<T> outcome) {
        if (waiters.empty()) {
            return;
        }
        for (const auto& w: waiters) {
            CancelEntryTimers(timer, w);
        }
        for (std::size_t i = 0; i + 1 < waiters.size(); ++i) {
            waiters[i].promise.settle(outcome);
        }
        waiters.back().promise.settle(std::move(outcome));
    }

    template <class Entry, class T>
    void ResolveWaiters(DeadlineTimer& timer, std::vector<Entry>& waiters, const T& value) {
        for (auto& w: waiters) {
            CancelEntryTimers(timer, w);
            w.promise.resolve(value);
        }
    }

    template <class Table>
    void RejectWaiterTable(DeadlineTimer& timer, Table& table, const Error& err) {
        if constexpr (requires(typename Table::value_type& e) { e.promise.reject(err); }) {
            for (auto& entry: table) {
                CancelEntryTimers(timer, entry);
                entry.promise.reject(err);
            }
        } else if constexpr (requires(typename Table::mapped_type& e) { e.promise.reject(err); }) {
            for (auto& entry: table | std::views::values) {
                CancelEntryTimers(timer, entry);
                entry.promise.reject(err);
            }
        } else if constexpr (requires(typename Table::mapped_type::value_type& e) { e.promise.reject(err); }) {
            for (auto& list: table | std::views::values) {
                for (auto& entry: list) {
                    CancelEntryTimers(timer, entry);
                    entry.promise.reject(err);
                }
            }
        } else {
            static_assert(sizeof(Table) == 0, "Unsupported waiter table shape");
        }
    }

} // namespace

struct KernelCallbackCorrelator::Impl {
    mutable std::mutex                             mutex;
    std::atomic<std::uint64_t>                     nextWaitId{1};
    WaiterTables                                   waiters;
    std::unordered_map<std::int32_t, std::int32_t> cachedNumSettings;

    [[nodiscard]] auto nextId() noexcept -> std::uint64_t {
        return nextWaitId.fetch_add(1u, std::memory_order_relaxed);
    }
};

KernelCallbackCorrelator::KernelCallbackCorrelator() : mImpl(std::make_unique<Impl>()) {}

KernelCallbackCorrelator::~KernelCallbackCorrelator() noexcept {
    shutdown();
}

void KernelCallbackCorrelator::reset(const std::string_view reason) noexcept {
    try {
        WaiterTables pending;
        {
            std::lock_guard lock(mImpl->mutex);
            using std::swap;
            swap(pending, mImpl->waiters);
            mImpl->cachedNumSettings.clear();
        }
        const auto err = MakeError(ErrorCategory::System, CommonErrorCode::Cancelled, std::string{reason});
        std::apply([&](auto&... tables) { (RejectWaiterTable(mTimer, tables, err), ...); },
                   Reflect::TieAggregate(pending));
    } catch (...) {}
}

void KernelCallbackCorrelator::shutdown() noexcept {
    mTimer.shutdown();
    reset("QQNT correlator shutting down");
}

auto KernelCallbackCorrelator::awaitGroupFileList(const std::int32_t reqId, const std::uint32_t timeoutMs)
        -> WaitHandle<GroupFileBatchResult> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.groupFile,
                             reqId,
                             timeoutMs,
                             "Timed out waiting for onGroupFileInfoUpdate");
}

void KernelCallbackCorrelator::settleGroupFileUpdate(const std::int32_t reqId, Expected<GroupFileBatchResult> outcome) {
    WaiterList<GroupFileBatchResult> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.groupFile, reqId);
    }
    SettleWaiters(mTimer, waiters, std::move(outcome));
}

auto KernelCallbackCorrelator::awaitGroupFileSearch(const std::int32_t searchId, const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::GroupFileInfo>> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.groupFileSearch,
                             searchId,
                             timeoutMs,
                             "Timed out waiting for onSearchGroupFileInfoUpdate");
}

void KernelCallbackCorrelator::settleGroupFileSearch(const std::int32_t                                 searchId,
                                                     Expected<std::vector<CloverNT::Nt::GroupFileInfo>> outcome) {
    WaiterList<std::vector<CloverNT::Nt::GroupFileInfo>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.groupFileSearch, searchId);
        if (waiters.empty()) {
            waiters = TakeMapWaitersByKey(mImpl->waiters.groupFileSearch, -1);
        }
        if (waiters.empty() && searchId < 0 && mImpl->waiters.groupFileSearch.size() == 1) {
            const auto only = mImpl->waiters.groupFileSearch.begin();
            waiters         = std::move(only->second);
            mImpl->waiters.groupFileSearch.erase(only);
        }
    }
    SettleWaiters(mTimer, waiters, std::move(outcome));
}

auto KernelCallbackCorrelator::awaitGroupAnnouncements(const std::int64_t groupId, const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::GroupAnnouncementInfo>> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.bulletin,
                             groupId,
                             timeoutMs,
                             "Timed out waiting for onGetGroupBulletinListResult");
}

void KernelCallbackCorrelator::fulfillGroupAnnouncements(const std::int64_t groupId,
                                                         const std::vector<CloverNT::Nt::GroupAnnouncementInfo>& list) {
    WaiterList<std::vector<CloverNT::Nt::GroupAnnouncementInfo>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.bulletin, groupId);
    }
    ResolveWaiters(mTimer, waiters, list);
}

auto KernelCallbackCorrelator::awaitRichMediaDownload(std::string         msgId,
                                                      std::string         elementId,
                                                      const std::uint32_t timeoutMs) -> WaitHandle<std::string> {
    auto key = elementId.empty() ? std::move(msgId) : std::format("{}:{}", msgId, elementId);
    return RegisterIdleMapWaiter(mImpl->mutex,
                                 mTimer,
                                 mImpl->nextId(),
                                 mImpl->waiters.download,
                                 std::move(key),
                                 timeoutMs,
                                 "Timed out waiting for onRichMediaDownloadComplete");
}

void KernelCallbackCorrelator::touchRichMediaDownload(const std::span<const std::string> keys) {
    RefreshWaiterDeadlines(mImpl->mutex, mImpl->waiters.download, keys);
}

void KernelCallbackCorrelator::settleRichMediaDownload(const std::span<const std::string> keys,
                                                       Expected<std::string>              outcome) {
    IdleWaiterList<std::string> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKeys(mImpl->waiters.download, keys);
    }
    SettleWaiters(mTimer, waiters, std::move(outcome));
}

namespace {

    [[nodiscard]] auto NormalizePathKey(const std::string_view raw) -> std::string {
        std::string out{raw};
        std::ranges::replace(out, '\\', '/');
        return out;
    }

    [[nodiscard]] auto NormalizePathKeysIfNeeded(const std::span<const std::string> keys,
                                                 std::vector<std::string>& scratch) -> std::span<const std::string> {
        const auto backslashCount = std::ranges::count_if(keys, [](const std::string& k) { return k.contains('\\'); });
        if (backslashCount == 0) {
            return keys;
        }
        scratch.clear();
        scratch.reserve(keys.size() + static_cast<std::size_t>(backslashCount));
        scratch.insert(scratch.end(), keys.begin(), keys.end());
        for (const auto& k: keys) {
            if (k.contains('\\')) {
                scratch.push_back(NormalizePathKey(k));
            }
        }
        return scratch;
    }

} // namespace

auto KernelCallbackCorrelator::awaitRichMediaUpload(const std::string& transferKey, const std::uint32_t timeoutMs)
        -> WaitHandle<UploadedRichMediaResult> {
    return RegisterIdleMapWaiter(mImpl->mutex,
                                 mTimer,
                                 mImpl->nextId(),
                                 mImpl->waiters.upload,
                                 NormalizePathKey(transferKey),
                                 timeoutMs,
                                 "Timed out waiting for onRichMediaUploadComplete");
}

void KernelCallbackCorrelator::touchRichMediaUpload(const std::span<const std::string> keys) {
    std::vector<std::string> scratch;
    RefreshWaiterDeadlines(mImpl->mutex, mImpl->waiters.upload, NormalizePathKeysIfNeeded(keys, scratch));
}

auto KernelCallbackCorrelator::activeRichMediaWaiters() const -> std::pair<bool, bool> {
    std::lock_guard lock(mImpl->mutex);
    return {!mImpl->waiters.download.empty(), !mImpl->waiters.upload.empty()};
}

void KernelCallbackCorrelator::settleRichMediaUpload(const std::span<const std::string> keys,
                                                     Expected<UploadedRichMediaResult>  outcome) {
    std::vector<std::string>                scratch;
    const auto                              effectiveKeys = NormalizePathKeysIfNeeded(keys, scratch);
    IdleWaiterList<UploadedRichMediaResult> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKeys(mImpl->waiters.upload, effectiveKeys);
    }
    SettleWaiters(mTimer, waiters, std::move(outcome));
}

auto KernelCallbackCorrelator::awaitEmojiDownload(std::string emojiKey, const std::uint32_t timeoutMs)
        -> WaitHandle<std::string> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.emoji,
                             std::move(emojiKey),
                             timeoutMs,
                             "Timed out waiting for onEmojiDownloadComplete");
}

void KernelCallbackCorrelator::settleEmojiDownload(const std::span<const std::string> keys,
                                                   Expected<std::string>              outcome) {
    WaiterList<std::string> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKeys(mImpl->waiters.emoji, keys);
    }
    SettleWaiters(mTimer, waiters, std::move(outcome));
}

auto KernelCallbackCorrelator::awaitPttTextTranslation(std::string msgId, const std::uint32_t timeoutMs)
        -> WaitHandle<std::string> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.ptt,
                             std::move(msgId),
                             timeoutMs,
                             "Timed out waiting for PTT translation");
}

void KernelCallbackCorrelator::settlePttTextTranslation(const std::string_view msgId, Expected<std::string> outcome) {
    WaiterList<std::string> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.ptt, msgId);
    }
    SettleWaiters(mTimer, waiters, std::move(outcome));
}

auto KernelCallbackCorrelator::awaitQrCode(const std::uint32_t timeoutMs) -> WaitHandle<CloverNT::Nt::QrCodeInfo> {
    return RegisterVecWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.qr,
                             timeoutMs,
                             "Timed out waiting for QR code picture");
}

void KernelCallbackCorrelator::settleQrCode(Expected<CloverNT::Nt::QrCodeInfo> outcome) {
    WaiterList<CloverNT::Nt::QrCodeInfo> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters.swap(mImpl->waiters.qr);
    }
    SettleWaiters(mTimer, waiters, std::move(outcome));
}

auto KernelCallbackCorrelator::awaitAddedSendMsgIf(const std::int32_t                                      chatType,
                                                   std::string                                             peerUid,
                                                   std::function<bool(const CloverNT::Nt::MessageRecord&)> predicate,
                                                   const std::uint32_t                                     timeoutMs)
        -> WaitHandle<CloverNT::Nt::MessageRecord> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.addSendMsg,
                             std::format("{}:{}", chatType, peerUid),
                             timeoutMs,
                             "Timed out waiting for onAddSendMsg",
                             AddSendMsgWaiter{.predicate = std::move(predicate)});
}

void KernelCallbackCorrelator::fulfillAddedSendMsg(const CloverNT::Nt::MessageRecord& rec) {
    std::optional<AddSendMsgWaiter> matched;
    {
        std::lock_guard lock(mImpl->mutex);
        if (mImpl->waiters.addSendMsg.empty()) {
            return;
        }
        if (const auto it = mImpl->waiters.addSendMsg.find(std::format("{}:{}", rec.chatType, rec.peerUid));
            it != mImpl->waiters.addSendMsg.end()) {
            auto&      vec   = it->second;
            const auto match = std::ranges::find_if(
                    vec, [&](const AddSendMsgWaiter& w) { return !w.predicate || w.predicate(rec); });
            if (match != vec.end()) {
                matched.emplace(std::move(*match));
                vec.erase(match);
                if (vec.empty()) {
                    mImpl->waiters.addSendMsg.erase(it);
                }
            }
        }
    }
    if (matched) {
        CancelEntryTimers(mTimer, *matched);
        matched->promise.resolve(rec);
    }
}

auto KernelCallbackCorrelator::awaitGroupListUpdate(const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::GroupInfo>> {
    return RegisterVecWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.groupList,
                             timeoutMs,
                             "Timed out waiting for onGroupListUpdate");
}

void KernelCallbackCorrelator::fulfillGroupListUpdate(const std::vector<CloverNT::Nt::GroupInfo>& list) {
    WaiterList<std::vector<CloverNT::Nt::GroupInfo>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters.swap(mImpl->waiters.groupList);
    }
    ResolveWaiters(mTimer, waiters, list);
}

auto KernelCallbackCorrelator::awaitGroupDetailChange(const std::int64_t groupId, const std::uint32_t timeoutMs)
        -> WaitHandle<CloverNT::Nt::GroupInfo> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.groupDetail,
                             groupId,
                             timeoutMs,
                             "Timed out waiting for onGroupDetailInfoChange");
}

void KernelCallbackCorrelator::fulfillGroupDetailChange(const CloverNT::Nt::GroupInfo& info) {
    WaiterList<CloverNT::Nt::GroupInfo> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.groupDetail, info.groupId);
    }
    ResolveWaiters(mTimer, waiters, info);
}

auto KernelCallbackCorrelator::awaitGroupShutUpList(const std::int64_t groupId, const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::GroupMemberInfo>> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.groupShutUp,
                             groupId,
                             timeoutMs,
                             "Timed out waiting for onShutUpMemberListChanged");
}

void KernelCallbackCorrelator::fulfillGroupShutUpList(const std::int64_t                                groupId,
                                                      const std::vector<CloverNT::Nt::GroupMemberInfo>& members) {
    WaiterList<std::vector<CloverNT::Nt::GroupMemberInfo>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.groupShutUp, groupId);
    }
    ResolveWaiters(mTimer, waiters, members);
}

auto KernelCallbackCorrelator::awaitGroupMemberSearch(std::string sceneId, const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::GroupMemberInfo>> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.groupMemberSearch,
                             std::move(sceneId),
                             timeoutMs,
                             "Timed out waiting for onSearchMemberChange");
}

void KernelCallbackCorrelator::fulfillGroupMemberSearch(const std::string_view                            sceneId,
                                                        const std::vector<CloverNT::Nt::GroupMemberInfo>& members) {
    WaiterList<std::vector<CloverNT::Nt::GroupMemberInfo>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.groupMemberSearch, sceneId);
    }
    ResolveWaiters(mTimer, waiters, members);
}

auto KernelCallbackCorrelator::awaitBuddyReqChange(const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::FriendRequestInfo>> {
    return RegisterVecWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.buddyReq,
                             timeoutMs,
                             "Timed out waiting for onBuddyReqChange");
}

void KernelCallbackCorrelator::fulfillBuddyReqChange(const std::vector<CloverNT::Nt::FriendRequestInfo>& list) {
    WaiterList<std::vector<CloverNT::Nt::FriendRequestInfo>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters.swap(mImpl->waiters.buddyReq);
    }
    ResolveWaiters(mTimer, waiters, list);
}

auto KernelCallbackCorrelator::awaitDoubtBuddyReqChange(std::string reqId, const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::FriendRequestInfo>> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.doubtBuddyReq,
                             std::move(reqId),
                             timeoutMs,
                             "Timed out waiting for onDoubtBuddyReqChange");
}

bool KernelCallbackCorrelator::hasDoubtBuddyReqWaiter(const std::string_view reqId) const {
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->waiters.doubtBuddyReq.contains(reqId)) {
        return true;
    }
    return reqId.empty() && mImpl->waiters.doubtBuddyReq.size() == 1;
}

void KernelCallbackCorrelator::fulfillDoubtBuddyReqChange(const std::string_view                              reqId,
                                                          const std::vector<CloverNT::Nt::FriendRequestInfo>& list) {
    WaiterList<std::vector<CloverNT::Nt::FriendRequestInfo>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.doubtBuddyReq, reqId);
        if (waiters.empty() && reqId.empty() && mImpl->waiters.doubtBuddyReq.size() == 1) {
            const auto only = mImpl->waiters.doubtBuddyReq.begin();
            waiters         = std::move(only->second);
            mImpl->waiters.doubtBuddyReq.erase(only);
        }
    }
    ResolveWaiters(mTimer, waiters, list);
}

auto KernelCallbackCorrelator::awaitSelfStatus(const std::uint32_t timeoutMs)
        -> WaitHandle<CloverNT::Nt::UserStatusDetail> {
    return RegisterVecWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.selfStatus,
                             timeoutMs,
                             "Timed out waiting for onSelfStatusChanged");
}

void KernelCallbackCorrelator::fulfillSelfStatus(const CloverNT::Nt::UserStatusDetail& detail) {
    WaiterList<CloverNT::Nt::UserStatusDetail> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters.swap(mImpl->waiters.selfStatus);
    }
    ResolveWaiters(mTimer, waiters, detail);
}

auto KernelCallbackCorrelator::awaitUserStatus(std::string uid, const std::uint32_t timeoutMs)
        -> WaitHandle<CloverNT::Nt::UserStatusDetail> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.userStatus,
                             std::move(uid),
                             timeoutMs,
                             "Timed out waiting for onStatusUpdate");
}

void KernelCallbackCorrelator::fulfillUserStatus(const std::string_view                uid,
                                                 const CloverNT::Nt::UserStatusDetail& detail) {
    const auto key = !uid.empty() ? uid : std::string_view{detail.uid};
    if (key.empty()) {
        return;
    }
    WaiterList<CloverNT::Nt::UserStatusDetail> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.userStatus, key);
    }
    ResolveWaiters(mTimer, waiters, detail);
}

auto KernelCallbackCorrelator::awaitStrangerSearch(std::string contextId, const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::SearchUserResult>> {
    return RegisterMapWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.strangerSearch,
                             std::move(contextId),
                             timeoutMs,
                             "Timed out waiting for onSearchResult");
}

void KernelCallbackCorrelator::fulfillStrangerSearch(const std::string_view                             contextId,
                                                     const std::vector<CloverNT::Nt::SearchUserResult>& results) {
    WaiterList<std::vector<CloverNT::Nt::SearchUserResult>> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        waiters = TakeMapWaitersByKey(mImpl->waiters.strangerSearch, contextId);
        if (waiters.empty() && mImpl->waiters.strangerSearch.size() == 1) {
            const auto only = mImpl->waiters.strangerSearch.begin();
            waiters         = std::move(only->second);
            mImpl->waiters.strangerSearch.erase(only);
        }
    }
    ResolveWaiters(mTimer, waiters, results);
}

auto KernelCallbackCorrelator::awaitGroupSearch(std::string keyword, const std::uint32_t timeoutMs)
        -> WaitHandle<std::vector<CloverNT::Nt::SearchGroupResult>> {
    return RegisterVecWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.groupSearch,
                             timeoutMs,
                             "Timed out waiting for onSearchGroupResult",
                             GroupSearchWaiter{.keyword = std::move(keyword)});
}

void KernelCallbackCorrelator::settleGroupSearch(const std::string_view                                 keyword,
                                                 Expected<std::vector<CloverNT::Nt::SearchGroupResult>> outcome) {
    std::optional<GroupSearchWaiter> matched;
    {
        std::lock_guard lock(mImpl->mutex);
        if (auto& vec = mImpl->waiters.groupSearch; !vec.empty()) {
            auto match = vec.end();
            if (!keyword.empty()) {
                match = std::ranges::find_if(vec,
                                             [keyword](const GroupSearchWaiter& w) { return w.keyword == keyword; });
            }
            if (match == vec.end()) {
                match = vec.begin();
            }
            matched.emplace(std::move(*match));
            vec.erase(match);
        }
    }
    if (matched) {
        CancelEntryTimers(mTimer, *matched);
        matched->promise.settle(std::move(outcome));
    }
}

namespace {

    void FlushLocalInfoSearch(std::mutex&                                               mtx,
                              DeadlineTimer&                                            timer,
                              std::unordered_map<std::uint32_t, LocalInfoSearchWaiter>& map,
                              const std::uint32_t                                       searchId,
                              const std::uint64_t                                       waitId,
                              const std::optional<std::uint64_t>                        expectedQuietGen) {
        std::optional<LocalInfoSearchWaiter> waiter;
        {
            std::lock_guard lock(mtx);
            if (const auto it = map.find(searchId); it != map.end() && it->second.id == waitId &&
                                                    (!expectedQuietGen || it->second.quietGen == *expectedQuietGen)) {
                waiter.emplace(std::move(it->second));
                map.erase(it);
            }
        }
        if (!waiter) {
            return;
        }
        CancelEntryTimers(timer, *waiter);
        if (waiter->receivedAny) {
            const nlohmann::json out = {
                    {"id", waiter->searchId},
                    {"results", std::move(waiter->results)},
            };
            waiter->promise.resolve(out.dump());
        } else if (!expectedQuietGen) {
            waiter->promise.reject(MakeError(
                    ErrorCategory::General, CommonErrorCode::Timeout, "Timed out waiting for onSearchLocalInfoResult"));
        }
    }

} // namespace

auto KernelCallbackCorrelator::awaitLocalInfoSearch(const std::uint32_t searchId,
                                                    const std::int32_t  searchType,
                                                    const std::uint32_t timeoutMs) -> WaitHandle<std::string> {
    const auto waitId = mImpl->nextId();

    std::optional<std::int32_t> expectedSingle;
    if (searchType == 5) {        // kSearchLocalBusinessTypeDesktopBuddy
        expectedSingle = 1;       // kSearchLocalInfoTypeBuddy
    } else if (searchType == 6) { // kSearchLocalBusinessTypeDesktopGroup
        expectedSingle = 2;       // kSearchLocalInfoTypeGroup
    }

    LocalInfoSearchWaiter next{
            .id                 = waitId,
            .searchId           = searchId,
            .searchType         = searchType,
            .expectedSingleType = expectedSingle,
            .quietGen           = 0,
            .results            = nlohmann::json::object(),
            .receivedAny        = false,
    };
    auto fut = next.promise.future();

    std::optional<LocalInfoSearchWaiter> displaced;
    bool                                 shuttingDown{false};
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      hardTid = mTimer.schedule(timeoutMs, [this, searchId, waitId] {
            FlushLocalInfoSearch(mImpl->mutex, mTimer, mImpl->waiters.localInfoSearch, searchId, waitId, std::nullopt);
        });
        if (hardTid == 0) {
            shuttingDown = true;
        } else {
            next.hardTimerId = hardTid;
            if (const auto it = mImpl->waiters.localInfoSearch.find(searchId);
                it != mImpl->waiters.localInfoSearch.end()) {
                displaced.emplace(std::move(it->second));
                it->second = std::move(next);
            } else {
                mImpl->waiters.localInfoSearch.emplace(searchId, std::move(next));
            }
        }
    }
    if (displaced) {
        CancelEntryTimers(mTimer, *displaced);
        displaced->promise.reject(MakeError(
                ErrorCategory::General, CommonErrorCode::Cancelled, "searchLocalInfo waiter superseded by same id"));
    }
    if (shuttingDown) {
        next.promise.reject(MakeShutdownError());
        return WaitHandle{.future = std::move(fut), .cancel = {}};
    }

    auto cancel =
            MakeWaiterCanceller(mImpl->mutex, mTimer, [this, searchId, waitId] -> std::optional<LocalInfoSearchWaiter> {
                if (const auto it = mImpl->waiters.localInfoSearch.find(searchId);
                    it != mImpl->waiters.localInfoSearch.end() && it->second.id == waitId) {
                    auto out = std::move(it->second);
                    mImpl->waiters.localInfoSearch.erase(it);
                    return out;
                }
                return std::nullopt;
            });
    return WaitHandle{.future = std::move(fut), .cancel = std::move(cancel)};
}

bool KernelCallbackCorrelator::hasLocalInfoSearchWaiters() const {
    std::lock_guard lock(mImpl->mutex);
    return !mImpl->waiters.localInfoSearch.empty();
}

bool KernelCallbackCorrelator::hasLocalInfoSearchWaiter(const std::uint32_t searchId) const {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->waiters.localInfoSearch.contains(searchId);
}

void KernelCallbackCorrelator::appendLocalInfoSearch(const std::uint32_t searchId,
                                                     const std::int32_t  resultType,
                                                     nlohmann::json      payload) {
    std::optional<LocalInfoSearchWaiter> immediateDone;
    std::uint64_t                        oldQuietTimerId = 0;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->waiters.localInfoSearch.find(searchId);
        if (it == mImpl->waiters.localInfoSearch.end()) {
            return;
        }
        auto& entry                               = it->second;
        entry.results[std::to_string(resultType)] = std::move(payload);
        entry.receivedAny                         = true;
        if (entry.expectedSingleType && *entry.expectedSingleType == resultType) {
            immediateDone.emplace(std::move(entry));
            mImpl->waiters.localInfoSearch.erase(it);
        } else {
            oldQuietTimerId    = entry.quietTimerId;
            const auto waitId  = entry.id;
            const auto gen     = ++entry.quietGen;
            entry.quietTimerId = mTimer.schedule(250u, [this, searchId, waitId, gen] {
                FlushLocalInfoSearch(mImpl->mutex, mTimer, mImpl->waiters.localInfoSearch, searchId, waitId, gen);
            });
        }
    }
    if (oldQuietTimerId != 0) {
        mTimer.cancel(oldQuietTimerId);
    }
    if (immediateDone) {
        CancelEntryTimers(mTimer, *immediateDone);
        const nlohmann::json out = {
                {"id", immediateDone->searchId},
                {"results", std::move(immediateDone->results)},
        };
        immediateDone->promise.resolve(out.dump());
    }
}

auto KernelCallbackCorrelator::awaitCollectionCreated(const std::uint32_t timeoutMs) -> WaitHandle<std::string> {
    return RegisterVecWaiter(mImpl->mutex,
                             mTimer,
                             mImpl->nextId(),
                             mImpl->waiters.collectionCreate,
                             timeoutMs,
                             "Timed out waiting for onCreateNewCollectionItemSuccess");
}

void KernelCallbackCorrelator::settleCollectionCreated(Expected<std::string> outcome) {
    std::optional<WaiterEntry<std::string>> waiter;
    {
        std::lock_guard lock(mImpl->mutex);
        if (auto& vec = mImpl->waiters.collectionCreate; !vec.empty()) {
            waiter.emplace(std::move(vec.front()));
            vec.erase(vec.begin());
        }
    }
    if (waiter) {
        CancelEntryTimers(mTimer, *waiter);
        waiter->promise.settle(std::move(outcome));
    }
}

auto KernelCallbackCorrelator::awaitNumSettings(const std::uint32_t timeoutMs) -> WaitHandle<void> {
    return RegisterVecWaiter<true>(mImpl->mutex, mTimer, mImpl->nextId(), mImpl->waiters.numSetting, timeoutMs);
}

void KernelCallbackCorrelator::updateCachedNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
    std::lock_guard lock(mImpl->mutex);
    for (const auto& [k, v]: patch) {
        mImpl->cachedNumSettings[k] = v;
    }
}

auto KernelCallbackCorrelator::getCachedNumSettings() const -> std::unordered_map<std::int32_t, std::int32_t> {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->cachedNumSettings;
}

void KernelCallbackCorrelator::fulfillNumSettings(const std::unordered_map<std::int32_t, std::int32_t>& patch) {
    WaiterList<void> waiters;
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [k, v]: patch) {
            mImpl->cachedNumSettings[k] = v;
        }
        waiters.swap(mImpl->waiters.numSetting);
    }
    for (auto& w: waiters) {
        CancelEntryTimers(mTimer, w);
        w.promise.resolve();
    }
}

} // namespace CloverNT::Core::Nt
