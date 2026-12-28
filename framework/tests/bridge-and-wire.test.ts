import assert from "node:assert/strict";
import fs from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { bundleCjs } from "./helpers/build.ts";
import { after, before, test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);

type BridgeWireEntry = typeof import("./entries/bridge-wire.ts");
type BridgeBinding = Parameters<BridgeWireEntry["installBridgeGateway"]>[0];
type BridgeStreamSink = (subId: number, batch: unknown[]) => void;

interface MockWebContents {
    readonly id: number;
    isDestroyed: () => boolean;
    once: (event: string, listener: () => void) => void;
    send: (channel: string, subId: number, batch: unknown[]) => void;
}

type GatewayHandler = (event: { sender: MockWebContents }, ...args: unknown[]) => unknown;

let scratch: string;
let wireMod: BridgeWireEntry["wireMod"];
let Channel: BridgeWireEntry["Channel"];
let installBridgeGateway: BridgeWireEntry["installBridgeGateway"];
let createPluginBridgeApi: BridgeWireEntry["createPluginBridgeApi"];

before(async () => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-bridge-wire-"));
    fs.mkdirSync(join(scratch, "node_modules", "electron"), { recursive: true });
    fs.writeFileSync(
        join(scratch, "node_modules", "electron", "index.js"),
        "module.exports = {ipcMain: {handle: () => {}}, webContents: {getAllWebContents: () => []}, BrowserWindow: {}, screen: {}};\n",
    );
    const bundle = await bundleCjs({
        entry: join(import.meta.dirname, "entries", "bridge-wire.ts"),
        outDir: scratch,
    });
    ({ wireMod, Channel, installBridgeGateway, createPluginBridgeApi } = require(bundle) as BridgeWireEntry);
});

after(() => {
    if (scratch !== "") {
        fs.rmSync(scratch, { recursive: true, force: true });
    }
});

void test("CloverWire cross-language FNV-1a schema hash and binary frame layout match C++ WireCrossLangSample", () => {
    const { Wire, fnv1a64, encodeWire, decodeWire } = wireMod;
    const SampleSchema = Wire.struct({
        seq: Wire.u32,
        tag: Wire.str,
        note: Wire.optional(Wire.str),
        weights: Wire.vector(Wire.f32),
    });

    assert.equal(SampleSchema.signature, "struct{seq:u32;tag:str;note:opt<str>;weights:vec<f32>;}");
    assert.equal(SampleSchema.hash, fnv1a64("struct{seq:u32;tag:str;note:opt<str>;weights:vec<f32>;}"));
    assert.notEqual(SampleSchema.hash, 0n);

    const frame = encodeWire(SampleSchema, {
        seq: 42,
        tag: "clover-wire",
        note: undefined,
        weights: [0.25, 0.5, 0.75],
    });

    assert.equal(frame[0], 0x43);
    assert.equal(frame[1], 0x57);
    assert.equal(frame[2], 1);
    assert.equal(frame[3], 0);
    const hdrView = new DataView(frame.buffer, frame.byteOffset, frame.byteLength);
    assert.equal(hdrView.getBigUint64(4, true), SampleSchema.hash);
    assert.equal(frame[12], 0x00);
    assert.equal(hdrView.getUint32(13, true), 42);

    const decoded = decodeWire(SampleSchema, frame);
    assert.equal(decoded.seq, 42);
    assert.equal(decoded.tag, "clover-wire");
    assert.equal(decoded.note, undefined);
    assert.deepEqual(decoded.weights, [0.25, 0.5, 0.75]);
});

void test("CloverWire roundtrips primitives, UTF-8 CJK/emoji, typed arrays, optionals, maps, tuples, and variants", () => {
    const {
        Wire,
        WireError,
        WireErrorCode,
        encodeWire,
        encodeWireVoid,
        encodeWireError,
        encodeWireArgs,
        decodeWire,
        decodeWireArgs,
    } = wireMod;

    const ComplexSchema = Wire.struct({
        id: Wire.i64,
        count: Wire.u64,
        active: Wire.bool,
        label: Wire.str,
        raw: Wire.bytes,
        spectrum: Wire.f32Array,
        coords: Wire.fixedArray(Wire.i16, 3),
        optA: Wire.optional(Wire.i32),
        optB: Wire.optional(Wire.str),
        meta: Wire.map(Wire.f64),
        pair: Wire.tuple(Wire.u8, Wire.str),
        choice: Wire.variant(Wire.i32, Wire.str),
    });

    const input = {
        id: -9876543210123n,
        count: 18446744073709551000n,
        active: true,
        label: "混合插件通信 CloverNT",
        raw: new Uint8Array([0xDE, 0xAD, 0xBE, 0xEF]),
        spectrum: new Float32Array([1.25, -2.5, 4.0, 8.5]),
        coords: [-100, 0, 32000],
        optA: undefined,
        optB: "present-value",
        meta: { alpha: 1.5, beta: -3.25 },
        pair: [250, "tuple-ok"] as [number, string],
        choice: { index: 1, value: "variant-branch" },
    };

    const encoded = encodeWire(ComplexSchema, input);
    const out = decodeWire(ComplexSchema, encoded);

    assert.equal(out.id, input.id);
    assert.equal(out.count, input.count);
    assert.equal(out.active, true);
    assert.equal(out.label, input.label);
    assert.deepEqual(Array.from(out.raw), [0xDE, 0xAD, 0xBE, 0xEF]);
    assert.deepEqual(Array.from(out.spectrum), [1.25, -2.5, 4.0, 8.5]);
    assert.deepEqual(out.coords, [-100, 0, 32000]);
    assert.equal(out.optA, undefined);
    assert.equal(out.optB, "present-value");
    assert.deepEqual(out.meta, { alpha: 1.5, beta: -3.25 });
    assert.deepEqual(out.pair, [250, "tuple-ok"]);
    assert.deepEqual(out.choice, { index: 1, value: "variant-branch" });

    assert.equal(decodeWire(Wire.void, encodeWireVoid()), undefined);
    const argsFrame = encodeWireArgs([Wire.i32, Wire.str], 7, "rpc");
    assert.deepEqual(decodeWireArgs([Wire.i32, Wire.str], argsFrame), [7, "rpc"]);

    assert.throws(
        () => decodeWire(Wire.u32, encoded),
        (err: unknown) => err instanceof WireError && err.code === WireErrorCode.SchemaMismatch,
    );

    assert.throws(
        () => decodeWire(ComplexSchema, encoded.subarray(0, 6)),
        (err: unknown) => err instanceof WireError && err.code === WireErrorCode.WireCorrupted,
    );

    const errFrame = encodeWireError(WireErrorCode.PermissionDenied, "endpoint is private");
    assert.throws(
        () => decodeWire(Wire.u32, errFrame),
        (err: unknown) => err instanceof WireError
            && err.code === WireErrorCode.PermissionDenied
            && err.message.includes("endpoint is private"),
    );

    const mapSchema = Wire.map(Wire.str);
    const crafted = new wireMod.WireWriter();
    crafted.writeHeader(wireMod.WireFlags.None, mapSchema.hash);
    crafted.writeVarUint(2);
    crafted.writeString("__proto__");
    crafted.writeString("polluted");
    crafted.writeString("safe");
    crafted.writeString("ok");
    const decodedMap = decodeWire(mapSchema, crafted.finish());
    assert.equal(({} as Record<string, unknown>).polluted, undefined, "Object.prototype must not be polluted");
    assert.equal(Object.getPrototypeOf(decodedMap), Object.prototype);
    assert.equal(Object.hasOwn(decodedMap, "__proto__"), true);
    assert.equal(decodedMap.safe, "ok");
});

void test("installBridgeGateway and createPluginBridgeApi support call, 0-unpack CloverWire RPC, and auto-cleaned streams", async () => {
    const { Wire, WireError, WireErrorCode, decodeWireArgs, encodeWire, encodeWireError } = wireMod;

    const handlers = new Map<string, GatewayHandler>();
    const rendererEventListeners = new Set<BridgeStreamSink>();
    let streamSink: BridgeStreamSink | null = null;
    const unsubscribedIds: number[] = [];
    let nextSubId = 10;
    let passedWireFrameRef: Uint8Array | null = null;

    const SampleSchema = Wire.struct({
        seq: Wire.u32,
        tag: Wire.str,
        note: Wire.optional(Wire.str),
        weights: Wire.vector(Wire.f32),
    });

    // Mock WebContents with destroy lifecycle handling.
    let wcDestroyed = false;
    const destroyListeners: Array<() => void> = [];
    const mockWebContents: MockWebContents = {
        id: 77,
        isDestroyed: () => wcDestroyed,
        once: (ev: string, fn: () => void) => {
            if (ev === "destroyed") {
                destroyListeners.push(fn);
            }
        },
        send: (channel: string, subId: number, batch: unknown[]) => {
            if (channel === Channel.BridgeStreamBatch) {
                for (const listener of rendererEventListeners) {
                    listener(subId, batch);
                }
            }
        },
    };

    const mockBinding: BridgeBinding = {
        setBridgeStreamSink(sink: BridgeStreamSink | null) {
            streamSink = sink;
        },
        async bridgeInvoke(targetPlugin: string, name: string, args: unknown[]) {
            return `${targetPlugin}:${name}(${args.join(",")})`;
        },
        async bridgeInvokeWire(targetPlugin: string, name: string, frame: Uint8Array) {
            passedWireFrameRef = frame;
            if (name === "failWire") {
                return encodeWireError(WireErrorCode.InvalidArgument, "invalid sample");
            }
            assert.equal(targetPlugin, "Mix");
            assert.equal(name, "heavySum");
            const [req] = decodeWireArgs([SampleSchema], frame);
            const total = req.weights.reduce((a: number, b: number) => a + b, 0);
            return encodeWire(SampleSchema, {
                seq: req.seq + 1,
                tag: `${req.tag}:ok`,
                note: "computed",
                weights: [total],
            });
        },
        bridgeSubscribe(targetPlugin: string, name: string) {
            assert.equal(targetPlugin, "Mix");
            assert.ok(name === "metrics" || name === "alerts");
            return ++nextSubId;
        },
        bridgeUnsubscribe(subId: number) {
            unsubscribedIds.push(subId);
            return true;
        },
    };

    const registerHandler = (channel: string, handler: GatewayHandler): void => {
        handlers.set(channel, handler);
    };

    const disposeGateway = installBridgeGateway(
        mockBinding,
        registerHandler as Parameters<BridgeWireEntry["installBridgeGateway"]>[1],
    );

    const transport: Parameters<BridgeWireEntry["createPluginBridgeApi"]>[0] = {
        invoke: async (channel: string, ...args: unknown[]) => {
            const h = handlers.get(channel);
            assert.ok(h, `missing IPC handler for ${channel}`);
            return h({ sender: mockWebContents }, ...args);
        },
        subscribe: (channel, cb) => {
            assert.equal(channel, Channel.BridgeStreamBatch);
            rendererEventListeners.add(cb as unknown as BridgeStreamSink);
            return () => {
                rendererEventListeners.delete(cb as unknown as BridgeStreamSink);
            };
        },
    };

    const rendererBridge = createPluginBridgeApi(transport);

    const mix = rendererBridge.plugin("Mix");
    assert.equal(mix, rendererBridge.plugin("Mix"), "plugin handle should be cached per logical plugin");

    const pingRes = await mix.call("publicPing", "renderer", 1);
    assert.equal(pingRes, "Mix:publicPing(renderer,1)");

    const request: { seq: number; tag: string; note: string | null | undefined; weights: number[] } = {
        seq: 9,
        tag: "batch",
        note: undefined,
        weights: [1.5, 2.5, 6.0],
    };
    const typedOut = await mix.callTyped(
        "heavySum",
        [SampleSchema],
        SampleSchema,
        request,
    );
    const wireFrame = passedWireFrameRef as Uint8Array | null;
    assert.ok(wireFrame instanceof Uint8Array);
    assert.deepEqual(typedOut, {
        seq: 10,
        tag: "batch:ok",
        note: "computed",
        weights: [10],
    });

    await assert.rejects(
        async () => mix.callTyped("failWire", [Wire.i32], Wire.i32, -1),
        (err: unknown) => err instanceof WireError && err.code === WireErrorCode.InvalidArgument,
    );

    const receivedMetrics: unknown[] = [];
    const receivedAlerts: unknown[] = [];
    const offMetrics = await mix.subscribe("metrics", (batch: unknown[]) => {
        receivedMetrics.push(...batch);
    });
    await mix.subscribe("alerts", (batch: unknown[]) => {
        receivedAlerts.push(...batch);
    });
    assert.equal(rendererEventListeners.size, 1, "all renderer subscriptions share 1 IPC listener");

    const sink = streamSink as BridgeStreamSink | null;
    assert.ok(sink !== null);
    sink(11, [
        { cpu: 12.5 },
        { cpu: 25.0 },
    ]);
    sink(12, ["warn-1"]);
    assert.deepEqual(receivedMetrics, [
        { cpu: 12.5 },
        { cpu: 25.0 },
    ]);
    assert.deepEqual(receivedAlerts, ["warn-1"]);

    offMetrics();
    await new Promise<void>(resolve => {
        setImmediate(() => {
            resolve();
        });
    });
    assert.deepEqual(unsubscribedIds, [11]);

    wcDestroyed = true;
    for (const fn of destroyListeners) {
        fn();
    }
    assert.deepEqual(unsubscribedIds, [11, 12]);

    disposeGateway();
});

void test("installBridgeGateway cleans up stream subscriptions on main-frame reload and render-process-gone but preserves SPA in-place navigation", () => {
    const handlers = new Map<string, GatewayHandler>();
    const unsubscribedIds: number[] = [];
    let nextSubId = 200;

    const listeners = new Map<string, Set<(...args: unknown[]) => void>>();
    const mockWc = {
        id: 88,
        isDestroyed: () => false,
        once(ev: string, fn: (...args: unknown[]) => void) {
            const wrapped = (...args: unknown[]): void => {
                mockWc.removeListener(ev, wrapped);
                fn(...args);
            };
            mockWc.on(ev, wrapped);
        },
        on(ev: string, fn: (...args: unknown[]) => void) {
            let set = listeners.get(ev);
            if (!set) {
                set = new Set();
                listeners.set(ev, set);
            }
            set.add(fn);
        },
        removeListener(ev: string, fn: (...args: unknown[]) => void) {
            listeners.get(ev)?.delete(fn);
        },
        emit(ev: string, ...args: unknown[]) {
            const set = listeners.get(ev);
            if (!set) {
                return;
            }
            for (const fn of [...set]) {
                fn(...args);
            }
        },
        send() {},
    };

    const mockBinding: BridgeBinding = {
        setBridgeStreamSink() {},
        async bridgeInvoke() {
            return null;
        },
        async bridgeInvokeWire() {
            return new Uint8Array();
        },
        bridgeSubscribe() {
            return ++nextSubId;
        },
        bridgeUnsubscribe(subId: number) {
            unsubscribedIds.push(subId);
            return true;
        },
    };

    const disposeGateway = installBridgeGateway(
        mockBinding,
        ((ch: string, h: GatewayHandler) => {
            handlers.set(ch, h);
        }) as Parameters<BridgeWireEntry["installBridgeGateway"]>[1],
    );

    const subscribe = handlers.get(Channel.BridgeSubscribe)!;
    const sub1 = subscribe({ sender: mockWc }, "PluginA", "stream1");
    assert.equal(sub1, 201);

    // In-place hash/SPA navigation must keep the subscription active.
    mockWc.emit("did-start-navigation", {}, "app://./index.html#/main/contact", true, true);
    assert.deepEqual(unsubscribedIds, []);

    // Sub-frame navigation must also keep the subscription active.
    mockWc.emit("did-start-navigation", {}, "https://example.com", false, false);
    assert.deepEqual(unsubscribedIds, []);

    // Full main-frame reload must unsubscribe stale streams.
    mockWc.emit("did-start-navigation", {}, "app://./index.html#/main/message", false, true);
    assert.deepEqual(unsubscribedIds, [201]);

    // After reload, new subscriptions re-attach and clean up on render-process-gone.
    const sub2 = subscribe({ sender: mockWc }, "PluginA", "stream1");
    assert.equal(sub2, 202);
    mockWc.emit("render-process-gone", {}, { reason: "crashed" });
    assert.deepEqual(unsubscribedIds, [201, 202]);

    disposeGateway();
    assert.equal(listeners.get("did-start-navigation")?.size ?? 0, 0, "gateway dispose detaches navigation listener");
    assert.equal(listeners.get("render-process-gone")?.size ?? 0, 0, "gateway dispose detaches crash listener");
});

void test("createPluginBridgeApi accelerates call, callWire, callTyped, subscribe, and sharedMemory over CloverRenderer native transport with zero Mojo IPC", async () => {
    let ipcCalls = 0;
    const mockIpc = {
        invoke: async () => {
            ipcCalls++;
            return "from-ipc";
        },
        subscribe: () => {
            ipcCalls++;
            return () => {};
        },
    };

    const listeners = new Map<number, (batch: unknown[]) => void>();
    let nextSubId = 1;
    let connected = true;
    const shmBacking = new Uint8Array(64);

    const mockNative = {
        isConnected: () => connected,
        hasForegroundTaskRunner: () => true,
        call: async (plugin: string, method: string, ...args: unknown[]) => ({ via: "native", plugin, method, args }),
        callSync: (plugin: string, method: string, ...args: unknown[]) => `${plugin}:${method}:${String(args[0])}`,
        callWire: async (_plugin: string, _method: string, frame: Uint8Array) => {
            const out = new Uint8Array(frame.length);
            out.set(frame);
            return out;
        },
        callWireSync: (_plugin: string, _method: string, frame: Uint8Array) => new Uint8Array([...frame, 0xFF]),
        subscribe: (_plugin: string, _name: string, onBatch: (batch: unknown[]) => void) => {
            const id = nextSubId++;
            listeners.set(id, onBatch);
            return id;
        },
        unsubscribe: (id: number) => listeners.delete(id),
        openSharedMemory: (_plugin: string, name: string, byteLength = 64) => ({
            byteLength,
            osName: `Local\\Test_${name}`,
            read: (off = 0, len = byteLength) => shmBacking.slice(off, off + len),
            write: (data: Uint8Array | ArrayBuffer, off = 0) => {
                const view = data instanceof Uint8Array ? data : new Uint8Array(data);
                shmBacking.set(view, off);
                return view.byteLength;
            },
            readInt32: (off: number) => new DataView(shmBacking.buffer).getInt32(off, true),
            writeInt32: (off: number, value: number) => new DataView(shmBacking.buffer).setInt32(off, value, true),
            close: () => {},
        }),
    };

    const bridge = createPluginBridgeApi(mockIpc as never, mockNative);
    const peer = bridge.plugin("FastPlugin");

    assert.equal(peer.transport, "native");
    assert.deepEqual(await peer.call("echo", 123), {
        via: "native",
        plugin: "FastPlugin",
        method: "echo",
        args: [123],
    });
    assert.equal(peer.callSync?.("echo", "fast"), "FastPlugin:echo:fast");

    const wireOut = await peer.callWire("bin", new Uint8Array([1, 2, 3]));
    assert.deepEqual([...wireOut], [1, 2, 3]);
    assert.deepEqual([...(peer.callWireSync?.("bin", new Uint8Array([4, 5])) ?? [])], [4, 5, 0xFF]);

    // callTyped uses native callWire under the hood
    const numSchema = wireMod.Wire.u32;
    const echoWireNative = {
        ...mockNative,
        callWire: async () => wireMod.encodeWire(numSchema, 999),
    };
    const typedPeer = createPluginBridgeApi(mockIpc as never, echoWireNative).plugin("TypedPlugin");
    assert.equal(await typedPeer.callTyped("getNum", [wireMod.Wire.u32], numSchema, 42), 999);

    // Direct native push-stream subscription
    const batches: unknown[][] = [];
    const unsub = await peer.subscribe<number>("metrics", b => batches.push(b));
    listeners.get(1)?.([10, 20, 30]);
    assert.deepEqual(batches, [[10, 20, 30]]);
    unsub();
    assert.equal(listeners.size, 0);

    // Zero-IPC OS SharedMemory handle
    const shm = peer.sharedMemory?.("ring", 64, true);
    assert.ok(shm);
    shm.writeInt32(0, 777);
    assert.equal(shm.readInt32(0), 777);
    shm.write(new Uint8Array([9, 8, 7]), 4);
    assert.deepEqual([...shm.read(4, 3)], [9, 8, 7]);

    // Zero Mojo IPC calls occurred while native transport was connected!
    assert.equal(ipcCalls, 0);

    // Automatic graceful fallback to Mojo IPC if native transport disconnects!
    connected = false;
    assert.equal(peer.transport, "ipc");
    assert.equal(await peer.call("fallback"), "from-ipc");
    assert.equal(ipcCalls, 1);
});
