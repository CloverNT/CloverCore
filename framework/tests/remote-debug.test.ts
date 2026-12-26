import type { AddressInfo, Socket } from "node:net";
import type { ActiveJsUnit, DebugBridgeNamespaceInfo, DebugLogRecord } from "../packages/main/src/binding";
import type { MessageSegment } from "../packages/protocol/src/clovernt.gen";
import type { CommandConfig } from "../packages/sdk/src/commands";
import assert from "node:assert/strict";
import { Buffer } from "node:buffer";
import { createHash, randomBytes } from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import { createRequire } from "node:module";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { bundleCjs } from "./helpers/build.ts";
import { after, before, test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);
const frameworkRoot = path.resolve(import.meta.dirname, "..");

type RemoteDebugEntry = typeof import("./entries/remote-debug.ts");

let scratch: string;
let debugMod: RemoteDebugEntry;

interface DebugBig {
    $type?: string;
    value?: string;
}

interface CyclicPayload {
    a?: number;
    big?: bigint;
    bytes?: Uint8Array;
    err?: Error;
    self?: CyclicPayload;
}

interface SerializedField {
    $type?: string;
    value?: string;
    data?: string;
    message?: string;
}

interface SerializedValue {
    big: SerializedField;
    bytes: SerializedField;
    err: SerializedField;
    self: SerializedField;
}

interface RevivedValue {
    uin: bigint;
    payload: Uint8Array;
}

interface DebugValue {
    evaluatedIn?: number;
    val?: DebugBig;
    echoed?: unknown[];
    uin?: DebugBig;
    raw?: DebugBig;
}

interface DebugResult {
    mode: string;
    hasUI: boolean;
    methods: string[];
    coreConfigDir: string;
    available: boolean;
    packetLocked: boolean;
    activeJsUnits: unknown[];
    ok: boolean;
    reloaded: number;
    updated: boolean;
    value: unknown;
    services: { self?: string[] };
    seq: number;
    pong: boolean;
    name: string;
    title: string;
    plugin: string;
    listenerCount: number;
    qualifiedName: string;
    plainText: string;
    targets: string[];
    chatMode: string;
    effectiveChatMode: string;
    chatEnabled: boolean;
}

type RpcResult = DebugResult & DebugResult[];

interface RpcReply {
    id?: number;
    method?: string;
    $pong?: string;
    params: {
        reason?: string;
        entry: { text: string };
        args: unknown[];
        batch: unknown;
    };
    result: RpcResult;
    error: { code?: number };
}

interface WsUpgrade {
    upgraded: boolean;
    client?: TestWsClient;
    statusCode?: number;
    body?: string;
}

interface Waiter {
    predicate: (msg: RpcReply) => boolean;
    resolve: (msg: RpcReply) => void;
    reject: (error: Error) => void;
    timer: NodeJS.Timeout | undefined;
}

function maskClientFrame(opcode: number, payload: Buffer | string, fin = true): Buffer {
    const data = Buffer.isBuffer(payload)
        ? payload
        : Buffer.from(payload, "utf8");
    const mask = randomBytes(4);
    const len = data.length;
    let headerLen = 2;
    if (len >= 126 && len <= 65535) {
        headerLen = 4;
    }
    else if (len > 65535) {
        headerLen = 10;
    }
    const frame = Buffer.allocUnsafe(headerLen + 4 + len);
    frame[0] = (fin ? 0x80 : 0x00) | opcode & 0x0F;
    if (len < 126) {
        frame[1] = 0x80 | len;
    }
    else if (len <= 65535) {
        frame[1] = 0x80 | 126;
        frame.writeUInt16BE(len, 2);
    }
    else {
        frame[1] = 0x80 | 127;
        frame.writeBigUInt64BE(BigInt(len), 2);
    }
    mask.copy(frame, headerLen);
    for (let i = 0; i < len; i++) {
        frame[headerLen + 4 + i] = data[i] ^ mask[i & 3];
    }
    return frame;
}

class TestWsClient {
    socket: Socket;
    rx: Buffer = Buffer.alloc(0);
    messages: RpcReply[] = [];
    waiters: Waiter[] = [];
    closed = false;
    closedPromise: Promise<void>;
    resolveClosed: () => void = () => {};

    constructor(socket: Socket, head: Buffer) {
        this.socket = socket;
        this.closedPromise = new Promise<void>(resolve => {
            this.resolveClosed = resolve;
        });

        socket.on("data", chunk => this.onData(chunk));
        socket.on("close", () => this.onClose());
        socket.on("error", () => this.onClose());
        if (head.length > 0) {
            this.onData(head);
        }
    }

    onClose() {
        if (this.closed) {
            return;
        }
        this.closed = true;
        this.resolveClosed();
        for (const w of this.waiters.splice(0)) {
            w.reject(new Error("WebSocket closed before expected message arrived"));
        }
    }

    onData(chunk: Buffer) {
        this.rx = this.rx.length === 0
            ? chunk
            : Buffer.concat([this.rx, chunk]);
        while (this.rx.length >= 2) {
            const opcode = this.rx[0] & 0x0F;
            let len = this.rx[1] & 0x7F;
            let offset = 2;
            if (len === 126) {
                if (this.rx.length < 4) {
                    return;
                }
                len = this.rx.readUInt16BE(2);
                offset = 4;
            }
            else if (len === 127) {
                if (this.rx.length < 10) {
                    return;
                }
                len = Number(this.rx.readBigUInt64BE(2));
                offset = 10;
            }
            if (this.rx.length < offset + len) {
                return;
            }
            const payload = this.rx.subarray(offset, offset + len);
            this.rx = this.rx.subarray(offset + len);

            if (opcode === 0x9) {
                this.socket.write(maskClientFrame(0xA, payload));
            }
            else if (opcode === 0x8) {
                this.socket.end();
                this.onClose();
            }
            else if (opcode === 0x1 || opcode === 0xA) {
                const pong = {
                    $pong: payload.toString("utf8"),
                } as unknown as RpcReply;
                const msg = opcode === 0xA
                    ? pong
                    : JSON.parse(payload.toString("utf8")) as RpcReply;
                this.deliver(msg);
            }
        }
    }

    deliver(msg: RpcReply) {
        const idx = this.waiters.findIndex(w => w.predicate(msg));
        if (idx >= 0) {
            const [waiter] = this.waiters.splice(idx, 1);
            clearTimeout(waiter.timer);
            waiter.resolve(msg);
            return;
        }
        this.messages.push(msg);
    }

    sendRaw(buffer: Buffer) {
        this.socket.write(buffer);
    }

    sendJson(obj: unknown) {
        this.socket.write(maskClientFrame(0x1, JSON.stringify(obj)));
    }

    async waitFor(predicate: (msg: RpcReply) => boolean, timeoutMs = 3000): Promise<RpcReply> {
        const existingIdx = this.messages.findIndex(predicate);
        if (existingIdx >= 0) {
            const [msg] = this.messages.splice(existingIdx, 1);
            return msg;
        }
        return new Promise<RpcReply>((resolve, reject) => {
            const entry: Waiter = {
                predicate,
                resolve,
                reject,
                timer: undefined,
            };
            entry.timer = setTimeout(() => {
                const idx = this.waiters.indexOf(entry);
                if (idx >= 0) {
                    this.waiters.splice(idx, 1);
                }
                reject(new Error("Timed out waiting for WS message"));
            }, timeoutMs);
            this.waiters.push(entry);
        });
    }

    async rpc(method: string, params?: unknown): Promise<RpcReply> {
        const id = Math.floor(Math.random() * 1e9);
        this.sendJson({
            jsonrpc: "2.0",
            id,
            method,
            ...params === undefined
                ? {}
                : { params },
        });
        return this.waitFor(msg => msg.id === id);
    }

    async close(): Promise<void> {
        if (!this.closed) {
            this.socket.write(maskClientFrame(0x8, Buffer.alloc(0)));
            this.socket.end();
        }
        return this.closedPromise;
    }
}

async function connectWs({ host = "127.0.0.1", port, path: reqPath = "/", headers = {} }: {
    host?: string;
    port: number;
    path?: string;
    headers?: Record<string, string>;
}): Promise<WsUpgrade> {
    return new Promise<WsUpgrade>((resolve, reject) => {
        const key = randomBytes(16).toString("base64");
        const req = http.request({
            host,
            port,
            path: reqPath,
            headers: {
                Connection: "Upgrade",
                Upgrade: "websocket",
                "Sec-WebSocket-Version": "13",
                "Sec-WebSocket-Key": key,
                ...headers,
            },
        });
        req.on("upgrade", (res, socket, head) => {
            const expected = createHash("sha1")
                .update(`${key}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
                .digest("base64");
            assert.equal(res.headers["sec-websocket-accept"], expected);
            resolve({
                upgraded: true,
                client: new TestWsClient(socket, head),
            });
        });
        req.on("response", res => {
            let body = "";
            res.on("data", (chunk: Buffer) => body += chunk.toString("utf8"));
            res.on("end", () => resolve({ upgraded: false, statusCode: res.statusCode, body }));
        });
        req.on("error", reject);
        req.end();
    });
}

function createMockRuntime(mode: "desktop" | "headless" = "desktop") {
    const tmpRoot = fs.mkdtempSync(path.join(scratch, `rt-${mode}-`));
    const coreDir = path.join(tmpRoot, "plugins", "CloverCore");
    const pluginsDir = path.join(tmpRoot, "plugins");
    const coreConfigDir = path.join(tmpRoot, "config", "CloverCore");
    const coreDataDir = path.join(tmpRoot, "data", "CloverCore");
    fs.mkdirSync(coreDir, { recursive: true });
    fs.mkdirSync(path.join(pluginsDir, "DemoPlugin"), { recursive: true });
    fs.writeFileSync(
        path.join(pluginsDir, "DemoPlugin", "clover.json"),
        JSON.stringify({
            name: "DemoPlugin",
            type: "cloverjs",
            entry: "main.js",
            rendererEntry: "renderer.js",
        }),
    );

    const logRecords = [
        {
            seq: 1,
            timestampMs: 1000,
            time: "00:00:01.000",
            level: 1,
            levelName: "INF",
            title: "CloverCore",
            text: "boot ok",
        },
        {
            seq: 2,
            timestampMs: 1001,
            time: "00:00:01.001",
            level: 3,
            levelName: "ERR",
            title: "DemoPlugin",
            text: "boom",
        },
    ];
    let logSink: ((entry: DebugLogRecord) => void) | null = null;
    const loggerLevels = new Map<string, number>([
        ["CloverCore", 1],
        ["DemoPlugin", 1],
    ]);
    const eventListeners = new Map<number, { topic: string; cb: (...args: unknown[]) => void }>();
    let nextEventSubId = 1;
    let bridgeStreamSink: ((subId: number, batch: unknown[]) => void) | null = null;
    const bridgeSubs = new Map<number, { plugin: string; name: string }>();
    let nextBridgeSubId = 1;
    let packetLocked = false;
    let commandConfig: CommandConfig = {
        chatMode: "auto",
        prefixes: ["/"],
        triggerOnMention: true,
        allowSelfMessages: true,
        botAdmins: [],
        enableBuiltinHelp: true,
        quoteReplyInGroup: true,
        quoteReplyInPrivate: false,
        replyOnError: {
            parseError: true,
            permissionDenied: true,
            unknownCommand: false,
            conflict: true,
        },
        caseSensitive: false,
    };
    const resolveEffectiveChatMode = (): "off" | "selfOnly" | "all" => {
        if (commandConfig.chatMode === "auto") {
            return mode === "headless"
                ? "all"
                : "off";
        }
        return commandConfig.chatMode;
    };
    const reloadedCalls: unknown[] = [];
    const pluginActionCalls: unknown[][] = [];

    const binding = {
        version: "0.0.0-test",
        loaderVersion: "1.0.0-test",
        qqVersion: "9.9.35-test",
        coreDir,
        pluginsDir,
        configDir: path.join(tmpRoot, "config"),
        dataDir: path.join(tmpRoot, "data"),
        coreConfigDir,
        coreDataDir,
        pluginManager: {
            list: () => [],
            load: () => true,
            unload: () => true,
            reload: () => true,
            enable: () => true,
            disable: () => true,
            isDisabled: () => false,
            registerLoader: () => true,
            unregisterLoader: () => true,
            scan: () => [
                {
                    name: "cloverjs:DemoPlugin",
                    type: "cloverjs",
                    version: "1.2.3",
                    author: "Tester",
                    description: "Demo",
                    passive: false,
                    loaded: true,
                    disabled: false,
                    unloadable: true,
                    builtin: false,
                },
            ],
            loadWithResult: (name: string) => {
                pluginActionCalls.push(["load", name]);
                return { ok: true, count: 1 };
            },
            unloadWithResult: (name: string) => {
                pluginActionCalls.push(["unload", name]);
                return { ok: true, count: 1 };
            },
            reloadWithResult: (name: string) => {
                pluginActionCalls.push(["reload", name]);
                return { ok: true, count: 1 };
            },
            enableWithResult: (name: string) => {
                pluginActionCalls.push(["enable", name]);
                return { ok: true, count: 1 };
            },
            disableWithResult: (name: string) => {
                pluginActionCalls.push(["disable", name]);
                return { ok: true, count: 1 };
            },
            rescanWithResult: () => {
                pluginActionCalls.push(["rescan"]);
                return { ok: true, count: 2 };
            },
        },
        getGuardLocked: () => packetLocked ? 3 : 0,
        setGuardLocked: async () => ({ status: 0, lockedMask: 0 }),
        bridgeInvoke: async (plugin: string, name: string, args: unknown[]) => ({
            echoed: [plugin, name, ...args],
        }),
        bridgeInvokeWire: async () => new Uint8Array([1, 2]),
        bridgeSubscribe: (plugin: string, name: string) => {
            const id = nextBridgeSubId++;
            bridgeSubs.set(id, { plugin, name });
            return id;
        },
        bridgeUnsubscribe: (id: number) => bridgeSubs.delete(id),
        setBridgeStreamSink: (sink: ((subId: number, batch: unknown[]) => void) | null) => {
            bridgeStreamSink = sink;
        },
        bridgeGet: (plugin: string, name: string) => ({ plugin, name, val: 42n }),
        inspectBridge: (): DebugBridgeNamespaceInfo[] => [
            {
                plugin: "DemoPlugin",
                exposed: [
                    { name: "state", ownerKey: "DemoPlugin", visibility: "public" },
                ],
                rpcs: [
                    {
                        name: "ping",
                        ownerKey: "DemoPlugin",
                        visibility: "public",
                        exposure: "main",
                        execution: "inline",
                        supportsWire: false,
                    },
                ],
                streams: [
                    {
                        name: "ticks",
                        ownerKey: "DemoPlugin",
                        visibility: "public",
                        exposure: "main",
                        capacity: 64,
                        maxBatchSize: 8,
                        overflow: "dropOldest",
                        subscriberCount: bridgeSubs.size,
                    },
                ],
                sharedMemories: [],
            },
        ],
        inspectEvents: () => [
            {
                topic: "demo:ping",
                listenerCount: [
                    ...eventListeners.values(),
                ].filter(e => e.topic === "demo:ping").length,
            },
        ],
        setLogSink: (sink: ((entry: DebugLogRecord) => void) | null) => {
            logSink = sink;
        },
        getRecentLogs: (limit?: number) => limit === undefined
            ? logRecords
            : logRecords.slice(-limit),
        listLoggers: () => [
            ...loggerLevels.entries(),
        ].map(([title, minLevel]) => ({
            title,
            minLevel,
            minLevelName: ["DBG", "INF", "WRN", "ERR", "FTL"][minLevel],
        })),
        setLoggerLevel: (title: string, level: number) => {
            if (title === "*") {
                for (const key of loggerLevels.keys()) {
                    loggerLevels.set(key, level);
                }
                return true;
            }
            if (!loggerLevels.has(title)) {
                return false;
            }
            loggerLevels.set(title, level);
            return true;
        },
        getActiveJsUnits: (): ActiveJsUnit[] => [
            {
                key: "DemoPlugin",
                name: "DemoPlugin",
                directory: path.join(pluginsDir, "DemoPlugin"),
                format: "esm",
                epoch: 1,
                rendererPath: "renderer.js",
            },
        ],
        setLifecycleHook: () => {},
        setContextDecorator: () => {},
        resolveCallerOwner: () => "",
        commandsForOwner: () => ({} as never),
    };

    const mockLogger = {
        debug() {},
        info() {},
        warn() {},
        error() {},
        fatal() {},
    };

    const cloverGlobal = {
        log: () => mockLogger,
        env: {
            mode,
            hasUI: mode === "desktop",
            platform: process.platform,
            arch: process.arch,
            qqVersion: binding.qqVersion,
            buildId: "build-1",
            coreDir,
            pluginsDir,
            configDir: binding.configDir,
            dataDir: binding.dataDir,
            logsDir: path.join(tmpRoot, "logs"),
            appDir: tmpRoot,
            nodeVersion: process.versions.node,
            uvVersion: process.versions.uv,
        },
        events: {
            on: () => 0,
            once: () => 0,
            monitor: (topic: string, cb: (...args: unknown[]) => void) => {
                const id = nextEventSubId++;
                eventListeners.set(id, { topic, cb });
                return id;
            },
            off: (id: number) => eventListeners.delete(id),
            emit: (topic: string, ...args: unknown[]) => {
                for (const entry of [
                    ...eventListeners.values(),
                ]) {
                    if (entry.topic === topic) {
                        entry.cb(...args);
                    }
                }
                return true;
            },
        },
        commands: {
            list: () => [
                {
                    name: "status",
                    pluginName: "DemoPlugin",
                    qualifiedName: "DemoPlugin:status",
                    description: "Check runtime status",
                    aliases: ["stat"],
                    scopes: ["all"],
                    minRole: "any",
                    permission: "",
                    prefixMode: "default",
                    customPrefixes: [],
                    priority: 0,
                    hidden: false,
                    requireMention: false,
                    overloads: [],
                    subcommands: [],
                },
            ],
            execute: async (line: string, origin?: { kind?: string }) => ({
                status: "ok",
                ok: true,
                matchedCommand: "status",
                qualifiedName: "DemoPlugin:status",
                subcommandPath: "",
                plainText: `ran:${line}:${origin?.kind ?? "none"}`,
                segments: [],
                entries: [],
                data: { ok: true },
                error: undefined,
                durationMs: 0.5,
            }),
            executeSegments: async (segments: MessageSegment[], origin?: { kind?: string }) => ({
                status: "ok",
                ok: true,
                matchedCommand: "status",
                qualifiedName: "DemoPlugin:status",
                subcommandPath: "",
                plainText: `segs:${segments.length}:${origin?.kind ?? "none"}`,
                segments,
                entries: [],
                data: undefined,
                error: undefined,
                durationMs: 0.5,
            }),
            complete: (line: string) => [
                {
                    value: "status",
                    display: "status",
                    description: `match:${line}`,
                    kind: "command",
                },
            ],
            listSoftEnums: () => ({
                targets: ["alpha", "beta"],
            }),
            config: () => commandConfig,
            setConfig: (cfg: CommandConfig) => {
                commandConfig = cfg;
            },
            effectiveChatMode: () => resolveEffectiveChatMode(),
            isChatEnabled: () => resolveEffectiveChatMode() !== "off",
        },
        nt: {
            self: {
                getSelfInfo: async (uin: unknown) => ({
                    uin,
                    nick: "CloverTester",
                    raw: new Uint8Array([0xCA, 0xFE]),
                }),
            },
        },
        packet: {
            ready: () => true,
            guardAvailable: () => true,
            lockedFamilies: () => 0,
            packetLocked: () => packetLocked,
            credentialLocked: () => packetLocked,
            patchGuardState: () => 0,
            patchGuardActive: () => false,
            patchGuardEnabledNext: () => false,
            patchGuardRestartPending: () => false,
            // eslint-disable-next-line unicorn/no-useless-undefined -- the guest API returns undefined
            credential: () => undefined,
            send: (cmd: string, body: Uint8Array) => cmd.length + body.byteLength,
            call: (cmd: string, body: Uint8Array) => ({
                command: cmd,
                seq: 99,
                uin: "",
                uid: "",
                encryption: 0,
                body: new Uint8Array([...body, 0xFF]),
                injected: false,
            }),
            // eslint-disable-next-line unicorn/no-useless-undefined -- the guest API returns undefined
            receive: () => undefined,
            // eslint-disable-next-line unicorn/no-useless-undefined -- the guest API returns undefined
            receiveSeq: () => undefined,
        },
    };

    const router = debugMod.createBridgeStreamRouter(binding);
    const windows = mode === "desktop"
        ? [
                {
                    id: 7,
                    kind: "main",
                    name: "main",
                    route: "/main",
                    url: "app://./index.html#/main",
                },
            ]
        : [];

    const controller = new debugMod.RemoteDebugController(
        {
            mode,
            hasUI: mode === "desktop",
            binding,
            cloverGlobal,
            logger: mockLogger,
            listWindows: () => windows,
            reloadWindows: (filter: unknown) => {
                reloadedCalls.push(filter);
                return mode === "desktop"
                    ? windows.length
                    : 0;
            },
            evalInRenderer: async (windowId: number, code: string) => ({ evaluatedIn: windowId, code }),
            subscribeBridgeStream: (plugin: string, name: string, onBatch: (batch: unknown[]) => void) => {
                const subId = router.subscribe(plugin, name, onBatch);
                return {
                    subId,
                    unsubscribe: () => router.unsubscribe(subId),
                };
            },
        },
        coreConfigDir,
    );

    return {
        controller,
        coreConfigDir,
        emitLog: (entry: DebugLogRecord) => logSink?.(entry),
        isLogSinkAttached: () => logSink !== null,
        pushBridgeBatch: (subId: number, batch: unknown[]) => bridgeStreamSink?.(subId, batch),
        getBridgeSubs: () => bridgeSubs,
        getEventSubs: () => eventListeners,
        setPacketLocked: (locked: boolean) => {
            packetLocked = locked;
        },
        getPluginActions: () => pluginActionCalls,
        getReloadedCalls: () => reloadedCalls,
        dispose: async () => {
            await controller.shutdown();
            router.dispose();
        },
    };
}

before(async () => {
    scratch = fs.mkdtempSync(path.join(os.tmpdir(), "clovernt-remote-debug-test-"));
    const bundle = await bundleCjs({
        entry: path.join(frameworkRoot, "tests", "entries", "remote-debug.ts"),
        outDir: scratch,
        name: "debug",
    });
    debugMod = require(bundle) as RemoteDebugEntry;
});

after(() => {
    fs.rmSync(scratch, { recursive: true, force: true });
});

void test("config stores in unified coreConfigDir without env var override and validates non-loopback tokens", () => {
    const dir = fs.mkdtempSync(path.join(scratch, "cfg-"));
    const file = debugMod.remoteDebugConfigFile(dir);
    assert.equal(file, path.join(dir, "remote-debug.json"));

    const initial = debugMod.readRemoteDebugConfig(file);
    assert.equal(initial.created, true);
    assert.equal(initial.config.enabled, false);
    assert.equal(initial.config.host, "127.0.0.1");
    assert.equal(initial.config.port, 19850);
    assert.ok(initial.config.token.length >= 32);

    debugMod.writeRemoteDebugConfig(file, initial.config);
    const reread = debugMod.readRemoteDebugConfig(file);
    assert.equal(reread.created, false);
    assert.deepEqual(reread.config, initial.config);

    assert.throws(() => debugMod.mergeRemoteDebugPatch(initial.config, { host: "0.0.0.0", token: "" }));
    assert.throws(() => debugMod.mergeRemoteDebugPatch(initial.config, { port: 70000 }));
});

void test("codec round-trips bigint, bytes, Error, and circular structures safely", () => {
    const cyclic: CyclicPayload = {
        a: 1,
        big: 9007199254740993n,
        bytes: new Uint8Array([1, 2, 3]),
        err: new Error("oops"),
    };
    cyclic.self = cyclic;

    const encoded = debugMod.serializeValue(cyclic) as SerializedValue;
    assert.deepEqual(encoded.big, { $type: "bigint", value: "9007199254740993" });
    assert.equal(encoded.bytes.$type, "bytes");
    assert.equal(encoded.bytes.data, Buffer.from([1, 2, 3]).toString("base64"));
    assert.equal(encoded.err.$type, "error");
    assert.equal(encoded.err.message, "oops");
    assert.deepEqual(encoded.self, { $type: "circular" });

    const revived = debugMod.deserializeValue({ uin: encoded.big, payload: encoded.bytes }) as RevivedValue;
    assert.equal(revived.uin, 9007199254740993n);
    assert.deepEqual(Array.from(revived.payload), [1, 2, 3]);
});

async function freePort(): Promise<number> {
    return new Promise((resolve, reject) => {
        const probe = net.createServer();
        probe.listen(0, "127.0.0.1", () => {
            const port = (probe.address() as AddressInfo).port;
            probe.close(() => resolve(port));
        });
        probe.on("error", reject);
    });
}

void test("Desktop WebSocket JSON-RPC enforces auth/origin and serves all CloverNT debug facilities with clean teardown", async () => {
    const port = await freePort();

    const mock = createMockRuntime("desktop");
    try {
        const started = await mock.controller.updateConfig({ enabled: true, host: "127.0.0.1", port });
        assert.equal(started.running, true);
        assert.equal(started.listeningPort, port);
        const token = started.config.token;

        const httpStatus = await new Promise<number | undefined>((resolve, reject) => {
            http.get({ host: "127.0.0.1", port, path: "/" }, res => {
                res.resume();
                resolve(res.statusCode);
            }).on("error", reject);
        });
        assert.equal(httpStatus, 426);

        const noAuth = await connectWs({ port });
        assert.equal(noAuth.upgraded, false);
        assert.equal(noAuth.statusCode, 401);

        const badOrigin = await connectWs({
            port,
            headers: { Authorization: `Bearer ${token}`, Origin: "https://evil.example" },
        });
        assert.equal(badOrigin.upgraded, false);
        assert.equal(badOrigin.statusCode, 403);

        const { upgraded, client } = await connectWs({
            port,
            headers: { Authorization: `Bearer ${token}` },
        });
        assert.equal(upgraded, true);
        assert.ok(client);
        assert.equal(mock.controller.getState().clientCount, 1);

        const hello = await client.rpc("debug.hello");
        assert.equal(hello.result.mode, "desktop");
        assert.equal(hello.result.hasUI, true);
        assert.ok(hello.result.methods.includes("plugins.reload"));

        const info = await client.rpc("runtime.info");
        assert.equal(info.result.coreConfigDir, mock.coreConfigDir);
        const guard = await client.rpc("runtime.guard");
        assert.equal(guard.result.available, true);
        assert.equal(guard.result.packetLocked, false);

        const pList = await client.rpc("plugins.list");
        assert.equal(pList.result.length, 1);
        assert.equal(pList.result[0].name, "DemoPlugin");
        const pDetail = await client.rpc("plugins.get", { name: "DemoPlugin" });
        assert.equal(pDetail.result.activeJsUnits.length, 1);
        await client.rpc("plugins.subscribe");
        const pChangedPromise = client.waitFor(m => m.method === "plugins.changed");
        const pReload = await client.rpc("plugins.reload", { name: "cloverjs:DemoPlugin" });
        assert.equal(pReload.result.ok, true);
        const pChanged = await pChangedPromise;
        assert.equal(pChanged.params.reason, "reload:cloverjs:DemoPlugin");

        const wList = await client.rpc("windows.list");
        assert.equal(wList.result.length, 1);
        const wReload = await client.rpc("windows.reload", { windowId: 7 });
        assert.equal(wReload.result.reloaded, 1);

        const recent = await client.rpc("logs.recent", { limit: 10, minLevel: "error" });
        assert.equal(recent.result.length, 1);
        assert.equal(recent.result[0].title, "DemoPlugin");
        assert.equal(mock.isLogSinkAttached(), false);
        await client.rpc("logs.subscribe", {
            minLevel: "warn",
            titles: ["DemoPlugin"],
        });
        assert.equal(mock.isLogSinkAttached(), true);
        const logEventPromise = client.waitFor(m => m.method === "logs.entry");
        mock.emitLog({
            seq: 3,
            timestampMs: 2000,
            time: "00:00:02.000",
            level: 1,
            levelName: "INF",
            title: "DemoPlugin",
            text: "filtered out",
        });
        mock.emitLog({
            seq: 4,
            timestampMs: 2001,
            time: "00:00:02.001",
            level: 3,
            levelName: "ERR",
            title: "DemoPlugin",
            text: "live error",
        });
        const logEvent = await logEventPromise;
        assert.equal(logEvent.params.entry.text, "live error");
        const setLvl = await client.rpc("logs.setLevel", { title: "DemoPlugin", level: "debug" });
        assert.equal(setLvl.result.updated, true);

        const evalExpr = await client.rpc("eval.run", { target: "main", code: "21 * 2" });
        assert.equal(evalExpr.result.value, 42);
        const evalAsync = await client.rpc("eval.run", { target: "main", code: "await Promise.resolve(binding.version)" });
        assert.equal(evalAsync.result.value, "0.0.0-test");
        const evalRenderer = await client.rpc("eval.run", { target: "renderer", windowId: 7, code: "document.title" });
        assert.equal((evalRenderer.result.value as DebugValue).evaluatedIn, 7);

        await client.rpc("events.subscribe", { topic: "demo:ping" });
        const topics = await client.rpc("events.topics");
        assert.equal(topics.result[0].listenerCount, 1);
        const evPromise = client.waitFor(m => m.method === "events.message");
        await client.rpc("events.emit", {
            topic: "demo:ping",
            args: [
                { $type: "bigint", value: "12345" },
            ],
        });
        const evMsg = await evPromise;
        assert.deepEqual(evMsg.params.args[0], { $type: "bigint", value: "12345" });

        const cmdList = await client.rpc("commands.list");
        assert.equal(cmdList.result.length, 1);
        assert.equal(cmdList.result[0].qualifiedName, "DemoPlugin:status");
        const cmdExec = await client.rpc("commands.exec", { line: "/status" });
        assert.equal(cmdExec.result.ok, true);
        assert.equal(cmdExec.result.plainText, "ran:/status:remoteDebug");
        const cmdComplete = await client.rpc("commands.complete", { line: "/st" });
        assert.equal(cmdComplete.result.length, 1);
        assert.equal(cmdComplete.result[0].value, "status");
        const cmdSoftEnums = await client.rpc("commands.softEnums");
        assert.deepEqual(cmdSoftEnums.result.targets, ["alpha", "beta"]);
        const cmdStatus = await client.rpc("commands.status");
        assert.equal(cmdStatus.result.chatMode, "auto");
        assert.equal(cmdStatus.result.effectiveChatMode, "off");
        assert.equal(cmdStatus.result.chatEnabled, false);
        const cmdSetMode = await client.rpc("commands.setChatMode", { chatMode: "selfOnly" });
        assert.equal(cmdSetMode.result.chatMode, "selfOnly");
        assert.equal(cmdSetMode.result.effectiveChatMode, "selfOnly");
        assert.equal(cmdSetMode.result.chatEnabled, true);
        const cmdBadMode = await client.rpc("commands.setChatMode", { chatMode: "bogus" });
        assert.equal(cmdBadMode.error.code, debugMod.RpcErrorCode.InvalidParams);

        const bInspect = await client.rpc("bridge.inspect");
        assert.equal(bInspect.result[0].plugin, "DemoPlugin");
        const bGet = await client.rpc("bridge.get", { plugin: "DemoPlugin", name: "state" });
        assert.deepEqual((bGet.result.value as DebugValue).val, { $type: "bigint", value: "42" });
        const bCall = await client.rpc("bridge.call", {
            plugin: "DemoPlugin",
            name: "ping",
            args: ["hi"],
        });
        assert.deepEqual((bCall.result.value as DebugValue).echoed, ["DemoPlugin", "ping", "hi"]);
        await client.rpc("bridge.subscribe", { plugin: "DemoPlugin", name: "ticks" });
        const [activeSubId] = [
            ...mock.getBridgeSubs().keys(),
        ];
        const streamPromise = client.waitFor(m => m.method === "bridge.stream");
        mock.pushBridgeBatch(activeSubId, [
            { tick: 1 },
        ]);
        const streamMsg = await streamPromise;
        assert.deepEqual(streamMsg.params.batch, [
            { tick: 1 },
        ]);

        const ntSvc = await client.rpc("nt.services");
        assert.deepEqual(ntSvc.result.services.self, ["getSelfInfo"]);
        const ntCall = await client.rpc("nt.call", {
            service: "self",
            method: "getSelfInfo",
            args: [
                { $type: "bigint", value: "10001" },
            ],
        });
        const ntValue = ntCall.result.value as DebugValue;
        assert.deepEqual(ntValue.uin, { $type: "bigint", value: "10001" });
        assert.equal(ntValue.raw?.$type, "bytes");

        const pStatus = await client.rpc("packet.status");
        assert.equal(pStatus.result.packetLocked, false);
        const pSend = await client.rpc("packet.send", {
            command: "trpc.test",
            body: Buffer.from([1, 2]).toString("base64"),
        });
        assert.equal(pSend.result.seq, 11);
        const pCall = await client.rpc("packet.call", {
            command: "trpc.test",
            body: Buffer.from([9]).toString("base64"),
        });
        assert.equal(pCall.result.seq, 99);
        mock.setPacketLocked(true);
        const lockedErr = await client.rpc("packet.send", { command: "trpc.test", body: "AQ==" });
        assert.equal(lockedErr.error.code, debugMod.RpcErrorCode.GuardLocked);

        const fragMsg = JSON.stringify({ jsonrpc: "2.0", id: 777, method: "debug.ping" });
        const mid = Math.floor(fragMsg.length / 2);
        client.sendRaw(maskClientFrame(0x1, fragMsg.slice(0, mid), false));
        client.sendRaw(maskClientFrame(0x0, fragMsg.slice(mid), true));
        const pongRpc = await client.waitFor(m => m.id === 777);
        assert.equal(pongRpc.result.pong, true);

        await client.close();
        await new Promise(resolve => {
            setTimeout(resolve, 40);
        });
        assert.equal(mock.controller.getState().clientCount, 0);
        assert.equal(mock.isLogSinkAttached(), false);
        assert.equal(mock.getEventSubs().size, 0);
        assert.equal(mock.getBridgeSubs().size, 0);

        const qConn = await connectWs({ port, path: `/?token=${encodeURIComponent(token)}` });
        assert.equal(qConn.upgraded, true);
        assert.ok(qConn.client);
        const regenerated = await mock.controller.regenerateToken();
        assert.notEqual(regenerated.config.token, token);
        await qConn.client.closedPromise;

        const oldRejected = await connectWs({ port, path: `/?token=${encodeURIComponent(token)}` });
        assert.equal(oldRejected.upgraded, false);
        assert.equal(oldRejected.statusCode, 401);
    }
    finally {
        await mock.dispose();
    }
});

void test("Headless mode reports hasUI=false and rejects renderer eval cleanly", async () => {
    const port = await freePort();

    const mock = createMockRuntime("headless");
    try {
        const started = await mock.controller.updateConfig({ enabled: true, host: "127.0.0.1", port });
        const { upgraded, client } = await connectWs({
            port,
            headers: { Authorization: `Bearer ${started.config.token}` },
        });
        assert.equal(upgraded, true);
        assert.ok(client);

        const hello = await client.rpc("debug.hello");
        assert.equal(hello.result.mode, "headless");
        assert.equal(hello.result.hasUI, false);

        const wins = await client.rpc("windows.list");
        assert.deepEqual(wins.result, []);

        const rendererErr = await client.rpc("eval.run", { target: "renderer", windowId: 1, code: "1+1" });
        assert.equal(rendererErr.error.code, debugMod.RpcErrorCode.Unavailable);

        const mainEval = await client.rpc("eval.run", { target: "main", code: "clovernt.env.mode" });
        assert.equal(mainEval.result.value, "headless");

        const headlessCmdStatus = await client.rpc("commands.status");
        assert.equal(headlessCmdStatus.result.chatMode, "auto");
        assert.equal(headlessCmdStatus.result.effectiveChatMode, "all");
        assert.equal(headlessCmdStatus.result.chatEnabled, true);

        await client.close();
    }
    finally {
        await mock.dispose();
    }
});
