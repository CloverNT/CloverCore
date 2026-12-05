#pragma once
#include <CloverNT/API/Nt/Packet.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class PacketApi : public Alka::Trackable {
public:
    explicit PacketApi(JsRuntime::State* state) noexcept : mState(state) {}

    [[nodiscard]] bool ready() const;
    [[nodiscard]] bool guardAvailable() const;
    [[nodiscard]] auto lockedFamilies() const -> std::uint32_t;
    [[nodiscard]] bool packetLocked() const;
    [[nodiscard]] bool credentialLocked() const;
    [[nodiscard]] auto patchGuardState() const -> std::uint32_t;
    [[nodiscard]] bool patchGuardActive() const;
    [[nodiscard]] bool patchGuardEnabledNext() const;
    [[nodiscard]] bool patchGuardRestartPending() const;
    [[nodiscard]] auto credential() const -> std::optional<Nt::Credential>;
    [[nodiscard]] auto send(std::string command, std::vector<std::uint8_t> body) const -> std::optional<std::uint32_t>;
    [[nodiscard]] auto call(std::string command, std::vector<std::uint8_t> body, double timeoutMs) const
            -> std::optional<Nt::Packet>;
    [[nodiscard]] auto receive(std::string command, double timeoutMs) const -> std::optional<Nt::Packet>;
    [[nodiscard]] auto receiveSeq(double seq, double timeoutMs) const -> std::optional<Nt::Packet>;

private:
    [[maybe_unused]] JsRuntime::State* mState;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PacketApi>
    : Class<CloverNT::Core::Modules::bridge::PacketApi, "PacketApi"> {
    using P                       = CloverNT::Core::Modules::bridge::PacketApi;
    static constexpr auto doc     = "QQNT's network packet access.";
    static constexpr auto members = Alka::members(Alka::method<&P::ready>(),
                                                  Alka::method<&P::guardAvailable>(),
                                                  Alka::method<&P::lockedFamilies>(),
                                                  Alka::method<&P::packetLocked>(),
                                                  Alka::method<&P::credentialLocked>(),
                                                  Alka::method<&P::patchGuardState>(),
                                                  Alka::method<&P::patchGuardActive>(),
                                                  Alka::method<&P::patchGuardEnabledNext>(),
                                                  Alka::method<&P::patchGuardRestartPending>(),
                                                  Alka::method<&P::credential>(),
                                                  Alka::method<&P::send>(arg("command"), arg("body")),
                                                  Alka::method<&P::call>(arg("command"), arg("body"), arg("timeoutMs")),
                                                  Alka::method<&P::receive>(arg("command"), arg("timeoutMs")),
                                                  Alka::method<&P::receiveSeq>(arg("seq"), arg("timeoutMs")));
};

template <>
struct Alka::Bind<CloverNT::Nt::Packet> : Record<CloverNT::Nt::Packet, "Packet"> {
    using T                       = CloverNT::Nt::Packet;
    static constexpr auto doc     = "A decoded SSO packet.";
    static constexpr auto members = Alka::members(Alka::prop<&T::seq>(),
                                                  Alka::prop<&T::command>(),
                                                  Alka::prop<&T::uin>(),
                                                  Alka::prop<&T::uid>(),
                                                  Alka::prop<&T::encryption>(),
                                                  Alka::prop<&T::body>(),
                                                  Alka::prop<&T::injected>());
};

template <>
struct Alka::Bind<CloverNT::Nt::O3Packet> : Record<CloverNT::Nt::O3Packet, "O3Packet"> {
    using T                       = CloverNT::Nt::O3Packet;
    static constexpr auto doc     = "A plaintext o3 secure-channel packet.";
    static constexpr auto members = Alka::members(Alka::prop<&T::command>(), Alka::prop<&T::body>());
};

template <>
struct Alka::Bind<CloverNT::Nt::Credential> : Record<CloverNT::Nt::Credential, "Credential"> {
    using T                       = CloverNT::Nt::Credential;
    static constexpr auto doc     = "Captured session credentials.";
    static constexpr auto members = Alka::members(Alka::prop<&T::uin>(readonly),
                                                  Alka::prop<&T::uid>(readonly),
                                                  Alka::prop<&T::a2>(readonly),
                                                  Alka::prop<&T::d2>(readonly),
                                                  Alka::prop<&T::d2Key>(readonly));
};
