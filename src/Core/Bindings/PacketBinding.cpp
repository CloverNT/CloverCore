#include <CloverNT/Core/Bindings/PacketBinding.hpp>
#include <CloverNT/Nt/Packet.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {
namespace {

    auto ClampTimeout(const double timeoutMs) -> std::chrono::milliseconds {
        if (!(timeoutMs > 0.0)) {
            return Nt::kDefaultTimeout;
        }
        return std::chrono::milliseconds{static_cast<std::int64_t>(timeoutMs)};
    }

} // namespace

bool PacketApi::ready() const {
    return Nt::Ready();
}

bool PacketApi::guardAvailable() const {
    return Nt::GuardAvailable();
}

auto PacketApi::lockedFamilies() const -> std::uint32_t {
    return Nt::LockedFamilies();
}

bool PacketApi::packetLocked() const {
    return Nt::PacketLocked();
}

bool PacketApi::credentialLocked() const {
    return Nt::CredentialLocked();
}

auto PacketApi::patchGuardState() const -> std::uint32_t {
    return Nt::PatchGuardState();
}

bool PacketApi::patchGuardActive() const {
    return Nt::PatchGuardActive();
}

bool PacketApi::patchGuardEnabledNext() const {
    return Nt::PatchGuardEnabledNext();
}

bool PacketApi::patchGuardRestartPending() const {
    return Nt::PatchGuardRestartPending();
}

auto PacketApi::credential() const -> std::optional<Nt::Credential> {
    return Nt::GetCredential();
}

auto PacketApi::send(std::string command, std::vector<std::uint8_t> body) const -> std::optional<std::uint32_t> {
    return Nt::Send(command, body);
}

auto PacketApi::call(std::string command, std::vector<std::uint8_t> body, const double timeoutMs) const
        -> std::optional<Nt::Packet> {
    return Nt::Call(command, body, ClampTimeout(timeoutMs));
}

auto PacketApi::receive(std::string command, const double timeoutMs) const -> std::optional<Nt::Packet> {
    return Nt::Receive(command, ClampTimeout(timeoutMs));
}

auto PacketApi::receiveSeq(const double seq, const double timeoutMs) const -> std::optional<Nt::Packet> {
    return Nt::Receive(static_cast<std::uint32_t>(seq), ClampTimeout(timeoutMs));
}

} // namespace CloverNT::Core::Bindings
