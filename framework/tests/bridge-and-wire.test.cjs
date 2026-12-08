const assert = require("node:assert/strict");
const fs = require("node:fs");
const { tmpdir } = require("node:os");
const { join, resolve } = require("node:path");
const { after, before, test } = require("node:test");
const { buildSync } = require("esbuild");

let scratch;
let wireMod;
let Channel;
let installBridgeGateway;
let createPluginBridgeApi;

before(() => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-bridge-wire-"));
    fs.mkdirSync(join(scratch, "node_modules", "electron"), { recursive: true });
    fs.writeFileSync(
        join(scratch, "node_modules", "electron", "index.js"),
        "module.exports = {ipcMain: {handle: () => {}}, webContents: {getAllWebContents: () => []}, BrowserWindow: {}, screen: {}};\n",
    );
    const bundle = join(scratch, "bundle.cjs");
    buildSync({
        stdin: {
            resolveDir: resolve(__dirname, "../src"),
            contents: [
                "export * as wireMod from \"./sdk/shared/wire\";",
                "export {Channel} from \"./shared/ipc\";",
                "export {installBridgeGateway} from \"./main/bridge-gateway\";",
                "export {createPluginBridgeApi} from \"./renderer/core/plugin-bridge\";",
            ].join("\n"),
        },
        platform: "node",
        bundle: true,
        outfile: bundle,
        format: "cjs",
        external: ["electron"],
    });
    ({ wireMod, Channel, installBridgeGateway, createPluginBridgeApi } = require(bundle));
});

after(() => {
    if (scratch) {
        fs.rmSync(scratch, { recursive: true, force: true });
    }
});

test("CloverWire cross-language FNV-1a schema hash and binary frame layout match C++ WireCrossLangSample", () => {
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

test("CloverWire roundtrips primitives, UTF-8 CJK/emoji, typed arrays, optionals, maps, tuples, and variants", () => {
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
        pair: [250, "tuple-ok"],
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
        err => err instanceof WireError && err.code === WireErrorCode.SchemaMismatch,
    );

    assert.throws(
        () => decodeWire(ComplexSchema, encoded.subarray(0, 6)),
        err => err instanceof WireError && err.code === WireErrorCode.WireCorrupted,
    );

    const errFrame = encodeWireError(WireErrorCode.PermissionDenied, "endpoint is private");
    assert.throws(
        () => decodeWire(Wire.u32, errFrame),
        err => err instanceof WireError
            && err.code === WireErrorCode.PermissionDenied
            && err.message.includes("endpoint is private"),
    );
});

test("installBridgeGateway and createPluginBridgeApi support call, 0-unpack CloverWire RPC, and auto-cleaned streams", async () => {
    const { Wire, WireError, WireErrorCode, decodeWireArgs, encodeWire, encodeWireError } = wireMod;

    const handlers = new Map();
    const rendererEventListeners = new Set();
    let streamSink = null;
    const unsubscribedIds = [];
    let nextSubId = 10;
    let passedWireFrameRef = null;

    const SampleSchema = Wire.struct({
        seq: Wire.u32,
        tag: Wire.str,
        note: Wire.optional(Wire.str),
        weights: Wire.vector(Wire.f32),
    });

    // Mock WebContents with destroy lifecycl
    let wcDestroyed = false;
    const destroyListeners = [];
    const mockWebContents = {
        id: 77,
        isDestroyed: () => wcDestroyed,
        once: (ev, fn) => {
            if (ev === "destroyed") {
                destroyListeners.push(fn);
            }
        },
        send: (channel, subId, batch) => {
            if (channel === Channel.BridgeStreamBatch) {
                for (const listener of rendererEventListeners) {
                    listener(subId, batch);
                }
            }
        },
    };

    const mockBinding = {
        setBridgeStreamSink(sink) {
            streamSink = sink;
        },
        bridgeInvoke(targetPlugin, name, args) {
            return Promise.resolve(`${targetPlugin}:${name}(${args.join(",")})`);
        },
        bridgeInvokeWire(targetPlugin, name, frame) {
            passedWireFrameRef = frame;
            if (name === "failWire") {
                return Promise.resolve(encodeWireError(WireErrorCode.InvalidArgument, "invalid sample"));
            }
            assert.equal(targetPlugin, "Mix");
            assert.equal(name, "heavySum");
            const [req] = decodeWireArgs([SampleSchema], frame);
            const total = req.weights.reduce((a, b) => a + b, 0);
            return Promise.resolve(encodeWire(SampleSchema, {
                seq: req.seq + 1,
                tag: `${req.tag}:ok`,
                note: "computed",
                weights: [total],
            }));
        },
        bridgeSubscribe(targetPlugin, name) {
            assert.equal(targetPlugin, "Mix");
            assert.ok(name === "metrics" || name === "alerts");
            return ++nextSubId;
        },
        bridgeUnsubscribe(subId) {
            unsubscribedIds.push(subId);
            return true;
        },
    };

    const disposeGateway = installBridgeGateway(mockBinding, (channel, fn) => {
        handlers.set(channel, fn);
    });

    const rendererBridge = createPluginBridgeApi({
        invoke: (channel, ...args) => {
            const h = handlers.get(channel);
            assert.ok(h, `missing IPC handler for ${channel}`);
            return Promise.resolve(h({ sender: mockWebContents }, ...args));
        },
        subscribe: (channel, cb) => {
            assert.equal(channel, Channel.BridgeStreamBatch);
            rendererEventListeners.add(cb);
            return () => rendererEventListeners.delete(cb);
        },
    });

    const mix = rendererBridge.plugin("Mix");
    assert.equal(mix, rendererBridge.plugin("Mix"), "plugin handle should be cached per logical plugin");

    const pingRes = await mix.call("publicPing", "renderer", 1);
    assert.equal(pingRes, "Mix:publicPing(renderer,1)");

    const typedOut = await mix.callTyped(
        "heavySum",
        [SampleSchema],
        SampleSchema,
        {
            seq: 9,
            tag: "batch",
            note: undefined,
            weights: [1.5, 2.5, 6.0],
        },
    );
    assert.ok(passedWireFrameRef instanceof Uint8Array);
    assert.deepEqual(typedOut, {
        seq: 10,
        tag: "batch:ok",
        note: "computed",
        weights: [10],
    });

    await assert.rejects(
        () => mix.callTyped("failWire", [Wire.i32], Wire.i32, -1),
        err => err instanceof WireError && err.code === WireErrorCode.InvalidArgument,
    );

    const receivedMetrics = [];
    const receivedAlerts = [];
    const offMetrics = await mix.subscribe("metrics", batch => receivedMetrics.push(...batch));
    await mix.subscribe("alerts", batch => receivedAlerts.push(...batch));
    assert.equal(rendererEventListeners.size, 1, "all renderer subscriptions share 1 IPC listener");

    streamSink(11, [
        { cpu: 12.5 },
        { cpu: 25.0 },
    ]);
    streamSink(12, ["warn-1"]);
    assert.deepEqual(receivedMetrics, [
        { cpu: 12.5 },
        { cpu: 25.0 },
    ]);
    assert.deepEqual(receivedAlerts, ["warn-1"]);

    offMetrics();
    await new Promise(done => {
        setImmediate(done);
    });
    assert.deepEqual(unsubscribedIds, [11]);

    wcDestroyed = true;
    for (const fn of destroyListeners) {
        fn();
    }
    assert.deepEqual(unsubscribedIds, [11, 12]);

    disposeGateway();
});
