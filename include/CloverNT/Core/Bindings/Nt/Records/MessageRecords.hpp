#pragma once

#include <CloverNT/Core/Bindings/Nt/Records/BridgeHelpers.hpp>

template <>
struct Alka::Bind<CloverNT::Nt::SendMessageResult>
    : ReadonlyRecord<CloverNT::Nt::SendMessageResult, "SendMessageResult"> {
    static constexpr auto doc = "Outbound message receipt.";
};

template <>
struct Alka::Bind<CloverNT::Nt::QuotedMessage> : ReadonlyRecord<CloverNT::Nt::QuotedMessage, "QuotedMessage"> {
    static constexpr auto doc = "Quoted reply reference.";
};

template <>
struct Alka::Bind<CloverNT::Nt::EmojiLikeUserInfo>
    : ReadonlyRecord<CloverNT::Nt::EmojiLikeUserInfo, "EmojiLikeUserInfo"> {
    static constexpr auto doc = "User reaction entry on a message.";
};

template <>
struct Alka::Bind<CloverNT::Nt::UrlPreviewInfo> : ReadonlyRecord<CloverNT::Nt::UrlPreviewInfo, "UrlPreviewInfo"> {
    static constexpr auto doc = "Checked URL safety and preview metadata.";
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageSegment> : TypeAlias<CloverNT::Nt::MessageSegment, "MessageSegment"> {
    static constexpr auto             doc = "Structured QQNT message segment discriminated union.";
    static constexpr std::string_view definition =
            "\n"
            "        | { type: \"text\"; text: string }\n"
            "        | { type: \"at\"; uin?: number; uid?: string; name?: string }\n"
            "        | { type: \"atAll\" }\n"
            "        | { type: \"face\"; id: number; name?: string; isLarge?: boolean }\n"
            "        | { type: \"marketFace\"; emojiId: string; emojiPackageId: number; key: string; summary?: string; "
            "width?: number; height?: number }\n"
            "        | { type: \"reply\"; messageId?: number; msgId?: string; msgSeq?: number; senderUin?: number; "
            "senderUid?: string; text?: string }\n"
            "        | { type: \"image\"; file?: string; url?: string; path?: string; md5?: string; fileUuid?: string; "
            "width?: number; height?: number; size?: number; subType?: number; summary?: string }\n"
            "        | { type: \"voice\"; file?: string; url?: string; path?: string; md5?: string; fileUuid?: string; "
            "duration?: number; size?: number; magic?: boolean }\n"
            "        | { type: \"video\"; file?: string; thumb?: string; url?: string; path?: string; md5?: string; "
            "fileUuid?: string; duration?: number; width?: number; height?: number; size?: number }\n"
            "        | { type: \"file\"; file?: string; name?: string; url?: string; path?: string; fileId?: string; "
            "md5?: string; size?: number; folderId?: string }\n"
            "        | { type: \"json\"; data: string }\n"
            "        | { type: \"xml\"; data: string; serviceId?: number }\n"
            "        | { type: \"markdown\"; content: string }\n"
            "        | { type: \"dice\"; value?: number }\n"
            "        | { type: \"rps\"; value?: number }\n"
            "        | { type: \"poke\"; pokeType?: number; pokeId?: number; strength?: number; name?: string }\n"
            "        | { type: \"location\"; lat: number; lon: number; title?: string; address?: string }\n"
            "        | { type: \"music\"; platform: string; id?: string; url?: string; audio?: string; title?: string; "
            "content?: string; image?: string }\n"
            "        | { type: \"contact\"; contactType: string; id: number; title?: string }\n"
            "        | { type: \"forward\"; resId?: string; prompt?: string; summary?: string; source?: string; "
            "arkJson?: string; nodesJson?: string; nodes?: ReadonlyArray<ForwardNode> }\n"
            "        | { type: \"raw\"; kind: string; payload?: string; summary?: string }";
};

template <>
struct Alka::Converter<CloverNT::Nt::MessageSegment> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::MessageSegment> {
        return CloverNT::Core::Bindings::ParseJsMessageSegment(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::MessageSegment& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Bindings::ToJsMessageSegment(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::ForwardNode> : Record<CloverNT::Nt::ForwardNode, "ForwardNode"> {
    using T                       = CloverNT::Nt::ForwardNode;
    static constexpr auto doc     = "Synthetic or referenced forward message node.";
    static constexpr auto members = Alka::members(Alka::prop<&T::senderUin>(tsType<"number | undefined">),
                                                  Alka::prop<&T::senderUid>(tsType<"string | undefined">),
                                                  Alka::prop<&T::senderName>(tsType<"string | undefined">),
                                                  Alka::prop<&T::timestamp>(tsType<"number | undefined">),
                                                  Alka::prop<&T::messageId>(tsType<"number | undefined">),
                                                  Alka::prop<&T::msgId>(tsType<"string | undefined">),
                                                  Alka::prop<&T::segments>());
};

template <>
struct Alka::Converter<CloverNT::Nt::ForwardNode> {
    static auto fromJs(ConvertCtx& cx, const v8::Local<v8::Value> value) -> Result<CloverNT::Nt::ForwardNode> {
        return CloverNT::Core::Bindings::ParseJsForwardNode(cx, value);
    }
    static auto toJs(ConvertCtx& cx, const CloverNT::Nt::ForwardNode& value) -> v8::Local<v8::Value> {
        return CloverNT::Core::Bindings::ToJsForwardNode(cx, value);
    }
};

template <>
struct Alka::Bind<CloverNT::Nt::ForwardMessageItem>
    : ReadonlyRecord<CloverNT::Nt::ForwardMessageItem, "ForwardMessageItem"> {
    static constexpr auto doc = "Unpacked message inside a merged forward chain.";
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageVasInfo> : ReadonlyRecord<CloverNT::Nt::MessageVasInfo, "MessageVasInfo"> {
    static constexpr auto doc = "Per-message sender VAS / dress-up snapshot (pendant, bubble, font, nameplate).";
};

template <>
struct Alka::Bind<CloverNT::Nt::MessageRecord> : ReadonlyRecord<CloverNT::Nt::MessageRecord, "MessageRecord"> {
    static constexpr auto doc = "Hydrated QQNT message record.";
};
