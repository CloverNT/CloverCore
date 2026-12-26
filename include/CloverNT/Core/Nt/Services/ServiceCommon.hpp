#pragma once

#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Services.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

namespace CloverNT::Core::Nt {

[[nodiscard]] inline auto NextServiceSeq() noexcept -> std::int32_t {
    static std::atomic sSeq{10000};
    return sSeq.fetch_add(1, std::memory_order_relaxed);
}

[[nodiscard]] inline auto MakeV8Peer(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const CloverNT::Nt::Peer&    peer) -> v8::Local<v8::Object> {
    const auto obj = v8::Object::New(isolate);
    SetPropertyInt(ctx, obj, "chatType", peer.chatType);
    SetPropertyStr(ctx, obj, "peerUid", peer.peerUid);
    SetPropertyStr(ctx, obj, "guildId", peer.guildId);
    return obj;
}

[[nodiscard]] inline auto ParseJsonInt64(const nlohmann::json& j, const char* key, const std::int64_t def = 0)
        -> std::int64_t {
    if (!j.is_object() || !j.contains(key)) {
        return def;
    }
    const auto& v = j[key];
    if (v.is_number_integer()) {
        return v.get<std::int64_t>();
    }
    if (v.is_number_unsigned()) {
        return static_cast<std::int64_t>(v.get<std::uint64_t>());
    }
    if (v.is_string()) {
        const auto   s       = v.get<std::string>();
        std::int64_t parsed  = def;
        const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
        if (ec == std::errc{} && ptr == s.data() + s.size()) {
            return parsed;
        }
    }
    return def;
}

[[nodiscard]] inline auto ResolveMediaResourceAsync(std::string input, std::string defaultExt = "bin")
        -> Async::Future<ResolvedResource> {
    return NtSubsystem::IoPool().submit(
            [input = std::move(input), defaultExt = std::move(defaultExt)]() -> Expected<ResolvedResource> {
                return ResolveMediaResource(input, defaultExt);
            });
}

} // namespace CloverNT::Core::Nt
