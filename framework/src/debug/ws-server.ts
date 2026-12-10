import type { IncomingMessage } from "node:http";
import type { Duplex } from "node:stream";
import { Buffer } from "node:buffer";
import { createHash, timingSafeEqual } from "node:crypto";
import { createServer, type Server } from "node:http";

const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
const MAX_PAYLOAD_BYTES = 4 * 1024 * 1024;
const MAX_BACKPRESSURE_BYTES = 8 * 1024 * 1024;
const DEFAULT_MAX_CLIENTS = 16;
const HEARTBEAT_INTERVAL_MS = 30_000;

export const WsOpcode = {
    Continuation: 0x0,
    Text: 0x1,
    Binary: 0x2,
    Close: 0x8,
    Ping: 0x9,
    Pong: 0xA,
} as const;

export interface WsConnection {
    readonly id: number;
    readonly remoteAddress: string;
    readonly open: boolean;
    sendText: (text: string) => boolean;
    sendJson: (payload: unknown) => boolean;
    close: (code?: number, reason?: string) => void;
    onMessage: (listener: (text: string) => void) => void;
    onClose: (listener: (code: number, reason: string) => void) => void;
}

export interface WsServerOptions {
    host: string;
    port: number;
    token: string;
    maxClients?: number;
    heartbeatIntervalMs?: number;
    onConnection: (conn: WsConnection) => void;
    onClientCountChange?: (count: number) => void;
}

function constantTimeTokenMatch(expected: string, actual: string): boolean {
    const expectedBuf = Buffer.from(expected, "utf8");
    const actualBuf = Buffer.from(actual, "utf8");
    if (expectedBuf.length !== actualBuf.length || expectedBuf.length === 0) {
        return false;
    }
    return timingSafeEqual(expectedBuf, actualBuf);
}

function extractRequestToken(req: IncomingMessage): string | null {
    const auth = req.headers.authorization;
    if (typeof auth === "string") {
        const match = /^Bearer\s+(\S+)$/i.exec(auth.trim());
        if (match) {
            return match[1];
        }
    }
    if (typeof req.url === "string") {
        try {
            const parsed = new URL(req.url, "http://localhost");
            const queryToken = parsed.searchParams.get("token");
            if (queryToken) {
                return queryToken;
            }
        }
        catch {
            return null;
        }
    }
    return null;
}

function isAllowedOrigin(originHeader: string | string[] | undefined): boolean {
    if (originHeader === undefined) {
        return true;
    }
    const origin = Array.isArray(originHeader)
        ? originHeader[0]
        : originHeader;
    if (!origin || origin.trim().length === 0) {
        return true;
    }
    // Reject browser web origins to prevent local CSRF / DNS-rebinding attacks; allow QQ app origin only.
    return origin === "app://.";
}

function writeHttpRejection(socket: Duplex, statusCode: number, statusText: string, message: string): void {
    const body = `${message}\n`;
    const response = [
        `HTTP/1.1 ${statusCode} ${statusText}`,
        "Content-Type: text/plain; charset=utf-8",
        `Content-Length: ${Buffer.byteLength(body)}`,
        "Connection: close",
        "",
        body,
    ].join("\r\n");
    try {
        socket.end(response);
    }
    catch {
        socket.destroy();
    }
}

export function encodeWsFrame(opcode: number, payload: Buffer): Buffer {
    const len = payload.length;
    let headerLen = 2;
    if (len >= 126 && len <= 65535) {
        headerLen = 4;
    }
    else if (len > 65535) {
        headerLen = 10;
    }
    const frame = Buffer.allocUnsafe(headerLen + len);
    frame[0] = 0x80 | opcode & 0x0F;
    if (len < 126) {
        frame[1] = len;
    }
    else if (len <= 65535) {
        frame[1] = 126;
        frame.writeUInt16BE(len, 2);
    }
    else {
        frame[1] = 127;
        frame.writeBigUInt64BE(BigInt(len), 2);
    }
    payload.copy(frame, headerLen);
    return frame;
}

class WsClientConnection implements WsConnection {
    readonly id: number;
    readonly remoteAddress: string;
    alive = true;

    private readonly socket: Duplex;
    private readonly onClosedInternal: () => void;
    private readonly closeListeners = new Set<(code: number, reason: string) => void>();
    private messageListener: ((text: string) => void) | undefined;
    private closed = false;
    private closeSent = false;
    private rxBuffer: Buffer = Buffer.alloc(0);
    private fragmentOpcode: number | null = null;
    private fragmentChunks: Buffer[] = [];
    private fragmentBytes = 0;

    constructor(id: number, socket: Duplex, remoteAddress: string, initialHead: Buffer, onClosedInternal: () => void) {
        this.id = id;
        this.socket = socket;
        this.remoteAddress = remoteAddress;
        this.onClosedInternal = onClosedInternal;

        socket.on("data", (chunk: Buffer) => this.handleData(chunk));
        socket.on("error", () => this.finalizeClose(1006, "socket error"));
        socket.on("close", () => this.finalizeClose(1006, "socket closed"));
        socket.on("end", () => this.finalizeClose(1006, "socket ended"));

        if (initialHead.length > 0) {
            this.handleData(initialHead);
        }
    }

    get open(): boolean {
        return !this.closed && !this.socket.destroyed;
    }

    onMessage(listener: (text: string) => void): void {
        this.messageListener = listener;
    }

    onClose(listener: (code: number, reason: string) => void): void {
        this.closeListeners.add(listener);
    }

    sendText(text: string): boolean {
        if (!this.open) {
            return false;
        }
        if (this.socket.writableLength > MAX_BACKPRESSURE_BYTES) {
            this.close(1008, "client too slow");
            return false;
        }
        try {
            this.socket.write(encodeWsFrame(WsOpcode.Text, Buffer.from(text, "utf8")));
            return true;
        }
        catch {
            this.finalizeClose(1006, "write failed");
            return false;
        }
    }

    sendJson(payload: unknown): boolean {
        return this.sendText(JSON.stringify(payload));
    }

    sendPing(): void {
        if (!this.open) {
            return;
        }
        try {
            this.socket.write(encodeWsFrame(WsOpcode.Ping, Buffer.alloc(0)));
        }
        catch {
            this.finalizeClose(1006, "ping failed");
        }
    }

    close(code = 1000, reason = ""): void {
        if (this.closed) {
            return;
        }
        if (!this.closeSent && !this.socket.destroyed) {
            this.closeSent = true;
            const reasonBuf = Buffer.from(reason, "utf8").subarray(0, 123);
            const payload = Buffer.allocUnsafe(2 + reasonBuf.length);
            payload.writeUInt16BE(code, 0);
            reasonBuf.copy(payload, 2);
            try {
                this.socket.end(encodeWsFrame(WsOpcode.Close, payload));
            }
            catch {
                this.socket.destroy();
            }
        }
        this.finalizeClose(code, reason);
    }

    private finalizeClose(code: number, reason: string): void {
        if (this.closed) {
            return;
        }
        this.closed = true;
        this.rxBuffer = Buffer.alloc(0);
        this.fragmentChunks = [];
        this.fragmentOpcode = null;
        this.fragmentBytes = 0;
        if (!this.socket.destroyed) {
            this.socket.destroy();
        }
        this.onClosedInternal();
        for (const listener of [...this.closeListeners]) {
            try {
                listener(code, reason);
            }
            catch {
                // Ignore listener errors during teardown.
            }
        }
        this.closeListeners.clear();
    }

    private handleData(chunk: Buffer): void {
        if (this.closed || chunk.length === 0) {
            return;
        }
        this.rxBuffer = this.rxBuffer.length === 0
            ? chunk
            : Buffer.concat([this.rxBuffer, chunk]);

        while (!this.closed && this.rxBuffer.length >= 2) {
            const first = this.rxBuffer[0];
            const second = this.rxBuffer[1];
            const fin = (first & 0x80) !== 0;
            const rsv = first & 0x70;
            const opcode = first & 0x0F;
            const masked = (second & 0x80) !== 0;
            let payloadLen = second & 0x7F;
            let offset = 2;

            if (rsv !== 0) {
                this.close(1002, "unsupported RSV bits");
                return;
            }
            if (!masked) {
                // RFC 6455 section 5.1: all frames from client to server MUST be masked.
                this.close(1002, "client frames must be masked");
                return;
            }

            if (payloadLen === 126) {
                if (this.rxBuffer.length < offset + 2) {
                    return;
                }
                payloadLen = this.rxBuffer.readUInt16BE(offset);
                offset += 2;
            }
            else if (payloadLen === 127) {
                if (this.rxBuffer.length < offset + 8) {
                    return;
                }
                const bigLen = this.rxBuffer.readBigUInt64BE(offset);
                if (bigLen > BigInt(MAX_PAYLOAD_BYTES)) {
                    this.close(1009, "message too big");
                    return;
                }
                payloadLen = Number(bigLen);
                offset += 8;
            }

            if (payloadLen > MAX_PAYLOAD_BYTES) {
                this.close(1009, "message too big");
                return;
            }
            const isControl = (opcode & 0x08) !== 0;
            if (isControl && (!fin || payloadLen > 125)) {
                this.close(1002, "invalid control frame");
                return;
            }

            const totalLen = offset + 4 + payloadLen;
            if (this.rxBuffer.length < totalLen) {
                return;
            }

            const maskKey = this.rxBuffer.subarray(offset, offset + 4);
            const rawPayload = this.rxBuffer.subarray(offset + 4, totalLen);
            const payload = Buffer.allocUnsafe(payloadLen);
            for (let i = 0; i < payloadLen; i++) {
                payload[i] = rawPayload[i] ^ maskKey[i & 3];
            }
            this.rxBuffer = this.rxBuffer.subarray(totalLen);

            this.alive = true;
            this.dispatchFrame(fin, opcode, payload);
        }
    }

    private dispatchFrame(fin: boolean, opcode: number, payload: Buffer): void {
        if (opcode === WsOpcode.Ping) {
            if (this.open) {
                try {
                    this.socket.write(encodeWsFrame(WsOpcode.Pong, payload));
                }
                catch {
                    this.finalizeClose(1006, "pong failed");
                }
            }
            return;
        }
        if (opcode === WsOpcode.Pong) {
            this.alive = true;
            return;
        }
        if (opcode === WsOpcode.Close) {
            const code = payload.length >= 2
                ? payload.readUInt16BE(0)
                : 1000;
            const reason = payload.length > 2
                ? payload.subarray(2).toString("utf8")
                : "";
            this.close(code, reason);
            return;
        }
        if (opcode === WsOpcode.Binary) {
            this.close(1003, "binary messages are not supported");
            return;
        }

        if (opcode === WsOpcode.Text) {
            if (this.fragmentOpcode !== null) {
                this.close(1002, "unexpected data frame during fragmented message");
                return;
            }
            if (fin) {
                this.messageListener?.(payload.toString("utf8"));
                return;
            }
            this.fragmentOpcode = WsOpcode.Text;
            this.fragmentChunks = [payload];
            this.fragmentBytes = payload.length;
            return;
        }

        if (opcode === WsOpcode.Continuation) {
            if (this.fragmentOpcode === null) {
                this.close(1002, "unexpected continuation frame");
                return;
            }
            this.fragmentBytes += payload.length;
            if (this.fragmentBytes > MAX_PAYLOAD_BYTES) {
                this.close(1009, "fragmented message too big");
                return;
            }
            this.fragmentChunks.push(payload);
            if (fin) {
                const combined = Buffer.concat(this.fragmentChunks, this.fragmentBytes);
                this.fragmentOpcode = null;
                this.fragmentChunks = [];
                this.fragmentBytes = 0;
                this.messageListener?.(combined.toString("utf8"));
            }
            return;
        }

        this.close(1002, `unsupported opcode 0x${opcode.toString(16)}`);
    }
}

export class RemoteWsServer {
    private readonly options: WsServerOptions;
    private readonly clients = new Set<WsClientConnection>();
    private server: Server | undefined;
    private heartbeat: ReturnType<typeof setInterval> | undefined;
    private nextClientId = 1;
    private listeningHost: string | undefined;
    private listeningPort: number | undefined;

    constructor(options: WsServerOptions) {
        this.options = options;
    }

    get clientCount(): number {
        return this.clients.size;
    }

    get address(): { host: string; port: number } | undefined {
        if (!this.listeningHost || !this.listeningPort) {
            return undefined;
        }
        return { host: this.listeningHost, port: this.listeningPort };
    }

    async start(): Promise<{ host: string; port: number }> {
        if (this.server) {
            return this.address!;
        }
        const server = createServer((_req, res) => {
            res.statusCode = 426;
            res.setHeader("Content-Type", "text/plain; charset=utf-8");
            res.setHeader("Upgrade", "websocket");
            res.end("Upgrade Required\n");
        });
        server.on("upgrade", (req, socket, head) => this.handleUpgrade(req, socket, head));

        await new Promise<void>((resolve, reject) => {
            function onError(error: Error): void {
                server.off("listening", onListening);
                reject(error);
            }
            function onListening(): void {
                server.off("error", onError);
                resolve();
            }
            server.once("error", onError);
            server.once("listening", onListening);
            server.listen(this.options.port, this.options.host);
        });

        // Do not keep a headless process alive solely because of the debug HTTP listener/timer.
        server.unref();
        this.server = server;
        const addr = server.address();
        if (addr && typeof addr === "object") {
            this.listeningHost = addr.address;
            this.listeningPort = addr.port;
        }
        else {
            this.listeningHost = this.options.host;
            this.listeningPort = this.options.port;
        }

        const intervalMs = this.options.heartbeatIntervalMs ?? HEARTBEAT_INTERVAL_MS;
        if (intervalMs > 0) {
            this.heartbeat = setInterval(() => {
                for (const client of [...this.clients]) {
                    if (!client.alive) {
                        client.close(1001, "heartbeat timeout");
                        continue;
                    }
                    client.alive = false;
                    client.sendPing();
                }
            }, intervalMs);
            this.heartbeat.unref();
        }

        return this.address!;
    }

    disconnectAll(code = 1001, reason = "disconnected by host"): number {
        const count = this.clients.size;
        for (const client of [...this.clients]) {
            client.close(code, reason);
        }
        return count;
    }

    async stop(): Promise<void> {
        if (this.heartbeat) {
            clearInterval(this.heartbeat);
            this.heartbeat = undefined;
        }
        this.disconnectAll(1001, "server shutting down");
        const server = this.server;
        this.server = undefined;
        this.listeningHost = undefined;
        this.listeningPort = undefined;
        if (!server) {
            return;
        }
        await new Promise<void>(resolve => {
            server.close(() => resolve());
        });
    }

    private handleUpgrade(req: IncomingMessage, socket: Duplex, head: Buffer): void {
        const upgrade = req.headers.upgrade?.toLowerCase();
        const version = req.headers["sec-websocket-version"];
        const key = req.headers["sec-websocket-key"];

        if (upgrade !== "websocket" || version !== "13" || typeof key !== "string" || key.trim().length === 0) {
            writeHttpRejection(socket, 400, "Bad Request", "Invalid WebSocket upgrade request");
            return;
        }
        if (!isAllowedOrigin(req.headers.origin)) {
            writeHttpRejection(socket, 403, "Forbidden", "Origin not allowed");
            return;
        }
        const suppliedToken = extractRequestToken(req);
        if (!suppliedToken || !constantTimeTokenMatch(this.options.token, suppliedToken)) {
            writeHttpRejection(socket, 401, "Unauthorized", "Invalid or missing debug token");
            return;
        }
        const maxClients = this.options.maxClients ?? DEFAULT_MAX_CLIENTS;
        if (this.clients.size >= maxClients) {
            writeHttpRejection(socket, 503, "Service Unavailable", "Too many debug clients connected");
            return;
        }

        const acceptKey = createHash("sha1").update(key.trim() + WS_GUID).digest("base64");
        const response = [
            "HTTP/1.1 101 Switching Protocols",
            "Upgrade: websocket",
            "Connection: Upgrade",
            `Sec-WebSocket-Accept: ${acceptKey}`,
            "",
            "",
        ].join("\r\n");

        socket.write(response);
        const remoteAddress = req.socket?.remoteAddress ?? "unknown";
        const client = new WsClientConnection(
            this.nextClientId++,
            socket,
            remoteAddress,
            head,
            () => {
                if (this.clients.delete(client)) {
                    this.options.onClientCountChange?.(this.clients.size);
                }
            },
        );
        this.clients.add(client);
        this.options.onClientCountChange?.(this.clients.size);
        this.options.onConnection(client);
    }
}
