import type { ForwardNode, MessageSegment, ChatType as NativeChatType, Peer } from "./clovernt.gen";

export type { ForwardNode, MessageSegment, Peer };

export const ChatType = {
    Private: 1,
    Group: 2,
    Temp: 100,
} as const satisfies Record<keyof typeof NativeChatType, NativeChatType>;

export type ChatTypeValue = (typeof ChatType)[keyof typeof ChatType];

export type UinLike = number | string;

export interface PeerInput {
    chatType: ChatTypeValue | number;
    peerUid: string;
    guildId?: string;
}

export interface ForwardNodeInput {
    senderUin?: number | bigint;
    senderUid?: string;
    senderName?: string;
    timestamp?: number | bigint;
    messageId?: number;
    msgId?: string;
    segments?: MessageSegment[];
    content?: Sendable;
}

export type Sendable =
    | string
    | MessageSegment
    | ReadonlyArray<MessageSegment>
    | { build: () => MessageSegment[] };

export const Peers = {
    private(peerUid: string): Peer {
        return { chatType: ChatType.Private, peerUid, guildId: undefined };
    },
    group(groupId: UinLike): Peer {
        return {
            chatType: ChatType.Group,
            peerUid: String(groupId),
            guildId: undefined,
        };
    },
    temp(peerUid: string, guildId?: string): Peer {
        return { chatType: ChatType.Temp, peerUid, guildId };
    },
} as const;

function toNumberUin(uin: UinLike | bigint): number {
    return typeof uin === "number"
        ? uin
        : Number(uin);
}

function isSegmentArray(input: Sendable): input is ReadonlyArray<MessageSegment> {
    return Array.isArray(input);
}

function isSegmentBuilder(input: Sendable): input is { build: () => MessageSegment[] } {
    return typeof (input as { build?: unknown }).build === "function";
}

function normalizeSegments(input: Sendable): MessageSegment[] {
    if (typeof input === "string") {
        return [
            { type: "text", text: input },
        ];
    }
    if (isSegmentArray(input)) {
        return [...input];
    }
    if (isSegmentBuilder(input)) {
        return input.build();
    }
    return [input];
}

function stringifyWithBigInt(value: unknown): string {
    return JSON.stringify(value, (_k: string, v: unknown): unknown => typeof v === "bigint"
        ? v.toString()
        : v);
}

function normalizeForwardNodes(nodes: ReadonlyArray<ForwardNodeInput>): ForwardNode[] {
    return nodes.map(node => ({
        senderUin: node.senderUin === undefined
            ? undefined
            : Number(node.senderUin),
        senderUid: node.senderUid,
        senderName: node.senderName,
        timestamp: node.timestamp === undefined
            ? undefined
            : Number(node.timestamp),
        messageId: node.messageId,
        msgId: node.msgId,
        segments: node.segments ?? (node.content === undefined
            ? []
            : normalizeSegments(node.content)),
    }));
}

export const seg = {
    text(text: string): MessageSegment {
        return { type: "text", text };
    },
    at(uin: UinLike | bigint, name?: string, uid?: string): MessageSegment {
        return {
            type: "at",
            uin: toNumberUin(uin),
            name,
            uid,
        };
    },
    atAll(): MessageSegment {
        return { type: "atAll" };
    },
    face(id: number, options?: { name?: string; isLarge?: boolean }): MessageSegment {
        return {
            type: "face",
            id,
            name: options?.name,
            isLarge: options?.isLarge,
        };
    },
    marketFace(emojiId: string, emojiPackageId: number, key: string, summary?: string): MessageSegment {
        return {
            type: "marketFace",
            emojiId,
            emojiPackageId,
            key,
            summary,
        };
    },
    reply(messageIdOrMsgId: number | string, msgSeq?: number | bigint): MessageSegment {
        const seq = msgSeq === undefined
            ? undefined
            : Number(msgSeq);
        if (typeof messageIdOrMsgId === "number") {
            return {
                type: "reply",
                messageId: messageIdOrMsgId,
                msgSeq: seq,
            };
        }
        return {
            type: "reply",
            msgId: messageIdOrMsgId,
            msgSeq: seq,
        };
    },
    image(file: string, options?: { summary?: string; subType?: number; url?: string; md5?: string }): MessageSegment {
        return {
            type: "image",
            file,
            summary: options?.summary,
            subType: options?.subType,
            url: options?.url,
            md5: options?.md5,
        };
    },
    voice(file: string, duration?: number): MessageSegment {
        return { type: "voice", file, duration };
    },
    video(file: string, options?: { thumb?: string; duration?: number }): MessageSegment {
        return {
            type: "video",
            file,
            thumb: options?.thumb,
            duration: options?.duration,
        };
    },
    file(file: string, name?: string): MessageSegment {
        return { type: "file", file, name };
    },
    json(data: string | Record<string, unknown>): MessageSegment {
        return {
            type: "json",
            data: typeof data === "string"
                ? data
                : stringifyWithBigInt(data),
        };
    },
    xml(data: string, serviceId = 60): MessageSegment {
        return { type: "xml", data, serviceId };
    },
    markdown(content: string): MessageSegment {
        return { type: "markdown", content };
    },
    forward(
        nodesOrResId: ReadonlyArray<ForwardNodeInput> | string,
        options?: { prompt?: string; summary?: string; source?: string },
    ): MessageSegment {
        if (typeof nodesOrResId === "string") {
            return {
                type: "forward",
                resId: nodesOrResId,
                prompt: options?.prompt,
                summary: options?.summary,
                source: options?.source,
            };
        }
        return {
            type: "forward",
            prompt: options?.prompt ?? "[聊天记录]",
            summary: options?.summary,
            source: options?.source,
            nodes: normalizeForwardNodes(nodesOrResId),
        };
    },
    dice(value?: number): MessageSegment {
        return {
            type: "dice",
            value,
        };
    },
    rps(value?: number): MessageSegment {
        return {
            type: "rps",
            value,
        };
    },
    poke(pokeType = 1, pokeId = 0, strength = 0): MessageSegment {
        return {
            type: "poke",
            pokeType,
            pokeId,
            strength,
        };
    },
    location(lat: number, lon: number, title?: string, address?: string): MessageSegment {
        return {
            type: "location",
            lat,
            lon,
            title,
            address,
        };
    },
    music(
        platform: "qq" | "163" | "xm" | "custom" | string & {},
        options: { id?: string; url?: string; audio?: string; title?: string; content?: string; image?: string },
    ): MessageSegment {
        return {
            type: "music",
            platform,
            id: options.id,
            url: options.url,
            audio: options.audio,
            title: options.title,
            content: options.content,
            image: options.image,
        };
    },
    contact(contactType: "qq" | "group", id: UinLike | bigint, title?: string): MessageSegment {
        return {
            type: "contact",
            contactType,
            id: toNumberUin(id),
            title,
        };
    },
} as const;

export class MessageBuilder {
    readonly #segments: MessageSegment[] = [];

    get length(): number {
        return this.#segments.length;
    }

    get segments(): ReadonlyArray<MessageSegment> {
        return this.#segments;
    }

    add(segment: Sendable): this {
        this.#segments.push(...normalizeSegments(segment));
        return this;
    }

    text(text: string): this {
        this.#segments.push(seg.text(text));
        return this;
    }

    at(uin: UinLike | bigint, name?: string, uid?: string): this {
        this.#segments.push(seg.at(uin, name, uid));
        return this;
    }

    atAll(): this {
        this.#segments.push(seg.atAll());
        return this;
    }

    face(id: number, options?: { name?: string; isLarge?: boolean }): this {
        this.#segments.push(seg.face(id, options));
        return this;
    }

    marketFace(emojiId: string, emojiPackageId: number, key: string, summary?: string): this {
        this.#segments.push(seg.marketFace(emojiId, emojiPackageId, key, summary));
        return this;
    }

    reply(messageIdOrMsgId: number | string, msgSeq?: number | bigint): this {
        this.#segments.push(seg.reply(messageIdOrMsgId, msgSeq));
        return this;
    }

    image(file: string, options?: { summary?: string; subType?: number; url?: string; md5?: string }): this {
        this.#segments.push(seg.image(file, options));
        return this;
    }

    voice(file: string, duration?: number): this {
        this.#segments.push(seg.voice(file, duration));
        return this;
    }

    video(file: string, options?: { thumb?: string; duration?: number }): this {
        this.#segments.push(seg.video(file, options));
        return this;
    }

    file(file: string, name?: string): this {
        this.#segments.push(seg.file(file, name));
        return this;
    }

    json(data: string | Record<string, unknown>): this {
        this.#segments.push(seg.json(data));
        return this;
    }

    xml(data: string, serviceId = 60): this {
        this.#segments.push(seg.xml(data, serviceId));
        return this;
    }

    markdown(content: string): this {
        this.#segments.push(seg.markdown(content));
        return this;
    }

    forward(
        nodesOrResId: ReadonlyArray<ForwardNodeInput> | string,
        options?: { prompt?: string; summary?: string; source?: string },
    ): this {
        this.#segments.push(seg.forward(nodesOrResId, options));
        return this;
    }

    dice(value?: number): this {
        this.#segments.push(seg.dice(value));
        return this;
    }

    rps(value?: number): this {
        this.#segments.push(seg.rps(value));
        return this;
    }

    poke(pokeType = 1, pokeId = 0, strength = 0): this {
        this.#segments.push(seg.poke(pokeType, pokeId, strength));
        return this;
    }

    location(lat: number, lon: number, title?: string, address?: string): this {
        this.#segments.push(seg.location(lat, lon, title, address));
        return this;
    }

    music(
        platform: "qq" | "163" | "xm" | "custom" | string & {},
        options: { id?: string; url?: string; audio?: string; title?: string; content?: string; image?: string },
    ): this {
        this.#segments.push(seg.music(platform, options));
        return this;
    }

    contact(contactType: "qq" | "group", id: UinLike | bigint, title?: string): this {
        this.#segments.push(seg.contact(contactType, id, title));
        return this;
    }

    clear(): this {
        this.#segments.length = 0;
        return this;
    }

    build(): MessageSegment[] {
        return [...this.#segments];
    }
}
