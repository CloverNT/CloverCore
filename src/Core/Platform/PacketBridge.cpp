#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Nt/Packet.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Platform/PacketBridge.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <mutex>
#include <span>
#include <vector>

namespace CloverNT::Core::Event {

struct PacketBridgeAccess {
    [[nodiscard]] static constexpr auto token() noexcept -> CloverNT::Event::KernelPublishToken {
        return CloverNT::Event::KernelPublishToken{};
    }
};

namespace {

    using namespace CloverNT;

    std::mutex                      gMutex;
    std::vector<CloverSubscription> gSubs;

    auto logger() -> Logger& {
        static auto instance = LoggerRegistry::getInstance().getOrCreate("PacketBridge");
        return *instance;
    }

    template <typename PacketT>
    void
    applyVerdict(CloverEvent* const ev, const PacketT& packet, const Nt::Bytes& originalBody, const bool cancelled) {
        if (cancelled) {
            ev->cancelled = 1;
            return;
        }
        if (packet.body == originalBody) {
            return;
        }
        thread_local std::array<Nt::Bytes, 8> ring;
        thread_local std::size_t              cursor = 0;
        auto&                                 buffer = ring[cursor++ & ring.size() - 1];
        buffer.assign(packet.body.begin(), packet.body.end());
        if (buffer.empty()) {
            buffer.reserve(1);
        }
        ev->replacement       = buffer.data();
        ev->replacementLength = buffer.size();
    }

    void recordSelfIdentityFromPacket(const Nt::Packet& pkt) noexcept {
        if (pkt.uin.empty() || pkt.uid.empty()) {
            return;
        }
        const auto cur = NtEngine::NtStore::instance().getSelfAccount();
        if (cur.uin > 0 && !cur.uid.empty()) {
            return;
        }
        std::int64_t parsedUin = 0;
        const auto [ptr, ec]   = std::from_chars(pkt.uin.data(), pkt.uin.data() + pkt.uin.size(), parsedUin);
        if (ec == std::errc{} && ptr == pkt.uin.data() + pkt.uin.size() && parsedUin > 0) {
            NtEngine::NtStore::instance().setSelfAccount(parsedUin, pkt.uid, cur.nickname, true);
        }
    }

    void CloverNT_KERNEL_CALL onSsoSend(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr) {
                return;
            }
            auto packet = Nt::Codec::decodePacket(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            recordSelfIdentityFromPacket(*packet);
            const auto originalBody = packet->body;
            const auto cancelled    = CloverNT::Event::EventBus::emit<CloverNT::Event::Events::PacketSend>(
                    *packet, PacketBridgeAccess::token());
            applyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL onSsoRecv(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr) {
                return;
            }
            auto packet = Nt::Codec::decodePacket(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            recordSelfIdentityFromPacket(*packet);
            const auto originalBody = packet->body;
            const auto cancelled    = CloverNT::Event::EventBus::emit<CloverNT::Event::Events::PacketRecv>(
                    *packet, PacketBridgeAccess::token());
            applyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL onO3Send(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr) {
                return;
            }
            auto packet = Nt::Codec::decodeO3(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            const auto originalBody = packet->body;
            const auto cancelled    = CloverNT::Event::EventBus::emit<CloverNT::Event::Events::O3Send>(
                    *packet, PacketBridgeAccess::token());
            applyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL onO3Recv(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr) {
                return;
            }
            auto packet = Nt::Codec::decodeO3(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            const auto originalBody = packet->body;
            const auto cancelled    = CloverNT::Event::EventBus::emit<CloverNT::Event::Events::O3Recv>(
                    *packet, PacketBridgeAccess::token());
            applyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL onCredential(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr) {
                return;
            }
            const auto credential = Nt::Codec::decodeCredential(std::span{ev->data, ev->length});
            if (!credential) {
                return;
            }
            (void) CloverNT::Event::EventBus::emit<CloverNT::Event::Events::Credential>(*credential,
                                                                                        PacketBridgeAccess::token());
        } catch (...) {}
    }

} // namespace

void startPacketBridge() {
    std::scoped_lock lock(gMutex);
    if (!gSubs.empty()) {
        return;
    }

    const auto subscribeOne = [](const std::string_view topic, const CloverEventCallback cb) {
        if (const auto sub = CloverEventSubscribe(topic.data(), cb, nullptr); sub != 0) {
            gSubs.push_back(sub);
        } else {
            logger().warn("CloverEventSubscribe failed (topic=\"{}\")", topic);
        }
    };

    subscribeOne(Nt::Events::kSsoSend, &onSsoSend);
    subscribeOne(Nt::Events::kSsoRecv, &onSsoRecv);
    subscribeOne(Nt::Events::kO3Send, &onO3Send);
    subscribeOne(Nt::Events::kO3Recv, &onO3Recv);
    subscribeOne(Nt::Events::kCredential, &onCredential);
    logger().debug("Kernel packet event dispatch registered (subscriptions={})", gSubs.size());
}

void stopPacketBridge() {
    std::scoped_lock lock(gMutex);
    for (const auto sub: gSubs) {
        if (sub != 0) {
            CloverEventUnsubscribe(sub);
        }
    }
    gSubs.clear();
}

} // namespace CloverNT::Core::Event
