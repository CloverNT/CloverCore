#pragma once

#include <CloverNT/API/Macros.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Plugin {

class CloverNT_API PluginActivity final {
public:
    class Guard final {
    public:
        Guard() noexcept = default;
        explicit Guard(PluginActivity* activity) noexcept : mActivity(activity) {}

        Guard(const Guard&)            = delete;
        Guard& operator=(const Guard&) = delete;

        Guard(Guard&& other) noexcept : mActivity(std::exchange(other.mActivity, nullptr)) {}

        auto operator=(Guard&& other) noexcept -> Guard& {
            if (this != &other) {
                release();
                mActivity = std::exchange(other.mActivity, nullptr);
            }
            return *this;
        }

        ~Guard() {
            release();
        }

        [[nodiscard]] explicit operator bool() const noexcept {
            return mActivity != nullptr;
        }

    private:
        void release() noexcept {
            if (mActivity != nullptr) {
                mActivity->leave();
                mActivity = nullptr;
            }
        }

        PluginActivity* mActivity{};
    };

    explicit PluginActivity(std::string pluginName) noexcept : mPluginName(std::move(pluginName)) {}
    PluginActivity(const PluginActivity&)            = delete;
    PluginActivity& operator=(const PluginActivity&) = delete;

    [[nodiscard]] auto pluginName() const noexcept -> std::string_view {
        return mPluginName;
    }

    [[nodiscard]] bool isClosing() const noexcept {
        return mClosing.load(std::memory_order_acquire);
    }

    [[nodiscard]] auto tryEnter() noexcept -> Guard {
        if (mClosing.load(std::memory_order_acquire)) {
            return Guard{};
        }
        mInFlight.fetch_add(1, std::memory_order_seq_cst);
        if (mClosing.load(std::memory_order_seq_cst)) {
            leave();
            return Guard{};
        }
        return Guard{this};
    }

    void beginClose() noexcept {
        mClosing.store(true, std::memory_order_seq_cst);
    }

    void reopen() noexcept {
        mClosing.store(false, std::memory_order_seq_cst);
    }

    [[nodiscard]] auto inFlight() const noexcept -> std::uint32_t {
        return mInFlight.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool waitIdleFor(std::uint32_t timeoutMs);
    void               waitIdle();

private:
    void leave() noexcept;

    std::string                mPluginName;
    std::atomic<bool>          mClosing{false};
    std::atomic<std::uint32_t> mInFlight{0};
    std::atomic<std::uint32_t> mWaiters{0};
    std::mutex                 mWaitMutex;
    std::condition_variable    mWaitCv;
};

CloverNT_API auto               CurrentOwnerPluginName() -> std::string;
[[nodiscard]] CloverNT_API auto ActiveScopedOwnerPluginName() -> std::optional<std::string>;
CloverNT_API auto               AcquirePluginActivity(std::string_view pluginName) -> std::shared_ptr<PluginActivity>;

class CloverNT_API ScopedOwnerPlugin final {
public:
    explicit ScopedOwnerPlugin(std::string_view pluginName);
    ScopedOwnerPlugin(const ScopedOwnerPlugin&)            = delete;
    ScopedOwnerPlugin& operator=(const ScopedOwnerPlugin&) = delete;
    ~ScopedOwnerPlugin();

private:
    std::string mPrevious;
    bool        mHadPrevious{false};
};

namespace Detail {

    class CloverNT_API ScopedDispatchPlugin final {
    public:
        explicit ScopedDispatchPlugin(std::string pluginName);
        ScopedDispatchPlugin(const ScopedDispatchPlugin&)            = delete;
        ScopedDispatchPlugin& operator=(const ScopedDispatchPlugin&) = delete;
        ~ScopedDispatchPlugin();

    private:
        std::string mPluginName;
    };

    [[nodiscard]] CloverNT_API bool IsPluginActivelyDispatchingOnThisThread(std::string_view pluginName) noexcept;
    [[nodiscard]] CloverNT_API bool HasAnyActiveDispatchOnThisThread() noexcept;
    CloverNT_API void               BeginClosePluginActivity(std::string_view pluginName);
    [[nodiscard]] CloverNT_API bool WaitPluginActivityIdleAndRevoke(std::string_view pluginName,
                                                                    std::uint32_t    timeoutMs = 5000);
    [[nodiscard]] CloverNT_API bool CloseAndDrainAllPluginActivities(std::uint32_t timeoutMs, std::string& stuckOut);

} // namespace Detail

} // namespace CloverNT::Plugin
