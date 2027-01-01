#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/PlatformEvents.hpp>
#include <CloverNT/Core/Platform/DllEventSource.hpp>
#include <CloverNT/Core/Subsystems/KernelPublishAccess.hpp>
#include <CloverNT/Runtime/Kernel.hpp>

namespace CloverNT::Memory {
void FlushAndReleaseScanCache() noexcept;
}

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>

namespace CloverNT::Core::Platform {

namespace {

    struct DllEventState {
        std::mutex                    mutex;
        Runtime::Kernel::Subscription subscription;
    };

    auto DllEventStateInstance() -> DllEventState& {
        static DllEventState state;
        return state;
    }

    void CloverNT_KERNEL_CALL OnDllLoad(const char* const   baseName,
                                        const char* const   fullPath,
                                        const CloverAddress base,
                                        const std::size_t   size,
                                        void*) {
        try {
            const Event::DllLoadInfo info{
                    .baseName    = baseName != nullptr ? baseName : "",
                    .fullPath    = fullPath != nullptr ? fullPath : "",
                    .baseAddress = static_cast<std::uint64_t>(base),
                    .imageSize   = static_cast<std::uint64_t>(size),
            };
            (void) Event::EventBus::emit<Event::Events::DllLoad>(info, Event::Detail::KernelPublishAccess::token());
            CloverNT::Memory::FlushAndReleaseScanCache();
        } catch (...) {}
    }

} // namespace

void StartDllEventSource() {
    auto& [mutex, subscription] = DllEventStateInstance();
    std::lock_guard lock(mutex);
    subscription = Runtime::Kernel::onDllLoad(&OnDllLoad);
}

void StopDllEventSource() {
    auto& [mutex, subscription] = DllEventStateInstance();
    Runtime::Kernel::Subscription old;
    {
        std::lock_guard lock(mutex);
        old = std::move(subscription);
    }
    old.reset();
}

} // namespace CloverNT::Core::Platform
