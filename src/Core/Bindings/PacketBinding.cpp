#include <CloverNT/API/Nt/Packet.hpp>
#include <CloverNT/Core/Bindings/PacketBinding.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {
namespace {

    auto clampTimeout(const double timeoutMs) -> std::chrono::milliseconds {
        if (!(timeoutMs > 0.0)) {
            return Nt::kDefaultTimeout;
        }
        return std::chrono::milliseconds{static_cast<std::int64_t>(timeoutMs)};
    }

} // namespace

bool PacketApi::ready() const {
    return Nt::ready();
}

bool PacketApi::guardAvailable() const {
    return Nt::guardAvailable();
}

auto PacketApi::lockedFamilies() const -> std::uint32_t {
    return Nt::lockedFamilies();
}

bool PacketApi::packetLocked() const {
    return Nt::packetLocked();
}

bool PacketApi::credentialLocked() const {
    return Nt::credentialLocked();
}

auto PacketApi::patchGuardState() const -> std::uint32_t {
    return Nt::patchGuardState();
}

bool PacketApi::patchGuardActive() const {
    return Nt::patchGuardActive();
}

bool PacketApi::patchGuardEnabledNext() const {
    return Nt::patchGuardEnabledNext();
}

bool PacketApi::patchGuardRestartPending() const {
    return Nt::patchGuardRestartPending();
}

auto PacketApi::credential() const -> std::optional<Nt::Credential> {
    return Nt::credential();
}

auto PacketApi::send(std::string command, std::vector<std::uint8_t> body) const -> std::optional<std::uint32_t> {
    return Nt::send(command, body);
}

auto PacketApi::call(std::string command, std::vector<std::uint8_t> body, const double timeoutMs) const
        -> std::optional<Nt::Packet> {
    return Nt::call(command, body, clampTimeout(timeoutMs));
}

auto PacketApi::receive(std::string command, const double timeoutMs) const -> std::optional<Nt::Packet> {
    return Nt::receive(command, clampTimeout(timeoutMs));
}

auto PacketApi::receiveSeq(const double seq, const double timeoutMs) const -> std::optional<Nt::Packet> {
    return Nt::receive(static_cast<std::uint32_t>(seq), clampTimeout(timeoutMs));
}

} // namespace CloverNT::Core::Modules::bridge
