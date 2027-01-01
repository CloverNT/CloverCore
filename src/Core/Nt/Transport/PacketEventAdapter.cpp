#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Transport/PacketEventAdapter.hpp>
#include <CloverNT/Core/Subsystems/KernelPublishAccess.hpp>
#include <CloverNT/Nt/Packet.hpp>

#include <array>
#include <charconv>
#include <cstddef>
#include <span>

namespace CloverNT::Core::Nt::Transport {

namespace {

    using namespace CloverNT;

    auto GetLogger() -> Logger& {
        static auto instance = LoggerRegistry::getInstance().getOrCreate("PacketEventAdapter");
        return *instance;
    }

    template <typename PacketT>
    void ApplyVerdict(CloverEvent* const         ev,
                      const PacketT&             packet,
                      const CloverNT::Nt::Bytes& originalBody,
                      const bool                 cancelled) {
        if (cancelled) {
            ev->cancelled = 1;
            return;
        }
        if (packet.body == originalBody) {
            return;
        }
        constexpr std::size_t                           kMaxRetainedRingBytes = std::size_t{64} * 1024;
        thread_local std::array<CloverNT::Nt::Bytes, 8> ring;
        thread_local std::size_t                        cursor = 0;
        auto&                                           buffer = ring[cursor++ & (ring.size() - 1)];
        if (buffer.capacity() > kMaxRetainedRingBytes && packet.body.size() <= kMaxRetainedRingBytes) {
            CloverNT::Nt::Bytes{}.swap(buffer);
        }
        buffer.assign(packet.body.begin(), packet.body.end());
        if (buffer.empty()) {
            buffer.reserve(1);
        }
        ev->replacement       = buffer.data();
        ev->replacementLength = buffer.size();
    }

    void RecordSelfIdentityFromPacket(const CloverNT::Nt::Packet& pkt) noexcept {
        if (pkt.uin.empty() || pkt.uid.empty()) {
            return;
        }
        const auto cur = NtStore::instance().getSelfAccount();
        if (cur.uin > 0 && !cur.uid.empty()) {
            return;
        }
        std::int64_t parsedUin = 0;
        if (const auto [ptr, ec] = std::from_chars(pkt.uin.data(), pkt.uin.data() + pkt.uin.size(), parsedUin);
            ec == std::errc{} && ptr == pkt.uin.data() + pkt.uin.size() && parsedUin > 0) {
            NtStore::instance().setSelfAccount(parsedUin, pkt.uid, cur.nickname, true);
        }
    }

    void CloverNT_KERNEL_CALL OnSsoSend(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr) {
                return;
            }
            const bool hasListeners = Event::EventBus::listenerCount(Event::Events::PacketSend::topic) > 0;
            const auto cur          = NtStore::instance().getSelfAccount();
            const bool needSelf     = cur.uin <= 0 || cur.uid.empty();
            if (!hasListeners && !needSelf) {
                return;
            }
            auto packet = CloverNT::Nt::Codec::DecodePacket(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            if (needSelf) {
                RecordSelfIdentityFromPacket(*packet);
            }
            if (!hasListeners) {
                return;
            }
            const auto originalBody = packet->body;
            const auto cancelled    = Event::EventBus::emit<Event::Events::PacketSend>(
                    *packet, Event::Detail::KernelPublishAccess::token());
            ApplyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL OnSsoRecv(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr) {
                return;
            }
            const bool hasListeners = Event::EventBus::listenerCount(Event::Events::PacketRecv::topic) > 0;
            const auto cur          = NtStore::instance().getSelfAccount();
            const bool needSelf     = cur.uin <= 0 || cur.uid.empty();
            if (!hasListeners && !needSelf) {
                return;
            }
            auto packet = CloverNT::Nt::Codec::DecodePacket(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            if (needSelf) {
                RecordSelfIdentityFromPacket(*packet);
            }
            if (!hasListeners) {
                return;
            }
            const auto originalBody = packet->body;
            const auto cancelled    = Event::EventBus::emit<Event::Events::PacketRecv>(
                    *packet, Event::Detail::KernelPublishAccess::token());
            ApplyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL OnO3Send(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr || Event::EventBus::listenerCount(Event::Events::O3Send::topic) == 0) {
                return;
            }
            auto packet = CloverNT::Nt::Codec::DecodeO3(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            const auto originalBody = packet->body;
            const auto cancelled =
                    Event::EventBus::emit<Event::Events::O3Send>(*packet, Event::Detail::KernelPublishAccess::token());
            ApplyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL OnO3Recv(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr || Event::EventBus::listenerCount(Event::Events::O3Recv::topic) == 0) {
                return;
            }
            auto packet = CloverNT::Nt::Codec::DecodeO3(std::span{ev->data, ev->length});
            if (!packet) {
                return;
            }
            const auto originalBody = packet->body;
            const auto cancelled =
                    Event::EventBus::emit<Event::Events::O3Recv>(*packet, Event::Detail::KernelPublishAccess::token());
            ApplyVerdict(ev, *packet, originalBody, cancelled && *cancelled);
        } catch (...) {}
    }

    void CloverNT_KERNEL_CALL OnCredential(CloverEvent* const ev, void*) {
        try {
            if (ev == nullptr || Event::EventBus::listenerCount(Event::Events::Credential::topic) == 0) {
                return;
            }
            const auto credential = CloverNT::Nt::Codec::DecodeCredential(std::span{ev->data, ev->length});
            if (!credential) {
                return;
            }
            (void) Event::EventBus::emit<Event::Events::Credential>(*credential,
                                                                    Event::Detail::KernelPublishAccess::token());
        } catch (...) {}
    }

} // namespace

PacketEventAdapter::~PacketEventAdapter() noexcept {
    stop();
}

void PacketEventAdapter::start() {
    std::lock_guard lock(mMutex);
    if (!mSubs.empty()) {
        return;
    }

    const auto subscribeOne = [this](const std::string_view topic, CloverEventCallback cb) {
        const std::string topicStr{topic};
        if (const auto sub = CloverEventSubscribe(topicStr.c_str(), cb, nullptr); sub != 0) {
            mSubs.push_back(sub);
        } else {
            GetLogger().warn("CloverEventSubscribe failed (topic=\"{}\")", topic);
        }
    };

    subscribeOne(CloverNT::Nt::Events::kSsoSend, &OnSsoSend);
    subscribeOne(CloverNT::Nt::Events::kSsoRecv, &OnSsoRecv);
    subscribeOne(CloverNT::Nt::Events::kO3Send, &OnO3Send);
    subscribeOne(CloverNT::Nt::Events::kO3Recv, &OnO3Recv);
    subscribeOne(CloverNT::Nt::Events::kCredential, &OnCredential);

    GetLogger().debug("Packet event adapter active ({} kernel channel subscriptions).", mSubs.size());
}

void PacketEventAdapter::stop() noexcept {
    std::vector<CloverSubscription> subs;
    {
        std::lock_guard lock(mMutex);
        subs = std::move(mSubs);
    }
    for (const auto sub: subs) {
        if (sub != 0) {
            CloverEventUnsubscribe(sub);
        }
    }
}

} // namespace CloverNT::Core::Nt::Transport
