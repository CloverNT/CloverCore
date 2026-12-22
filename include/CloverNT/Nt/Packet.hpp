#pragma once
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Runtime/Nt.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef CLOVER_FAMILY_PATCHGUARD
    #define CLOVER_FAMILY_PATCHGUARD 0x00000004u
    #undef CLOVER_FAMILY_ALL
    #define CLOVER_FAMILY_ALL 0x00000007u
    #define CLOVER_PATCHGUARD_NEXT 0x00000008u
    #define CLOVER_PATCHGUARD_ACTIVE 0x00000001u
    #define CLOVER_PATCHGUARD_ENABLED 0x00000002u
    #define CLOVER_PATCHGUARD_STATE(lockedMask) (((std::uint32_t) (lockedMask) >> 2) & 0x3u)
#endif

namespace CloverNT::Nt {

using Bytes = std::vector<std::uint8_t>;

enum class Encryption : std::uint8_t {
    None    = 0,
    D2Key   = 1,
    ZeroKey = 2,
};

struct Packet {
    std::uint32_t seq{};
    std::string   command;
    std::string   uin;
    std::string   uid;
    Encryption    encryption{Encryption::None};
    Bytes         body;

    bool injected{false};
};

struct O3Packet {
    std::string command;
    Bytes       body;
};

struct Credential {
    std::string                  uin;
    std::string                  uid;
    Bytes                        a2;
    Bytes                        d2;
    std::array<std::uint8_t, 16> d2Key{};
};

namespace Events {
    inline constexpr std::string_view kSsoSend    = "packet::sso::send";
    inline constexpr std::string_view kSsoRecv    = "packet::sso::recv";
    inline constexpr std::string_view kO3Send     = "packet::o3::send";
    inline constexpr std::string_view kO3Recv     = "packet::o3::recv";
    inline constexpr std::string_view kCredential = "packet::credential";
} // namespace Events

inline constexpr std::chrono::milliseconds kDefaultTimeout{5000};

namespace Codec {

    inline constexpr std::uint32_t kMaxField = 64u * 1024u * 1024u;

    namespace Detail {

        inline void PutU32(Bytes& out, const std::uint32_t value) {
            out.push_back(static_cast<std::uint8_t>(value & 0xFF));
            out.push_back(static_cast<std::uint8_t>(value >> 8 & 0xFF));
            out.push_back(static_cast<std::uint8_t>(value >> 16 & 0xFF));
            out.push_back(static_cast<std::uint8_t>(value >> 24 & 0xFF));
        }

        inline void PutBytes(Bytes& out, const std::span<const std::uint8_t> bytes) {
            PutU32(out, static_cast<std::uint32_t>(bytes.size()));
            out.insert(out.end(), bytes.begin(), bytes.end());
        }

        inline void PutString(Bytes& out, const std::string_view str) {
            PutBytes(out, std::span{reinterpret_cast<const std::uint8_t*>(str.data()), str.size()});
        }

        class Reader {
        public:
            explicit Reader(const std::span<const std::uint8_t> data) noexcept : mData(data) {}

            [[nodiscard]] bool readU32(std::uint32_t& out) noexcept {
                if (mData.size() - mPos < 4) {
                    return false;
                }
                out = static_cast<std::uint32_t>(mData[mPos]) | static_cast<std::uint32_t>(mData[mPos + 1]) << 8 |
                      static_cast<std::uint32_t>(mData[mPos + 2]) << 16 |
                      static_cast<std::uint32_t>(mData[mPos + 3]) << 24;
                mPos += 4;
                return true;
            }

            [[nodiscard]] bool readU8(std::uint8_t& out) noexcept {
                if (mData.size() - mPos < 1) {
                    return false;
                }
                out = mData[mPos++];
                return true;
            }

            [[nodiscard]] bool readBytes(Bytes& out) {
                std::uint32_t length = 0;
                if (!readU32(length) || length > kMaxField || mData.size() - mPos < length) {
                    return false;
                }
                out.assign(mData.begin() + static_cast<std::ptrdiff_t>(mPos),
                           mData.begin() + static_cast<std::ptrdiff_t>(mPos + length));
                mPos += length;
                return true;
            }

            [[nodiscard]] bool readString(std::string& out) {
                std::uint32_t length = 0;
                if (!readU32(length) || length > kMaxField || mData.size() - mPos < length) {
                    return false;
                }
                out.assign(reinterpret_cast<const char*>(mData.data()) + mPos, length);
                mPos += length;
                return true;
            }

            [[nodiscard]] bool readRaw(std::uint8_t* dest, const std::size_t count) noexcept {
                if (mData.size() - mPos < count) {
                    return false;
                }
                for (std::size_t i = 0; i < count; ++i) {
                    dest[i] = mData[mPos + i];
                }
                mPos += count;
                return true;
            }

        private:
            std::span<const std::uint8_t> mData;
            std::size_t                   mPos{0};
        };

    } // namespace Detail

    [[nodiscard]] inline Bytes EncodePacket(const Packet& packet) {
        Bytes out;
        Detail::PutU32(out, packet.seq);
        out.push_back(static_cast<std::uint8_t>(packet.encryption));
        Detail::PutString(out, packet.command);
        Detail::PutString(out, packet.uin);
        Detail::PutBytes(out, packet.body);
        out.push_back(packet.injected ? std::uint8_t{1} : std::uint8_t{0});
        Detail::PutString(out, packet.uid);
        return out;
    }

    [[nodiscard]] inline std::optional<Packet> DecodePacket(const std::span<const std::uint8_t> data) {
        Detail::Reader reader(data);
        Packet         packet;
        std::uint8_t   enc = 0;
        if (!reader.readU32(packet.seq) || !reader.readU8(enc) || !reader.readString(packet.command) ||
            !reader.readString(packet.uin) || !reader.readBytes(packet.body)) {
            return std::nullopt;
        }
        packet.encryption = static_cast<Encryption>(enc);

        if (std::uint8_t flags = 0; reader.readU8(flags)) {
            packet.injected = (flags & 1U) != 0;
            (void) reader.readString(packet.uid);
        }
        return packet;
    }

    [[nodiscard]] inline Bytes EncodeO3(const O3Packet& packet) {
        Bytes out;
        Detail::PutString(out, packet.command);
        Detail::PutBytes(out, packet.body);
        return out;
    }

    [[nodiscard]] inline std::optional<O3Packet> DecodeO3(const std::span<const std::uint8_t> data) {
        Detail::Reader reader(data);
        O3Packet       packet;
        if (!reader.readString(packet.command) || !reader.readBytes(packet.body)) {
            return std::nullopt;
        }
        return packet;
    }

    [[nodiscard]] inline Bytes EncodeCredential(const Credential& credential) {
        Bytes out;
        Detail::PutString(out, credential.uin);
        Detail::PutBytes(out, credential.a2);
        Detail::PutBytes(out, credential.d2);
        out.insert(out.end(), credential.d2Key.begin(), credential.d2Key.end());
        Detail::PutString(out, credential.uid);
        return out;
    }

    [[nodiscard]] inline std::optional<Credential> DecodeCredential(const std::span<const std::uint8_t> data) {
        Detail::Reader reader(data);
        Credential     credential;
        if (!reader.readString(credential.uin) || !reader.readBytes(credential.a2) ||
            !reader.readBytes(credential.d2) || !reader.readRaw(credential.d2Key.data(), credential.d2Key.size())) {
            return std::nullopt;
        }
        (void) reader.readString(credential.uid);
        return credential;
    }

} // namespace Codec

namespace Detail {

    using PacketReadyFn      = CloverBool(CloverNT_KERNEL_CALL*)();
    using GetLockedFn        = std::uint32_t(CloverNT_KERNEL_CALL*)();
    using PacketCredentialFn = CloverBool(CloverNT_KERNEL_CALL*)(CloverPacketSink, void*);
    using PacketSendFn       = CloverBool(CloverNT_KERNEL_CALL*)(
            const char*, std::size_t, const std::uint8_t*, std::size_t, std::uint32_t*);
    using PacketCallFn = CloverBool(CloverNT_KERNEL_CALL*)(
            const char*, std::size_t, const std::uint8_t*, std::size_t, std::uint32_t, CloverPacketSink, void*);
    using PacketRecvCmdFn =
            CloverBool(CloverNT_KERNEL_CALL*)(const char*, std::size_t, std::uint32_t, CloverPacketSink, void*);
    using PacketRecvSeqFn = CloverBool(CloverNT_KERNEL_CALL*)(std::uint32_t, std::uint32_t, CloverPacketSink, void*);

    [[nodiscard]] inline auto ResolveLoaderSymbol(const char* const name) noexcept -> void* {
#if defined(CloverNT_API_STATIC)
        (void) name;
        return nullptr;
#else
        return CloverNT::Host::ResolveHostSymbol(name);
#endif
    }

    template <class FnPtr>
    [[nodiscard]] auto CachedLoaderFn(std::atomic<FnPtr>& slot, const char* const name) noexcept -> FnPtr {
        if (auto* const fn = slot.load(std::memory_order_acquire); fn != nullptr) {
            return fn;
        }
        auto* const resolved = reinterpret_cast<FnPtr>(ResolveLoaderSymbol(name));
        if (resolved != nullptr) {
            slot.store(resolved, std::memory_order_release);
        }
        return resolved;
    }

    [[nodiscard]] inline auto GetPacketReadyFn() noexcept -> PacketReadyFn {
        static std::atomic<PacketReadyFn> slot{nullptr};
        return CachedLoaderFn(slot, "CloverPacketReady");
    }

    [[nodiscard]] inline auto GetLockedStateFn() noexcept -> GetLockedFn {
        static std::atomic<GetLockedFn> slot{nullptr};
        return CachedLoaderFn(slot, "CloverGetLocked");
    }

    [[nodiscard]] inline auto GetPacketCredentialFn() noexcept -> PacketCredentialFn {
        static std::atomic<PacketCredentialFn> slot{nullptr};
        return CachedLoaderFn(slot, "CloverPacketCredential");
    }

    [[nodiscard]] inline auto GetPacketSendFn() noexcept -> PacketSendFn {
        static std::atomic<PacketSendFn> slot{nullptr};
        return CachedLoaderFn(slot, "CloverPacketSend");
    }

    [[nodiscard]] inline auto GetPacketCallFn() noexcept -> PacketCallFn {
        static std::atomic<PacketCallFn> slot{nullptr};
        return CachedLoaderFn(slot, "CloverPacketCall");
    }

    [[nodiscard]] inline auto GetPacketRecvCmdFn() noexcept -> PacketRecvCmdFn {
        static std::atomic<PacketRecvCmdFn> slot{nullptr};
        return CachedLoaderFn(slot, "CloverPacketReceiveByCommand");
    }

    [[nodiscard]] inline auto GetPacketRecvSeqFn() noexcept -> PacketRecvSeqFn {
        static std::atomic<PacketRecvSeqFn> slot{nullptr};
        return CachedLoaderFn(slot, "CloverPacketReceiveBySequence");
    }

    inline void CloverNT_KERNEL_CALL PacketSink(const std::uint8_t* const data,
                                                const std::size_t         len,
                                                void* const               user) {
        try {
            if (user != nullptr) {
                *static_cast<std::optional<Packet>*>(user) = Codec::DecodePacket(std::span{data, len});
            }
        } catch (...) {}
    }

    inline void CloverNT_KERNEL_CALL CredentialSink(const std::uint8_t* const data,
                                                    const std::size_t         len,
                                                    void* const               user) {
        try {
            if (user != nullptr) {
                *static_cast<std::optional<Credential>*>(user) = Codec::DecodeCredential(std::span{data, len});
            }
        } catch (...) {}
    }

    [[nodiscard]] constexpr auto ClampTimeoutMs(const std::chrono::milliseconds timeout) noexcept -> std::uint32_t {
        const auto count = timeout.count();
        if (count <= 0) {
            return 0u;
        }
        if (count >= static_cast<std::chrono::milliseconds::rep>(UINT32_MAX)) {
            return UINT32_MAX;
        }
        return static_cast<std::uint32_t>(count);
    }

} // namespace Detail

[[nodiscard]] inline auto Ready() -> bool {
    const auto fn = Detail::GetPacketReadyFn();
    return fn != nullptr && fn() != 0;
}

[[nodiscard]] inline auto GuardAvailable() noexcept -> bool {
    return Detail::GetLockedStateFn() != nullptr;
}

[[nodiscard]] inline auto LockedFamilies() -> std::uint32_t {
    const auto fn = Detail::GetLockedStateFn();
    return fn != nullptr ? fn() : 0u;
}

[[nodiscard]] inline auto PacketLocked() -> bool {
    return (LockedFamilies() & CLOVER_FAMILY_PACKET) != 0;
}

[[nodiscard]] inline auto CredentialLocked() -> bool {
    return (LockedFamilies() & CLOVER_FAMILY_CREDENTIAL) != 0;
}

[[nodiscard]] inline auto PatchGuardState() -> std::uint32_t {
    return CLOVER_PATCHGUARD_STATE(LockedFamilies());
}

[[nodiscard]] inline auto PatchGuardActive() -> bool {
    return (PatchGuardState() & CLOVER_PATCHGUARD_ACTIVE) != 0;
}

[[nodiscard]] inline auto PatchGuardEnabledNext() -> bool {
    return (PatchGuardState() & CLOVER_PATCHGUARD_ENABLED) != 0;
}

[[nodiscard]] inline auto PatchGuardRestartPending() -> bool {
    const auto state = PatchGuardState();
    return ((state & CLOVER_PATCHGUARD_ACTIVE) != 0) != ((state & CLOVER_PATCHGUARD_ENABLED) != 0);
}

[[nodiscard]] inline auto GetCredential() -> std::optional<Credential> {
    const auto fn = Detail::GetPacketCredentialFn();
    if (fn == nullptr) {
        return std::nullopt;
    }
    std::optional<Credential> out;
    if (fn(&Detail::CredentialSink, &out) == 0) {
        return std::nullopt;
    }
    return out;
}

[[nodiscard]] inline auto Send(const std::string_view command, const std::span<const std::uint8_t> body)
        -> std::optional<std::uint32_t> {
    const auto fn = Detail::GetPacketSendFn();
    if (fn == nullptr) {
        return std::nullopt;
    }
    std::uint32_t seq = 0;
    if (fn(command.data(), command.size(), body.data(), body.size(), &seq) == 0) {
        return std::nullopt;
    }
    return seq;
}

[[nodiscard]] inline auto Receive(const std::string_view          command,
                                  const std::chrono::milliseconds timeout = kDefaultTimeout) -> std::optional<Packet> {
    const auto fn = Detail::GetPacketRecvCmdFn();
    if (fn == nullptr) {
        return std::nullopt;
    }
    std::optional<Packet> out;
    if (fn(command.data(), command.size(), Detail::ClampTimeoutMs(timeout), &Detail::PacketSink, &out) == 0) {
        return std::nullopt;
    }
    return out;
}

[[nodiscard]] inline auto Receive(const std::uint32_t seq, const std::chrono::milliseconds timeout = kDefaultTimeout)
        -> std::optional<Packet> {
    const auto fn = Detail::GetPacketRecvSeqFn();
    if (fn == nullptr) {
        return std::nullopt;
    }
    std::optional<Packet> out;
    if (fn(seq, Detail::ClampTimeoutMs(timeout), &Detail::PacketSink, &out) == 0) {
        return std::nullopt;
    }
    return out;
}

[[nodiscard]] inline auto Call(const std::string_view              command,
                               const std::span<const std::uint8_t> body,
                               const std::chrono::milliseconds     timeout = kDefaultTimeout) -> std::optional<Packet> {
    if (const auto fn = Detail::GetPacketCallFn(); fn != nullptr) {
        std::optional<Packet> out;
        if (fn(command.data(),
               command.size(),
               body.data(),
               body.size(),
               Detail::ClampTimeoutMs(timeout),
               &Detail::PacketSink,
               &out) == 0) {
            return std::nullopt;
        }
        return out;
    }
    const auto seq = Send(command, body);
    if (!seq) {
        return std::nullopt;
    }
    return *seq != 0 ? Receive(*seq, timeout) : Receive(command, timeout);
}

} // namespace CloverNT::Nt
