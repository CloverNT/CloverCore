#pragma once

#include <CloverNT/Runtime/Kernel.h>

#include <mutex>
#include <vector>

namespace CloverNT::Core::Nt::Transport {

class PacketEventAdapter {
public:
    PacketEventAdapter() = default;
    ~PacketEventAdapter() noexcept;

    PacketEventAdapter(const PacketEventAdapter&)            = delete;
    PacketEventAdapter& operator=(const PacketEventAdapter&) = delete;

    void start();
    void stop() noexcept;

private:
    std::mutex                      mMutex;
    std::vector<CloverSubscription> mSubs;
};

} // namespace CloverNT::Core::Nt::Transport
