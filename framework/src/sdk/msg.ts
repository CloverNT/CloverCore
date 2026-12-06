import type { ForwardNode, MessageSegment, ChatType as NativeChatType, Peer } from "../clovernt.gen";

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

function toBigIntUin(uin: UinLike | bigint): bigint {
    return typeof uin === "bigint"
        ? uin
        : BigInt(uin);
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

function encodeForwardNodes(nodes: ReadonlyArray<ForwardNodeInput>): string {
    return stringifyWithBigInt(nodes.map(node => {
        const segs = node.segments ?? (node.content === undefined
            ? []
            : normalizeSegments(node.content));
        return {
            senderUin: node.senderUin === undefined
                ? "0"
                : String(node.senderUin),
            senderUid: node.senderUid ?? "",
            senderName: node.senderName ?? "",
            timestamp: node.timestamp === undefined
                ? "0"
                : String(node.timestamp),
            messageId: node.messageId ?? 0,
            msgId: node.msgId ?? "",
            segments: segs,
        };
    }));
}

export const seg = {
    text(text: string): MessageSegment {
        return { type: "text", text };
    },
    at(uin: UinLike | bigint, name?: string, uid?: string): MessageSegment {
        return {
            type: "at",
            uin: toBigIntUin(uin),
            name,
            uid,
        };
    },
    atAll(): MessageSegment {
        return { type: "atAll", text: "@全体成员" };
    },
    face(id: number, options?: { name?: string; isLarge?: boolean }): MessageSegment {
        return {
            type: "face",
            id: String(id),
            name: options?.name,
            subType: options?.isLarge ? 1 : undefined,
        };
    },
    marketFace(emojiId: string, emojiPackageId: number, key: string, summary?: string): MessageSegment {
        return {
            type: "marketFace",
            id: emojiId,
            width: emojiPackageId,
            md5: key,
            summary,
        };
    },
    reply(messageIdOrMsgId: number | string, msgSeq?: number | bigint): MessageSegment {
        return {
            type: "reply",
            id: String(messageIdOrMsgId),
            size: msgSeq === undefined
                ? undefined
                : BigInt(msgSeq),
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
    record(file: string, duration?: number): MessageSegment {
        return { type: "record", file, duration };
    },
    video(file: string, options?: { thumb?: string; duration?: number }): MessageSegment {
        return {
            type: "video",
            file,
            duration: options?.duration,
            extra: options?.thumb
                ? { thumb: options.thumb }
                : undefined,
        };
    },
    file(file: string, name?: string): MessageSegment {
        return { type: "file", file, name };
    },
    json(data: string | Record<string, unknown>): MessageSegment {
        return {
            type: "json",
            text: typeof data === "string"
                ? data
                : stringifyWithBigInt(data),
        };
    },
    xml(data: string, serviceId = 60): MessageSegment {
        return { type: "xml", text: data, subType: serviceId };
    },
    markdown(content: string): MessageSegment {
        return { type: "markdown", text: content };
    },
    forward(
        nodesOrResId: ReadonlyArray<ForwardNodeInput> | string,
        options?: { prompt?: string; summary?: string; source?: string },
    ): MessageSegment {
        if (typeof nodesOrResId === "string") {
            return {
                type: "forward",
                id: nodesOrResId,
                text: options?.prompt,
                summary: options?.summary,
            };
        }
        return {
            type: "forward",
            text: options?.prompt ?? "[聊天记录]",
            summary: options?.summary,
            extra: {
                nodesJson: encodeForwardNodes(nodesOrResId),
                ...options?.source
                    ? { source: options.source }
                    : {},
            },
        };
    },
    dice(value?: number): MessageSegment {
        return {
            type: "dice",
            id: value === undefined
                ? undefined
                : String(value),
            duration: value,
        };
    },
    rps(value?: number): MessageSegment {
        return {
            type: "rps",
            id: value === undefined
                ? undefined
                : String(value),
            duration: value,
        };
    },
    poke(pokeType = 1, pokeId = 0, strength = 0): MessageSegment {
        return {
            type: "poke",
            width: pokeType,
            height: pokeId,
            duration: strength,
        };
    },
    location(lat: number, lon: number, title?: string, address?: string): MessageSegment {
        return {
            type: "location",
            name: title,
            summary: address,
            extra: {
                lat: String(lat),
                lon: String(lon),
            },
        };
    },
    music(
        platform: "qq" | "163" | "xm" | "custom" | string & {},
        options: { id?: string; url?: string; audio?: string; title?: string; content?: string; image?: string },
    ): MessageSegment {
        const extra: Record<string, string> = { platform };
        if (options.audio)
            extra.audio = options.audio;
        if (options.content)
            extra.content = options.content;
        if (options.image)
            extra.image = options.image;
        return {
            type: "music",
            id: options.id,
            url: options.url,
            name: options.title,
            extra,
        };
    },
    contact(contactType: "qq" | "group", id: UinLike | bigint, title?: string): MessageSegment {
        return {
            type: "contact",
            uin: toBigIntUin(id),
            name: title,
            extra: { contactType },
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

    record(file: string, duration?: number): this {
        this.#segments.push(seg.record(file, duration));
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
