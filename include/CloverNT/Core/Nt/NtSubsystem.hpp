#pragma once

#include <CloverNT/Core/Nt/Session/KernelCallbackCorrelator.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Session/UiTelemetrySimulator.hpp>
#include <CloverNT/Core/Nt/Transport/PacketEventAdapter.hpp>
#include <CloverNT/Core/Subsystems/ISubsystem.hpp>
#include <CloverNT/Core/Utils/IoPool.hpp>

#include <atomic>
#include <cstdint>
#include <memory>

namespace CloverNT::Core::Nt {

class NtSubsystem final : public Subsystems::ISubsystem {
public:
    NtSubsystem();
    ~NtSubsystem() noexcept override;

    auto onLoad() -> Expected<void> override;
    auto onEnable() -> Expected<void> override;
    auto onDisable() -> Expected<void> override;
    auto onUnload() -> Expected<void> override;

    void onNodeEnvironmentAttached();
    void onNodeEnvironmentDetaching() noexcept;

    [[nodiscard]] auto ioPool() noexcept -> Utils::IoPool& {
        return mIoPool;
    }
    [[nodiscard]] auto correlator() noexcept -> KernelCallbackCorrelator& {
        return mCorrelator;
    }
    [[nodiscard]] auto eventRouter() noexcept -> NtEventRouter& {
        return mEventRouter;
    }
    [[nodiscard]] auto sessionBridge() noexcept -> NtSessionBridge& {
        return mSessionBridge;
    }
    [[nodiscard]] auto telemetry() noexcept -> UiTelemetrySimulator& {
        return mTelemetry;
    }
    [[nodiscard]] auto packetAdapter() noexcept -> Transport::PacketEventAdapter& {
        return mPacketAdapter;
    }

    [[nodiscard]] static auto Current() noexcept -> NtSubsystem*;
    [[nodiscard]] static auto IoPool() noexcept -> Utils::IoPool&;
    [[nodiscard]] static auto Correlator() noexcept -> KernelCallbackCorrelator&;
    [[nodiscard]] static auto EventRouter() noexcept -> NtEventRouter&;
    [[nodiscard]] static auto SessionBridge() noexcept -> NtSessionBridge&;
    [[nodiscard]] static auto Telemetry() noexcept -> UiTelemetrySimulator&;

private:
    static std::atomic<NtSubsystem*> sActive;

    Utils::IoPool                 mIoPool;
    Transport::PacketEventAdapter mPacketAdapter;
    KernelCallbackCorrelator      mCorrelator;
    NtEventRouter                 mEventRouter;
    UiTelemetrySimulator          mTelemetry;
    NtSessionBridge               mSessionBridge;
    std::uint64_t                 mMessageEventDecoratorId{0};
};

} // namespace CloverNT::Core::Nt
