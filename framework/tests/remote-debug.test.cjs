const assert = require("node:assert/strict");
const { Buffer } = require("node:buffer");
const { createHash, randomBytes } = require("node:crypto");
const fs = require("node:fs");
const http = require("node:http");
const os = require("node:os");
const path = require("node:path");
const { after, before, test } = require("node:test");
const esbuild = require("esbuild");

const frameworkRoot = path.resolve(__dirname, "..");

let scratch;
let debugMod;

function maskClientFrame(opcode, payload, fin = true) {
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
    constructor(socket, head) {
        this.socket = socket;
        this.rx = Buffer.alloc(0);
        this.messages = [];
        this.waiters = [];
        this.closed = false;
        this.closedPromise = new Promise(resolve => {
            this.resolveClosed = resolve;
        });

        socket.on("data", chunk => this.onData(chunk));
        socket.on("close", () => this.onClose());
        socket.on("error", () => this.onClose());
        if (head && head.length > 0) {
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

    onData(chunk) {
        this.rx = this.rx.length === 0
            ? chunk
            : Buffer.concat([this.rx, chunk]);
        while (this.rx.length >= 2) {
            const opcode = this.rx[0] & 0x0F;
            let len = this.rx[1] & 0x7F;
            let offset = 2;
            if (len === 126) {
                if (this.rx.length < 4)
                    return;
                len = this.rx.readUInt16BE(2);
                offset = 4;
            }
            else if (len === 127) {
                if (this.rx.length < 10)
                    return;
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
                const msg = opcode === 0xA
                    ? {
                            $pong: payload.toString("utf8"),
                        }
                    : JSON.parse(payload.toString("utf8"));
                this.deliver(msg);
            }
        }
    }

    deliver(msg) {
        const idx = this.waiters.findIndex(w => w.predicate(msg));
        if (idx >= 0) {
            const [waiter] = this.waiters.splice(idx, 1);
            clearTimeout(waiter.timer);
            waiter.resolve(msg);
            return;
        }
        this.messages.push(msg);
    }

    sendRaw(buffer) {
        this.socket.write(buffer);
    }

    sendJson(obj) {
        this.socket.write(maskClientFrame(0x1, JSON.stringify(obj)));
    }

    waitFor(predicate, timeoutMs = 3000) {
        const existingIdx = this.messages.findIndex(predicate);
        if (existingIdx >= 0) {
            const [msg] = this.messages.splice(existingIdx, 1);
            return Promise.resolve(msg);
        }
        return new Promise((resolve, reject) => {
            const entry = {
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

    rpc(method, params) {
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

    close() {
        if (!this.closed) {
            this.socket.write(maskClientFrame(0x8, Buffer.alloc(0)));
            this.socket.end();
        }
        return this.closedPromise;
    }
}

function connectWs({ host = "127.0.0.1", port, path: reqPath = "/", headers = {} }) {
    return new Promise((resolve, reject) => {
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
            res.on("data", chunk => body += chunk.toString("utf8"));
            res.on("end", () => resolve({ upgraded: false, statusCode: res.statusCode, body }));
        });
        req.on("error", reject);
        req.end();
    });
}

function createMockRuntime(mode = "desktop") {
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
    let logSink = null;
    const loggerLevels = new Map([
        ["CloverCore", 1],
        ["DemoPlugin", 1],
    ]);
    const eventListeners = new Map();
    let nextEventSubId = 1;
    let bridgeStreamSink = null;
    const bridgeSubs = new Map();
    let nextBridgeSubId = 1;
    let packetLocked = false;
    const reloadedCalls = [];
    const pluginActionCalls = [];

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
            loadWithResult: name => {
                pluginActionCalls.push(["load", name]);
                return { ok: true, count: 1 };
            },
            unloadWithResult: name => {
                pluginActionCalls.push(["unload", name]);
                return { ok: true, count: 1 };
            },
            reloadWithResult: name => {
                pluginActionCalls.push(["reload", name]);
                return { ok: true, count: 1 };
            },
            enableWithResult: name => {
                pluginActionCalls.push(["enable", name]);
                return { ok: true, count: 1 };
            },
            disableWithResult: name => {
                pluginActionCalls.push(["disable", name]);
                return { ok: true, count: 1 };
            },
            rescanWithResult: () => {
                pluginActionCalls.push(["rescan"]);
                return { ok: true, count: 2 };
            },
        },
        getGuardLocked: () => packetLocked ? 3 : 0,
        setGuardLocked: () => Promise.resolve({ status: 0, lockedMask: 0 }),
        bridgeInvoke: (plugin, name, args) => Promise.resolve({
            echoed: [plugin, name, ...args],
        }),
        bridgeInvokeWire: () => Promise.resolve(new Uint8Array([1, 2])),
        bridgeSubscribe: (plugin, name) => {
            const id = nextBridgeSubId++;
            bridgeSubs.set(id, { plugin, name });
            return id;
        },
        bridgeUnsubscribe: id => bridgeSubs.delete(id),
        setBridgeStreamSink: sink => {
            bridgeStreamSink = sink;
        },
        bridgeGet: (plugin, name) => ({ plugin, name, val: 42n }),
        inspectBridge: () => [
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
        setLogSink: sink => {
            logSink = sink;
        },
        getRecentLogs: limit => logRecords.slice(-limit),
        listLoggers: () => [
            ...loggerLevels.entries(),
        ].map(([title, minLevel]) => ({
            title,
            minLevel,
            minLevelName: ["DBG", "INF", "WRN", "ERR", "FTL"][minLevel],
        })),
        setLoggerLevel: (title, level) => {
            if (title === "*") {
                for (const key of loggerLevels.keys())
                    loggerLevels.set(key, level);
                return true;
            }
            if (!loggerLevels.has(title))
                return false;
            loggerLevels.set(title, level);
            return true;
        },
        getActiveJsUnits: () => [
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
            monitor: (topic, cb) => {
                const id = nextEventSubId++;
                eventListeners.set(id, { topic, cb });
                return id;
            },
            off: id => eventListeners.delete(id),
            emit: (topic, ...args) => {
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
        nt: {
            self: {
                getSelfInfo: uin => Promise.resolve({
                    uin,
                    nick: "CloverTester",
                    raw: new Uint8Array([0xCA, 0xFE]),
                }),
            },
        },
        packet: {
            ready: () => true,
            guardAvailable: () => true,
            packetLocked: () => packetLocked,
            credentialLocked: () => packetLocked,
            send: (cmd, body) => cmd.length + body.byteLength,
            call: (cmd, body) => ({
                command: cmd,
                seq: 99,
                body: new Uint8Array([...body, 0xFF]),
            }),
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
            reloadWindows: filter => {
                reloadedCalls.push(filter);
                return mode === "desktop"
                    ? windows.length
                    : 0;
            },
            evalInRenderer: (windowId, code) => Promise.resolve({ evaluatedIn: windowId, code }),
            subscribeBridgeStream: (plugin, name, onBatch) => {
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
        emitLog: entry => logSink?.(entry),
        isLogSinkAttached: () => logSink !== null,
        pushBridgeBatch: (subId, batch) => bridgeStreamSink?.(subId, batch),
        getBridgeSubs: () => bridgeSubs,
        getEventSubs: () => eventListeners,
        setPacketLocked: locked => {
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
    const bundle = path.join(scratch, "debug.cjs");
    await esbuild.build({
        stdin: {
            contents: [
                "export * from \"./shared/remote-debug\";",
                "export * from \"./debug/config\";",
                "export * from \"./debug/codec\";",
                "export * from \"./debug/controller\";",
                "export { createBridgeStreamRouter } from \"./debug/bridge-stream-router\";",
            ].join("\n"),
            resolveDir: path.join(frameworkRoot, "src"),
            loader: "ts",
        },
        bundle: true,
        platform: "node",
        format: "cjs",
        external: ["electron"],
        outfile: bundle,
    });
    debugMod = require(bundle);
});

after(() => {
    fs.rmSync(scratch, { recursive: true, force: true });
});

test("config stores in unified coreConfigDir without env var override and validates non-loopback tokens", () => {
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

test("codec round-trips bigint, bytes, Error, and circular structures safely", () => {
    const cyclic = {
        a: 1,
        big: 9007199254740993n,
        bytes: new Uint8Array([1, 2, 3]),
        err: new Error("oops"),
    };
    cyclic.self = cyclic;

    const encoded = debugMod.serializeValue(cyclic);
    assert.deepEqual(encoded.big, { $type: "bigint", value: "9007199254740993" });
    assert.equal(encoded.bytes.$type, "bytes");
    assert.equal(encoded.bytes.data, Buffer.from([1, 2, 3]).toString("base64"));
    assert.equal(encoded.err.$type, "error");
    assert.equal(encoded.err.message, "oops");
    assert.deepEqual(encoded.self, { $type: "circular" });

    const revived = debugMod.deserializeValue({ uin: encoded.big, payload: encoded.bytes });
    assert.equal(revived.uin, 9007199254740993n);
    assert.deepEqual(Array.from(revived.payload), [1, 2, 3]);
});

test("Desktop WebSocket JSON-RPC enforces auth/origin and serves all CloverNT debug facilities with clean teardown", async () => {
    const net = require("node:net");
    const freePort = await new Promise((resolve, reject) => {
        const probe = net.createServer();
        probe.listen(0, "127.0.0.1", () => {
            const port = probe.address().port;
            probe.close(() => resolve(port));
        });
        probe.on("error", reject);
    });

    const mock = createMockRuntime("desktop");
    try {
        const started = await mock.controller.updateConfig({ enabled: true, host: "127.0.0.1", port: freePort });
        assert.equal(started.running, true);
        assert.equal(started.listeningPort, freePort);
        const token = started.config.token;

        const httpStatus = await new Promise((resolve, reject) => {
            http.get({ host: "127.0.0.1", port: freePort, path: "/" }, res => {
                res.resume();
                resolve(res.statusCode);
            }).on("error", reject);
        });
        assert.equal(httpStatus, 426);

        const noAuth = await connectWs({ port: freePort });
        assert.equal(noAuth.upgraded, false);
        assert.equal(noAuth.statusCode, 401);

        const badOrigin = await connectWs({
            port: freePort,
            headers: { Authorization: `Bearer ${token}`, Origin: "https://evil.example" },
        });
        assert.equal(badOrigin.upgraded, false);
        assert.equal(badOrigin.statusCode, 403);

        const { upgraded, client } = await connectWs({
            port: freePort,
            headers: { Authorization: `Bearer ${token}` },
        });
        assert.equal(upgraded, true);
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
        assert.equal(evalRenderer.result.value.evaluatedIn, 7);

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

        const bInspect = await client.rpc("bridge.inspect");
        assert.equal(bInspect.result[0].plugin, "DemoPlugin");
        const bGet = await client.rpc("bridge.get", { plugin: "DemoPlugin", name: "state" });
        assert.deepEqual(bGet.result.value.val, { $type: "bigint", value: "42" });
        const bCall = await client.rpc("bridge.call", {
            plugin: "DemoPlugin",
            name: "ping",
            args: ["hi"],
        });
        assert.deepEqual(bCall.result.value.echoed, ["DemoPlugin", "ping", "hi"]);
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
        assert.deepEqual(ntCall.result.value.uin, { $type: "bigint", value: "10001" });
        assert.equal(ntCall.result.value.raw.$type, "bytes");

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

        const qConn = await connectWs({ port: freePort, path: `/?token=${encodeURIComponent(token)}` });
        assert.equal(qConn.upgraded, true);
        const regenerated = await mock.controller.regenerateToken();
        assert.notEqual(regenerated.config.token, token);
        await qConn.client.closedPromise;

        const oldRejected = await connectWs({ port: freePort, path: `/?token=${encodeURIComponent(token)}` });
        assert.equal(oldRejected.upgraded, false);
        assert.equal(oldRejected.statusCode, 401);
    }
    finally {
        await mock.dispose();
    }
});

test("Headless mode reports hasUI=false and rejects renderer eval cleanly", async () => {
    const net = require("node:net");
    const freePort = await new Promise((resolve, reject) => {
        const probe = net.createServer();
        probe.listen(0, "127.0.0.1", () => {
            const port = probe.address().port;
            probe.close(() => resolve(port));
        });
        probe.on("error", reject);
    });

    const mock = createMockRuntime("headless");
    try {
        const started = await mock.controller.updateConfig({ enabled: true, host: "127.0.0.1", port: freePort });
        const { upgraded, client } = await connectWs({
            port: freePort,
            headers: { Authorization: `Bearer ${started.config.token}` },
        });
        assert.equal(upgraded, true);

        const hello = await client.rpc("debug.hello");
        assert.equal(hello.result.mode, "headless");
        assert.equal(hello.result.hasUI, false);

        const wins = await client.rpc("windows.list");
        assert.deepEqual(wins.result, []);

        const rendererErr = await client.rpc("eval.run", { target: "renderer", windowId: 1, code: "1+1" });
        assert.equal(rendererErr.error.code, debugMod.RpcErrorCode.Unavailable);

        const mainEval = await client.rpc("eval.run", { target: "main", code: "clovernt.env.mode" });
        assert.equal(mainEval.result.value, "headless");

        await client.close();
    }
    finally {
        await mock.dispose();
    }
});
