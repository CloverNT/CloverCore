#pragma once

#include <CloverNT/API/Events/NtEvents.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Types.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <span>
#include <vector>

namespace CloverNT::Core::NtEngine::Codec {

[[nodiscard]] auto hydrateMessageRecord(v8::Isolate*           isolate,
                                        v8::Local<v8::Context> ctx,
                                        v8::Local<v8::Object>  rawMsg,
                                        bool                   seedEmojiLikes = true) -> Nt::MessageRecord;

[[nodiscard]] auto toMessageEvent(const Nt::MessageRecord& record) -> CloverNT::Event::MessageEvent;

[[nodiscard]] auto compileOutboundPackets(v8::Isolate*                        isolate,
                                          v8::Local<v8::Context>              ctx,
                                          const Nt::Peer&                     peer,
                                          std::span<const Nt::MessageSegment> segments)
        -> Expected<std::vector<v8::Local<v8::Array>>>;

} // namespace CloverNT::Core::NtEngine::Codec
