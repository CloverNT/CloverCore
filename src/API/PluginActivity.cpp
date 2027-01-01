#include <CloverNT/API/Bridge/BridgeOwnership.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Class.hpp>
#include <CloverNT/API/Reflect/ClassDescriptor.hpp>
#include <CloverNT/API/Utils/System.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT {

namespace {

    struct OwnerPluginStackSlot {
        std::string name;
        bool        active{false};
    };

    thread_local OwnerPluginStackSlot                            tScopedOwnerPlugin{};
    thread_local std::map<std::string, std::size_t, std::less<>> tActiveDispatchPlugins;

    class PluginActivityRegistry final {
    public:
        static auto instance() -> PluginActivityRegistry& {
            static PluginActivityRegistry reg;
            return reg;
        }

        auto acquireActivity(const std::string_view pluginName) -> std::shared_ptr<Plugin::PluginActivity> {
            const std::string key = pluginName.empty() ? "CloverCore" : std::string(pluginName);
            std::lock_guard   lock(mMutex);
            auto& [activity, cells] = mEntries[key];
            if (!activity) {
                activity = std::make_shared<Plugin::PluginActivity>(key);
            }
            return activity;
        }

        void registerCell(const std::string_view pluginName, std::weak_ptr<Bridge::RevocableObjectCell> cell) {
            const std::string key = pluginName.empty() ? "CloverCore" : std::string(pluginName);
            std::lock_guard   lock(mMutex);
            auto& [activity, cells] = mEntries[key];
            if (!activity) {
                activity = std::make_shared<Plugin::PluginActivity>(key);
            }
            if (cells.size() >= 64) {
                std::erase_if(cells, [](const auto& w) { return w.expired(); });
            }
            cells.push_back(std::move(cell));
        }

        [[nodiscard]] static bool matchesTargetKey(const std::string_view entryKey,
                                                   const std::string_view targetKey) noexcept {
            if (targetKey.empty()) {
                return false;
            }
            if (entryKey == targetKey) {
                return true;
            }
            if (!targetKey.contains(Plugin::Detail::kSubUnitSeparator)) {
                return Plugin::Detail::LogicalNameOf(entryKey) == targetKey;
            }
            return false;
        }

        void beginClose(const std::string_view pluginName) {
            std::vector<std::shared_ptr<Plugin::PluginActivity>> activities;
            {
                std::lock_guard lock(mMutex);
                for (const auto& [key, entry]: mEntries) {
                    if (matchesTargetKey(key, pluginName) && entry.activity) {
                        activities.push_back(entry.activity);
                    }
                }
            }
            for (const auto& activity: activities) {
                activity->beginClose();
            }
        }

        [[nodiscard]] bool waitIdleAndRevoke(const std::string_view pluginName, const std::uint32_t timeoutMs) {
            std::vector<std::shared_ptr<Plugin::PluginActivity>>    activities;
            std::vector<std::weak_ptr<Bridge::RevocableObjectCell>> cells;
            {
                std::lock_guard lock(mMutex);
                for (const auto& [key, entry]: mEntries) {
                    if (matchesTargetKey(key, pluginName) && entry.activity) {
                        activities.push_back(entry.activity);
                    }
                }
            }
            for (const auto& activity: activities) {
                activity->beginClose();
            }
            if (!Utils::System::Detail::IsProcessShuttingDown()) {
                for (const auto& activity: activities) {
                    if (!activity->waitIdleFor(timeoutMs)) {
                        return false;
                    }
                }
            }
            {
                std::lock_guard lock(mMutex);
                for (auto& [key, entry]: mEntries) {
                    if (matchesTargetKey(key, pluginName)) {
                        for (auto& c: entry.cells) {
                            cells.push_back(std::move(c));
                        }
                        entry.cells.clear();
                    }
                }
            }
            for (const auto& weakCell: cells) {
                if (const auto cell = weakCell.lock()) {
                    cell->revoke();
                }
            }
            Buffer::Detail::RevokePluginBufferBlocks(pluginName);
            for (const auto& activity: activities) {
                activity->reopen();
            }
            return true;
        }

        [[nodiscard]] bool closeAndDrainAll(const std::uint32_t timeoutMs, std::string& stuckOut) {
            std::vector<std::pair<std::string, std::shared_ptr<Plugin::PluginActivity>>> activities;
            std::vector<std::weak_ptr<Bridge::RevocableObjectCell>>                      allCells;
            {
                std::lock_guard lock(mMutex);
                for (auto& [name, entry]: mEntries) {
                    if (entry.activity) {
                        entry.activity->beginClose();
                        activities.emplace_back(name, entry.activity);
                    }
                }
            }
            bool allIdle = true;
            if (!Utils::System::Detail::IsProcessShuttingDown()) {
                for (const auto& [name, act]: activities) {
                    if (!act->waitIdleFor(timeoutMs)) {
                        allIdle = false;
                        if (!stuckOut.empty()) {
                            stuckOut += ", ";
                        }
                        stuckOut += name;
                    }
                }
            }
            if (allIdle) {
                {
                    std::lock_guard lock(mMutex);
                    for (auto& [activity, cells]: mEntries | std::views::values) {
                        for (auto& c: cells) {
                            allCells.push_back(std::move(c));
                        }
                        cells.clear();
                    }
                }
                for (const auto& weakCell: allCells) {
                    if (const auto cell = weakCell.lock()) {
                        cell->revoke();
                    }
                }
                Buffer::Detail::RevokeAllPluginBufferBlocks();
                for (const auto& act: activities | std::views::values) {
                    act->reopen();
                }
            }
            return allIdle;
        }

    private:
        struct Entry {
            std::shared_ptr<Plugin::PluginActivity>                 activity;
            std::vector<std::weak_ptr<Bridge::RevocableObjectCell>> cells;
        };

        std::mutex                                mMutex;
        std::map<std::string, Entry, std::less<>> mEntries;
    };

} // namespace

namespace Plugin {

    void PluginActivity::leave() noexcept {
        if (const auto prev = mInFlight.fetch_sub(1, std::memory_order_seq_cst);
            prev == 1 && mWaiters.load(std::memory_order_seq_cst) > 0) {
            std::lock_guard lock(mWaitMutex);
            mWaitCv.notify_all();
        }
    }

    bool PluginActivity::waitIdleFor(const std::uint32_t timeoutMs) {
        if (mInFlight.load(std::memory_order_acquire) == 0) {
            return true;
        }
        mWaiters.fetch_add(1, std::memory_order_seq_cst);
        bool idle;
        {
            std::unique_lock lock(mWaitMutex);
            idle = mWaitCv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
                return mInFlight.load(std::memory_order_acquire) == 0;
            });
        }
        mWaiters.fetch_sub(1, std::memory_order_seq_cst);
        return idle;
    }

    void PluginActivity::waitIdle() {
        if (mInFlight.load(std::memory_order_acquire) == 0) {
            return;
        }
        mWaiters.fetch_add(1, std::memory_order_seq_cst);
        {
            std::unique_lock lock(mWaitMutex);
            mWaitCv.wait(lock, [&] { return mInFlight.load(std::memory_order_acquire) == 0; });
        }
        mWaiters.fetch_sub(1, std::memory_order_seq_cst);
    }

    auto CurrentOwnerPluginName() -> std::string {
        if (tScopedOwnerPlugin.active && !tScopedOwnerPlugin.name.empty()) {
            return tScopedOwnerPlugin.name;
        }
        if (const auto current = PluginManager::currentPlugin(); current && !current->name().empty()) {
            return current->ownerKey();
        }
        return "CloverCore";
    }

    auto ActiveScopedOwnerPluginName() -> std::optional<std::string> {
        if (tScopedOwnerPlugin.active && !tScopedOwnerPlugin.name.empty()) {
            return tScopedOwnerPlugin.name;
        }
        return std::nullopt;
    }

    auto AcquirePluginActivity(const std::string_view pluginName) -> std::shared_ptr<PluginActivity> {
        return PluginActivityRegistry::instance().acquireActivity(pluginName);
    }

    ScopedOwnerPlugin::ScopedOwnerPlugin(const std::string_view pluginName)
        : mPrevious(std::move(tScopedOwnerPlugin.name)), mHadPrevious(tScopedOwnerPlugin.active) {
        tScopedOwnerPlugin.name   = std::string(pluginName);
        tScopedOwnerPlugin.active = true;
    }

    ScopedOwnerPlugin::~ScopedOwnerPlugin() {
        tScopedOwnerPlugin.name   = std::move(mPrevious);
        tScopedOwnerPlugin.active = mHadPrevious;
    }

    namespace Detail {

        ScopedDispatchPlugin::ScopedDispatchPlugin(std::string pluginName) : mPluginName(std::move(pluginName)) {
            if (!mPluginName.empty()) {
                ++tActiveDispatchPlugins[mPluginName];
            }
        }

        ScopedDispatchPlugin::~ScopedDispatchPlugin() {
            if (mPluginName.empty()) {
                return;
            }
            if (const auto it = tActiveDispatchPlugins.find(mPluginName);
                (it != tActiveDispatchPlugins.end()) && (--it->second == 0)) {
                tActiveDispatchPlugins.erase(it);
            }
        }

        bool IsPluginActivelyDispatchingOnThisThread(const std::string_view pluginName) noexcept {
            if (pluginName.empty()) {
                return false;
            }
            for (const auto& [key, count]: tActiveDispatchPlugins) {
                if (count > 0 && PluginActivityRegistry::matchesTargetKey(key, pluginName)) {
                    return true;
                }
            }
            return false;
        }

        bool HasAnyActiveDispatchOnThisThread() noexcept {
            return !tActiveDispatchPlugins.empty();
        }

        void BeginClosePluginActivity(const std::string_view pluginName) {
            PluginActivityRegistry::instance().beginClose(pluginName);
        }

        bool WaitPluginActivityIdleAndRevoke(const std::string_view pluginName, const std::uint32_t timeoutMs) {
            return PluginActivityRegistry::instance().waitIdleAndRevoke(pluginName, timeoutMs);
        }

        bool CloseAndDrainAllPluginActivities(const std::uint32_t timeoutMs, std::string& stuckOut) {
            return PluginActivityRegistry::instance().closeAndDrainAll(timeoutMs, stuckOut);
        }

    } // namespace Detail

} // namespace Plugin

namespace Bridge {

    auto RevocableObjectCell::create(std::shared_ptr<void>                   instance,
                                     void*                                   rawPtr,
                                     const Reflect::ClassDescriptor*         descriptor,
                                     const bool                              isConst,
                                     std::string                             ownerPlugin,
                                     std::shared_ptr<Plugin::PluginActivity> activity,
                                     std::string typeName) -> std::shared_ptr<RevocableObjectCell> {
        return std::make_shared<RevocableObjectCell>(std::move(instance),
                                                     rawPtr,
                                                     descriptor,
                                                     isConst,
                                                     std::move(ownerPlugin),
                                                     std::move(activity),
                                                     std::move(typeName));
    }

    RevocableObjectCell::RevocableObjectCell(std::shared_ptr<void>                   instance,
                                             void*                                   rawPtr,
                                             const Reflect::ClassDescriptor*         descriptor,
                                             const bool                              isConst,
                                             std::string                             ownerPlugin,
                                             std::shared_ptr<Plugin::PluginActivity> activity,
                                             std::string                             typeName)
        : mDescriptor(descriptor),
          mTypeName(!typeName.empty()       ? std::move(typeName)
                    : descriptor != nullptr ? std::string(descriptor->name)
                                            : std::string("Object")),
          mIdentityKey(rawPtr),
          mIsConst(isConst),
          mOwnerPlugin(std::move(ownerPlugin)),
          mActivity(std::move(activity)),
          mInstance(std::move(instance)),
          mRawPtr(rawPtr) {}

    auto RevocableObjectCell::pin() const -> Expected<PinnedAccess> {
        Plugin::PluginActivity::Guard guard;
        if (mActivity) {
            guard = mActivity->tryEnter();
            if (!guard) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object '" + mTypeName + "' from plugin '" + mOwnerPlugin +
                                                         "' is no longer available");
            }
        }
        std::shared_lock lock(mMutex);
        if (mRevoked.load(std::memory_order_acquire) || !mInstance || mRawPtr == nullptr) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                             "object '" + mTypeName + "' from plugin '" + mOwnerPlugin +
                                                     "' is no longer available");
        }
        return PinnedAccess{
                .guard    = std::move(guard),
                .instance = mInstance,
                .rawPtr   = mRawPtr,
        };
    }

    auto RevocableObjectCell::shareRaw() const -> std::pair<std::shared_ptr<void>, void*> {
        if (!alive()) {
            return {nullptr, nullptr};
        }
        std::shared_lock lock(mMutex);
        if (mRevoked.load(std::memory_order_acquire) || !mInstance || mRawPtr == nullptr) {
            return {nullptr, nullptr};
        }
        return {mInstance, mRawPtr};
    }

    void RevocableObjectCell::revoke() noexcept {
        if (mRevoked.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        mDescriptor.store(nullptr, std::memory_order_release);
        std::shared_ptr<void> doomed;
        {
            std::unique_lock lock(mMutex);
            doomed  = std::move(mInstance);
            mRawPtr = nullptr;
        }
        doomed.reset();
    }

    void RegisterPluginObjectCell(const std::string_view pluginName, std::weak_ptr<RevocableObjectCell> cell) {
        PluginActivityRegistry::instance().registerCell(pluginName, std::move(cell));
    }

} // namespace Bridge

namespace Reflect {

    auto BridgeAsyncState::create() -> BridgeAsync {
        return std::make_shared<BridgeAsyncState>();
    }

    BridgeAsyncState::~BridgeAsyncState() noexcept {
        std::vector<Continuation> continuations;
        {
            std::lock_guard lock(mMutex);
            if (mOutcome.has_value() || mContinuations.empty()) {
                return;
            }
            mOutcome.emplace(Unexpected(MakeError(ErrorCategory::Bridge,
                                                  CommonErrorCode::OperationFailed,
                                                  "async bridge state destroyed before settling")));
            continuations.swap(mContinuations);
        }
        for (auto& cont: continuations) {
            if (cont) {
                try {
                    cont(*mOutcome);
                } catch (...) {}
            }
        }
    }

    void BridgeAsyncState::resolve(BridgeValue value) {
        settle(Expected<BridgeValue>{std::move(value)});
    }

    void BridgeAsyncState::reject(Error error) {
        settle(Expected<BridgeValue>{Unexpected(std::move(error))});
    }

    void BridgeAsyncState::settle(Expected<BridgeValue> outcome) {
        const auto                self = weak_from_this().lock();
        std::vector<Continuation> continuations;
        {
            std::lock_guard lock(mMutex);
            if (mOutcome.has_value()) {
                return;
            }
            mOutcome.emplace(std::move(outcome));
            continuations.swap(mContinuations);
        }
        mCv.notify_all();
        for (auto& cont: continuations) {
            if (cont) {
                try {
                    cont(*mOutcome);
                } catch (...) {}
            }
        }
    }

    void BridgeAsyncState::then(Continuation continuation) {
        if (!continuation) {
            return;
        }
        std::optional<Expected<BridgeValue>> immediate;
        {
            std::lock_guard lock(mMutex);
            if (mOutcome.has_value()) {
                immediate = mOutcome;
            } else {
                mContinuations.push_back(std::move(continuation));
                return;
            }
        }
        try {
            continuation(*immediate);
        } catch (...) {}
    }

    bool BridgeAsyncState::ready() const {
        std::lock_guard lock(mMutex);
        return mOutcome.has_value();
    }

    auto BridgeAsyncState::wait() -> const Expected<BridgeValue>& {
        std::unique_lock lock(mMutex);
        mCv.wait(lock, [&] { return mOutcome.has_value(); });
        return *mOutcome;
    }

    auto CoreBridgeCallable::create(std::shared_ptr<RevocableObjectCell> cell, const InvokeFn invokeFn)
            -> BridgeCallable {
        return std::make_shared<CoreBridgeCallable>(std::move(cell), invokeFn);
    }

    CoreBridgeCallable::CoreBridgeCallable(std::shared_ptr<RevocableObjectCell> cell, const InvokeFn invokeFn) noexcept
        : mCell(std::move(cell)), mInvokeFn(invokeFn) {}

    auto CoreBridgeCallable::ownerPlugin() const noexcept -> std::string_view {
        return mCell ? mCell->ownerPlugin() : std::string_view{"CloverCore"};
    }

    bool CoreBridgeCallable::alive() const noexcept {
        return mCell && mCell->alive() && mInvokeFn != nullptr;
    }

    bool CoreBridgeCallable::canInvokeSyncHere() const noexcept {
        return mInvokeFn != nullptr;
    }

    auto CoreBridgeCallable::invoke(const std::span<const BridgeValue> args) -> Expected<BridgeValue> {
        if (!mCell || mInvokeFn == nullptr) {
            return BridgeUnexpected(BridgeErrorCode::ObjectRevoked, "callback is no longer available");
        }
        auto pinned = mCell->pin();
        if (!pinned) {
            return Unexpected(std::move(pinned).error());
        }
        ScopedOwnerPlugin            ownerScope(mCell->ownerPlugin());
        Detail::ScopedDispatchPlugin dispatchScope(std::string(mCell->ownerPlugin()));
        return mInvokeFn(pinned->rawPtr, args);
    }

    auto CoreBridgeCallable::post(std::vector<BridgeValue> args) -> Expected<void> {
        if (auto res = invoke(args); !res) {
            return Unexpected(std::move(res).error());
        }
        return {};
    }

    auto CoreBridgeCallable::invokeAsync(std::vector<BridgeValue> args) -> BridgeAsync {
        auto state = std::make_shared<BridgeAsyncState>();
        auto res   = invoke(args);
        if (!res) {
            state->reject(std::move(res).error());
        } else if (auto* nested = std::get_if<BridgeAsync>(&res->data); nested != nullptr && *nested) {
            return *nested;
        } else {
            state->resolve(std::move(*res));
        }
        return state;
    }

} // namespace Reflect

} // namespace CloverNT
