#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>

#include <atomic>

namespace CloverNT::Core::Subsystems {

enum class SubsystemState {
    Registered,
    Loaded,
    Enabling,
    Enabled,
    Disabling,
};

class CloverNT_TYPE_VISIBLE ISubsystem {
public:
    friend class SubsystemManager;

    virtual ~ISubsystem() = default;

    [[nodiscard]] virtual auto onLoad() -> Expected<void> {
        return {};
    }

    [[nodiscard]] virtual auto onUnload() -> Expected<void> {
        return {};
    }

    [[nodiscard]] virtual auto onEnable() -> Expected<void>  = 0;
    [[nodiscard]] virtual auto onDisable() -> Expected<void> = 0;

    [[nodiscard]] auto state() const noexcept -> SubsystemState {
        return mState.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool isLoaded() const noexcept {
        return state() >= SubsystemState::Loaded;
    }

    [[nodiscard]] bool isEnabled() const noexcept {
        return state() == SubsystemState::Enabled;
    }

protected:
    std::atomic<SubsystemState> mState{SubsystemState::Registered};
};

} // namespace CloverNT::Core::Subsystems
