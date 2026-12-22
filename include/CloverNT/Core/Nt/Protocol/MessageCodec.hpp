#pragma once

#include <CloverNT/API/Events/NtEvents.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/Nt/Protocol/OutboundMediaPrep.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>
#include <CloverNT/Nt/Segments.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <span>
#include <vector>

namespace CloverNT::Core::Nt::Codec {

[[nodiscard]] auto HydrateMessageRecord(v8::Isolate*           isolate,
                                        v8::Local<v8::Context> ctx,
                                        v8::Local<v8::Object>  rawMsg,
                                        bool                   seedEmojiLikes = true) -> CloverNT::Nt::MessageRecord;

[[nodiscard]] auto ToMessageEvent(const CloverNT::Nt::MessageRecord& record) -> Event::MessageEvent;

[[nodiscard]] auto CompileOutboundPackets(v8::Isolate*                                  isolate,
                                          v8::Local<v8::Context>                        ctx,
                                          const CloverNT::Nt::Peer&                     peer,
                                          std::span<const CloverNT::Nt::MessageSegment> segments,
                                          PreparedOutboundMedia*                        prepared = nullptr)
        -> Expected<std::vector<v8::Local<v8::Array>>>;

} // namespace CloverNT::Core::Nt::Codec
