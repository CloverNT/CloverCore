import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import fs from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { bundleCjs } from "./helpers/build.ts";
import { after, before, test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);

type HooksMainEntry = typeof import("./entries/hooks-main.ts");

interface TestWindowOptions {
    width?: number;
    height?: number;
    webPreferences?: Record<string, unknown>;
    [key: string]: unknown;
}

interface MockWebContents {
    id: number;
    destroyed: boolean;
    reloaded: number;
    devToolsOpenedCount: number;
    sent: unknown[][];
    mainFrame: { origin: string };
    isDestroyed: () => boolean;
    getURL: () => string;
    reload: () => void;
    openDevTools: () => void;
    send: (channel: string, ...args: unknown[]) => void;
    destroy: () => void;
}

interface MockWindowInstance {
    options: TestWindowOptions;
    webContents: MockWebContents;
}

interface MockBrowserWindowCtor {
    new (options?: TestWindowOptions): MockWindowInstance;
    fromWebContents: (wc: MockWebContents) => MockWindowInstance | null;
}

interface MockElectron {
    app: EventEmitter;
    ipcMain: EventEmitter;
    BrowserWindow: MockBrowserWindowCtor;
    screen: Record<string, never>;
    webContents: {
        getAllWebContents: () => MockWebContents[];
        fromId: (id: number) => MockWebContents | undefined;
    };
    allContents: MockWebContents[];
    createdWindows: MockWindowInstance[];
}

interface RequestHeader {
    type?: string;
    callbackId?: string;
    eventName?: string;
    promiseStatue?: string;
    peerId?: unknown;
}

interface WireCommand {
    cmdName?: string;
    cmdType?: string;
    payload?: unknown[];
}

type WireBody = WireCommand[];

interface EmojiResponse {
    rsp: {
        reqEcho?: unknown;
        normalPanelResult: {
            SysEmojiGroupList: Array<{ groupName: string }>;
        };
    };
}

interface PushPayload {
    drop?: boolean;
    text?: string;
    intercepted?: boolean;
}

class MockWebContentsImpl extends EventEmitter implements MockWebContents {
    id: number;
    destroyed = false;
    reloaded = 0;
    devToolsOpenedCount = 0;
    sent: unknown[][] = [];
    mainFrame: { origin: string };
    private readonly url: string;

    constructor(id: number, origin = "app://.", url = "app://./index.html#/main/message") {
        super();
        this.id = id;
        this.mainFrame = { origin };
        this.url = url;
    }

    isDestroyed(): boolean {
        return this.destroyed;
    }

    getURL(): string {
        return this.url;
    }

    reload(): void {
        this.reloaded++;
    }

    openDevTools(): void {
        this.devToolsOpenedCount++;
    }

    send(channel: string, ...args: unknown[]): void {
        this.sent.push([channel, ...args]);
    }

    destroy(): void {
        this.destroyed = true;
        this.emit("destroyed");
    }
}

function createMockWebContents(
    id: number,
    origin = "app://.",
    url = "app://./index.html#/main/message",
): MockWebContents {
    return new MockWebContentsImpl(id, origin, url);
}

let scratch: string;
let hooksMain: HooksMainEntry;
let mockElectron: MockElectron;

before(async () => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-hooks-main-"));

    const ipcMain = new EventEmitter();
    const app = new EventEmitter();
    const allContents: MockWebContents[] = [];
    const createdWindows: MockWindowInstance[] = [];

    class FakeBrowserWindow {
        options: TestWindowOptions;
        webContents: MockWebContents;

        constructor(options: TestWindowOptions = {}) {
            this.options = options;
            const id = allContents.length + 10;
            this.webContents = createMockWebContents(id);
            allContents.push(this.webContents);
            createdWindows.push(this);
        }

        static fromWebContents(wc: MockWebContents): MockWindowInstance | null {
            return createdWindows.find(w => w.webContents === wc) ?? null;
        }
    }

    mockElectron = {
        app,
        ipcMain,
        BrowserWindow: FakeBrowserWindow,
        screen: {},
        webContents: {
            getAllWebContents: () => allContents.filter(c => !c.destroyed),
            fromId: (id: number) => allContents.find(c => c.id === id),
        },
        allContents,
        createdWindows,
    };

    (globalThis as unknown as { __cloverMockElectron__?: unknown }).__cloverMockElectron__ = mockElectron;
    const fakeElectronDir = join(scratch, "node_modules", "electron");
    fs.mkdirSync(fakeElectronDir, { recursive: true });
    fs.writeFileSync(
        join(fakeElectronDir, "index.js"),
        "module.exports = globalThis.__cloverMockElectron__;\n",
    );

    const bundle = await bundleCjs({
        entry: join(import.meta.dirname, "entries", "hooks-main.ts"),
        outDir: scratch,
        name: "hooks-main",
    });

    hooksMain = require(bundle) as HooksMainEntry;
    const electronOverride = mockElectron as unknown as typeof import("electron");
    hooksMain.installWindowsHook(undefined, electronOverride);
    hooksMain.installNtIpcInterceptor(undefined, electronOverride);
});

after(() => fs.rmSync(scratch, { recursive: true, force: true }));

void test("windows.onBeforeCreate mutates safe options while strictly locking security webPreferences", () => {
    const api = hooksMain.createScopedWindowsApi("PluginWinA");

    const off = api.onBeforeCreate(opts => {
        opts.width = 1280;
        opts.height = 820;
        const prefs = opts.webPreferences!;
        prefs.backgroundThrottling = false;
        const locked = prefs as unknown as Record<string, unknown>;
        locked.nodeIntegration = true;
        locked.contextIsolation = false;
        locked.sandbox = false;
        locked.preload = "C:/evil/preload.js";
        locked.webSecurity = false;
    });

    const win = new mockElectron.BrowserWindow({
        width: 960,
        height: 640,
        webPreferences: {
            preload: "E:/CloverCore/preload.cjs",
            contextIsolation: true,
            sandbox: true,
            nodeIntegration: false,
            webSecurity: true,
            backgroundThrottling: true,
        },
    });

    assert.equal(win.options.width, 1280);
    assert.equal(win.options.height, 820);
    assert.equal(win.options.webPreferences!.backgroundThrottling, false);
    assert.equal(win.options.webPreferences!.preload, "E:/CloverCore/preload.cjs");
    assert.equal(win.options.webPreferences!.contextIsolation, true);
    assert.equal(win.options.webPreferences!.sandbox, true);
    assert.equal(win.options.webPreferences!.nodeIntegration, false);
    assert.equal(win.options.webPreferences!.webSecurity, true);

    off();
});

void test("windows.list, reportPageInfo, reload, and onCreated lifecycle cleanups work cleanly", () => {
    const api = hooksMain.createScopedWindowsApi("PluginWinB");
    const seen: number[] = [];
    const cleaned: number[] = [];

    const offCreated = api.onCreated(win => {
        seen.push(win.id);
        return () => cleaned.push(win.id);
    });

    assert.ok(seen.length > 0, "existing trusted window replayed immediately");

    const chatWin = new mockElectron.BrowserWindow({ width: 600, height: 500 });
    hooksMain.reportPageInfo(chatWin.webContents.id, {
        kind: "chat",
        name: "ChatWindow",
        route: "/aio/group",
        url: "app://./index.html#/aio/group",
    });

    const chatList = api.list({ kind: "chat" });
    assert.equal(chatList.length, 1);
    assert.equal(chatList[0].id, chatWin.webContents.id);
    assert.equal(api.reload({ kind: "chat" }), 1);
    assert.equal(chatWin.webContents.reloaded, 1);

    chatWin.webContents.destroy();
    assert.ok(cleaned.includes(chatWin.webContents.id), "window destroy triggers per-window cleanup");

    offCreated();
});

void test("ipc.intercept supports priority chains, RM_IPC & IPC_UP, respond() short-circuiting, and out-of-order Cleanup", () => {
    const wc = createMockWebContents(77, "app://.", "app://./index.html#/main/message");
    mockElectron.allContents.push(wc);
    hooksMain.reportPageInfo(77, {
        kind: "main",
        name: "MainWindow",
        route: "/main/message",
        url: "app://./index.html#/main/message",
    });

    const kernelCalls: unknown[] = [];
    mockElectron.ipcMain.on("IPC_UP_77", (_ev: unknown, header: RequestHeader, body: WireBody) => {
        kernelCalls.push({ transport: "legacy", header, body });
        wc.send("IPC_DOWN_77", {
            type: "response",
            callbackId: header.callbackId,
            promiseStatue: "full",
            eventName: header.eventName,
        }, { result: 0, echoed: body[0]?.payload?.[0] });
    });
    mockElectron.ipcMain.on("RM_IPCFROM_RENDERER77", (_ev: unknown, header: RequestHeader, body: WireBody) => {
        kernelCalls.push({ transport: "rm", header, body });
        wc.send("RM_IPCFROM_MAIN77", {
            type: "response",
            callbackId: header.callbackId,
            promiseStatue: "full",
            eventName: header.eventName,
        }, { code: 0, data: body[0]?.payload?.[0] });
    });

    const ipcA = hooksMain.createScopedIpcApi("PluginA");
    const ipcB = hooksMain.createScopedIpcApi("PluginB");
    const order: string[] = [];

    const offA = ipcA.intercept("sendMsg", {
        onRequest(args: unknown[]) {
            order.push("A:req");
            args[0] = `${String(args[0])}+A`;
        },
        onResponse(res: Record<string, unknown>) {
            order.push("A:res");
            return { ...res, tagA: true };
        },
    }, { priority: 10 });

    const offB = ipcB.intercept("nodeIKernelMsgService/sendMsg", {
        onRequest(args: unknown[]) {
            order.push("B:req");
            args[0] = `${String(args[0])}+B`;
        },
        onResponse(res: Record<string, unknown>) {
            order.push("B:res");
            return { ...res, tagB: true };
        },
    }, { priority: -10 });

    mockElectron.ipcMain.emit(
        "IPC_UP_77",
        { sender: wc },
        { type: "request", callbackId: "cb-1", eventName: "ns-ntApi-77" },
        [
            {
                cmdName: "nodeIKernelMsgService/sendMsg",
                cmdType: "invoke",
                payload: ["hello"],
            },
        ],
    );

    assert.deepEqual(order, ["B:req", "A:req", "B:res", "A:res"]);
    assert.equal(kernelCalls.length, 1);
    assert.deepEqual(wc.sent.at(-1)![2], {
        result: 0,
        echoed: "hello+B+A",
        tagB: true,
        tagA: true,
    });

    offB();
    mockElectron.ipcMain.emit(
        "RM_IPCFROM_RENDERER77",
        { sender: wc },
        { type: "request", callbackId: "cb-2", eventName: "nodeIKernelMsgService" },
        [
            {
                cmdName: "sendMsg",
                cmdType: "invoke",
                payload: ["rm"],
            },
        ],
    );
    assert.equal(kernelCalls.length, 2);
    assert.deepEqual(wc.sent.at(-1)![2], {
        code: 0,
        data: "rm+A",
        tagA: true,
    });
    offA();

    const offShort = ipcA.intercept("getMockData", {
        onRequest(_args: unknown[], ctx) {
            ctx.respond({ mocked: 42 });
        },
        onResponse(res: Record<string, unknown>) {
            return { ...res, verified: true };
        },
    });

    const beforeKernelCount = kernelCalls.length;
    mockElectron.ipcMain.emit(
        "RM_IPCFROM_RENDERER77",
        { sender: wc },
        { type: "request", callbackId: "cb-3", eventName: "nodeIKernelTestService" },
        [
            { cmdName: "getMockData", cmdType: "invoke", payload: [] },
        ],
    );
    assert.equal(kernelCalls.length, beforeKernelCount, "kernel was bypassed on ctx.respond()");
    assert.equal(wc.sent.at(-1)![0], "RM_IPCFROM_MAIN77");
    assert.deepEqual(wc.sent.at(-1)![2], { mocked: 42, verified: true });
    offShort();

    mockElectron.ipcMain.removeAllListeners("RM_IPCFROM_RENDERER77");
    mockElectron.ipcMain.on("RM_IPCFROM_RENDERER77", (_ev: unknown, header: RequestHeader, envelope: WireCommand) => {
        kernelCalls.push({ transport: "rm-obj", header, envelope });
        wc.send("RM_IPCFROM_MAIN77", {
            type: "response",
            callbackId: header.callbackId,
            promiseStatue: "full",
            eventName: header.eventName,
            peerId: header.peerId,
        }, {
            result: 0,
            rsp: {
                reqEcho: envelope.payload?.[0],
                normalPanelResult: { SysEmojiGroupList: [] },
            },
        });
    });

    const offEmoji = ipcA.intercept("fetchFullSysEmojis", {
        onRequest(args: unknown[]) {
            args[0] = { ...(args[0] as Record<string, unknown>), patchedReq: true };
        },
        onResponse(res: EmojiResponse) {
            res.rsp.normalPanelResult.SysEmojiGroupList.push({ groupName: "经典隐藏小黄脸" });
            return res;
        },
    });

    mockElectron.ipcMain.emit(
        "RM_IPCFROM_RENDERER77",
        { sender: wc },
        {
            type: "request",
            callbackId: "cb-rm-obj",
            eventName: "ntApi",
            peerId: 77,
        },
        {
            cmdName: "nodeIKernelBaseEmojiService/fetchFullSysEmojis",
            cmdType: "invoke",
            payload: [
                {
                    req: { pullType: 7 },
                },
            ],
        },
    );

    assert.equal(wc.sent.at(-1)![0], "RM_IPCFROM_MAIN77");
    const emojiResult = wc.sent.at(-1)![2] as EmojiResponse;
    const echo = emojiResult.rsp.reqEcho as { patchedReq: boolean };
    assert.equal(echo.patchedReq, true);
    assert.deepEqual(emojiResult.rsp.normalPanelResult.SysEmojiGroupList, [
        { groupName: "经典隐藏小黄脸" },
    ]);
    offEmoji();
});

void test("ipc.onPush mutates or cancels outgoing NTKernel push events", () => {
    const wc = createMockWebContents(88, "app://.", "app://./index.html#/main/message");
    mockElectron.allContents.push(wc);
    mockElectron.app.emit("web-contents-created", {}, wc);

    const ipc = hooksMain.createScopedIpcApi("PluginPush");
    const offPush = ipc.onPush<PushPayload>("onRecvMsg", (payload, ctx) => {
        if (payload.drop === true) {
            ctx.cancel();
            return;
        }
        payload.intercepted = true;
    });

    wc.send(
        "IPC_DOWN_88",
        { type: "request", eventName: "ns-ntApi-88" },
        [
            {
                cmdName: "nodeIKernelMsgListener/onRecvMsg",
                payload: { drop: true },
            },
        ],
    );
    assert.equal(wc.sent.length, 0, "cancelled push was not delivered to renderer");

    wc.send(
        "IPC_DOWN_88",
        { type: "request", eventName: "ns-ntApi-88" },
        [
            {
                cmdName: "nodeIKernelMsgListener/onRecvMsg",
                payload: { text: "hi" },
            },
        ],
    );
    assert.equal(wc.sent.length, 1);
    assert.deepEqual((wc.sent[0][2] as WireBody)[0].payload, { text: "hi", intercepted: true });

    wc.send(
        "RM_IPCFROM_MAIN88",
        { type: "request", eventName: "ntApi-emit", peerId: 88 },
        {
            cmdName: "nodeIKernelMsgListener/onRecvMsg",
            cmdType: "emit",
            payload: { text: "rm-push" },
        },
    );
    assert.equal(wc.sent.length, 2);
    assert.deepEqual((wc.sent[1][2] as WireCommand).payload, { text: "rm-push", intercepted: true });

    hooksMain.clearNtIpcOwner("PluginPush");
    wc.send(
        "IPC_DOWN_88",
        { type: "request", eventName: "ns-ntApi-88" },
        [
            {
                cmdName: "nodeIKernelMsgListener/onRecvMsg",
                payload: { drop: true },
            },
        ],
    );
    assert.equal(wc.sent.length, 3, "owner cleanup removed push listener");
    offPush();
});

void test("nt-ipc clears pending response records when WebContents is destroyed or last onResponse hook unloads", () => {
    const wc = createMockWebContents(91);
    mockElectron.allContents.push(wc);
    mockElectron.app.emit("web-contents-created", {}, wc);

    const api = hooksMain.createScopedIpcApi("PluginPendingCleanup");
    let responseCalls = 0;
    const off = api.intercept("nodeIKernelMsgService/getTemp", {
        onResponse(res) {
            responseCalls++;
            return { ...(res as Record<string, unknown>), patched: true };
        },
    });

    // Request recorded in pendingCalls; WebContents destroyed before response arrives.
    mockElectron.ipcMain.emit(
        "IPC_UP_91",
        { sender: wc },
        { type: "request", callbackId: "cb-destroyed", eventName: "ns-ntApi-91" },
        [
            { cmdName: "nodeIKernelMsgService/getTemp", payload: [] },
        ],
    );
    wc.destroy();

    // Even if a stale response were sent later on a live mock, pending entry was purged on destroy.
    (wc as unknown as { destroyed: boolean }).destroyed = false;
    wc.send(
        "IPC_DOWN_91",
        { type: "response", callbackId: "cb-destroyed", eventName: "ns-ntApi-91" },
        { ok: true },
    );
    assert.equal(responseCalls, 0, "destroyed WebContents pending call was evicted");

    // Request recorded in pendingCalls, then last onResponse rule removed before response arrives.
    mockElectron.ipcMain.emit(
        "IPC_UP_91",
        { sender: wc },
        { type: "request", callbackId: "cb-unloaded", eventName: "ns-ntApi-91" },
        [
            { cmdName: "nodeIKernelMsgService/getTemp", payload: [] },
        ],
    );
    off();
    // Registering a new rule later must not replay stale pending calls from before unload.
    const off2 = api.intercept("nodeIKernelMsgService/getTemp", {
        onResponse(res) {
            responseCalls++;
            return res;
        },
    });
    wc.send(
        "IPC_DOWN_91",
        { type: "response", callbackId: "cb-unloaded", eventName: "ns-ntApi-91" },
        { ok: true },
    );
    assert.equal(responseCalls, 0, "pending call map cleared when last onResponse rule was removed");
    off2();
});
