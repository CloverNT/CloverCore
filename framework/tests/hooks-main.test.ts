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

void test("windows lifecycle deduplicates listeners and disposes owned about:blank aux windows on reload/navigation without touching pooled app windows", () => {
    const win = new mockElectron.BrowserWindow({ width: 800, height: 600 });
    const wc = win.webContents as unknown as EventEmitter & MockWebContents;

    // Emitting web-contents-created for the already-tracked BrowserWindow must not duplicate listeners.
    mockElectron.app.emit("web-contents-created", {}, win.webContents);
    assert.equal(wc.listenerCount("destroyed"), 1, "destroyed listener attached once per WebContents");
    assert.equal(wc.listenerCount("did-navigate"), 0, "readiness listeners detached once trusted window is notified");

    class MockAuxWindow extends EventEmitter {
        closedCalls = 0;
        destroyedCalls = 0;
        destroyed = false;
        private readonly interceptClose: boolean;
        webContents: { getURL: () => string };

        constructor(url: string, interceptClose = false) {
            super();
            this.interceptClose = interceptClose;
            this.webContents = {
                getURL: () => url,
            };
        }

        isDestroyed(): boolean {
            return this.destroyed;
        }

        close(): void {
            this.closedCalls++;
            if (!this.interceptClose) {
                this.destroyed = true;
                this.emit("closed");
            }
        }

        destroy(): void {
            this.destroyedCalls++;
            this.destroyed = true;
            this.emit("closed");
        }
    }

    const blankAux = new MockAuxWindow("about:blank", true);
    const pooledAppWin = new MockAuxWindow("app://./index.html#/blank", false);
    wc.emit("did-create-window", blankAux, { url: "about:blank", frameName: "profile-card" });
    wc.emit("did-create-window", pooledAppWin, { url: "app://./index.html#/blank", frameName: "chatPool" });

    // SPA in-place navigation must not touch about:blank aux windows.
    wc.emit("did-start-navigation", {}, "app://./index.html#/main/contact", true, true);
    assert.equal(blankAux.destroyed, false, "in-place navigation preserves open about:blank aux windows");

    // Reloading via windows API closes & destroys intercepted about:blank aux windows, but leaves app:// windows alone.
    const listed = hooksMain.listWindows().find(item => item.id === win.webContents.id);
    assert.ok(listed);
    listed.reload();
    assert.equal(blankAux.closedCalls, 1);
    assert.equal(blankAux.destroyedCalls, 1, "intercepted about:blank aux window destroyed on reload");
    assert.equal(pooledAppWin.closedCalls, 0, "pooled app:// child window untouched");

    // Main-frame non-in-place navigation (e.g., Ctrl+R) also disposes newly opened about:blank aux windows.
    const blankAux2 = new MockAuxWindow("about:blank", false);
    wc.emit("did-create-window", blankAux2, { url: "about:blank", frameName: "profile-card-2" });
    wc.emit("did-start-navigation", {}, "app://./index.html#/main/message", false, true);
    assert.equal(blankAux2.closedCalls, 1);
    assert.equal(blankAux2.destroyed, true);

    // Modern Electron did-start-navigation event-object shape (without positional booleans) also triggers cleanup.
    const blankAux3 = new MockAuxWindow("about:blank", false);
    wc.emit("did-create-window", blankAux3, { url: "about:blank", frameName: "profile-card-3" });
    wc.emit("did-start-navigation", { isSameDocument: false, isMainFrame: true });
    assert.equal(blankAux3.closedCalls, 1);
    assert.equal(blankAux3.destroyed, true);

    // qqBrowser windows (ThumbnailWindowService drag thumbnails) are exempt from about:blank tracking.
    const qqBrowserWc = createMockWebContents(93, "app://.", "app://./qqBrowser.html");
    const qqBrowserEmitter = qqBrowserWc as unknown as EventEmitter;
    mockElectron.allContents.push(qqBrowserWc);
    mockElectron.app.emit("web-contents-created", {}, qqBrowserWc);
    const thumbAux = new MockAuxWindow("about:blank", false);
    qqBrowserEmitter.emit("did-create-window", thumbAux, { url: "about:blank" });
    qqBrowserEmitter.emit("did-start-navigation", {}, "app://./qqBrowser.html", false, true);
    assert.equal(thumbAux.closedCalls, 0, "qqBrowser about:blank thumbnail window is not prematurely closed");

    qqBrowserWc.destroy();
    win.webContents.destroy();
});

void test("nt-ipc clears pending calls on main-frame navigation and render-process-gone while preserving SPA navigation", () => {
    const wc = createMockWebContents(92);
    const wcEmitter = wc as unknown as EventEmitter;
    mockElectron.allContents.push(wc);
    mockElectron.app.emit("web-contents-created", {}, wc);

    const api = hooksMain.createScopedIpcApi("PluginPendingNav");
    let responseCalls = 0;
    const off = api.intercept("nodeIKernelMsgService/getNavCheck", {
        onResponse(res) {
            responseCalls++;
            return res;
        },
    });

    mockElectron.ipcMain.emit(
        "IPC_UP_92",
        { sender: wc },
        { type: "request", callbackId: "cb-spa", eventName: "ns-ntApi-92" },
        [
            { cmdName: "nodeIKernelMsgService/getNavCheck", payload: [] },
        ],
    );
    wcEmitter.emit("did-start-navigation", {}, "app://./index.html#/main/contact", true, true);
    wc.send("IPC_DOWN_92", { type: "response", callbackId: "cb-spa", eventName: "ns-ntApi-92" }, { ok: true });
    assert.equal(responseCalls, 1, "in-place navigation keeps pending calls intact");

    mockElectron.ipcMain.emit(
        "IPC_UP_92",
        { sender: wc },
        { type: "request", callbackId: "cb-reload", eventName: "ns-ntApi-92" },
        [
            { cmdName: "nodeIKernelMsgService/getNavCheck", payload: [] },
        ],
    );
    wcEmitter.emit("did-start-navigation", {}, "app://./index.html#/main/message", false, true);
    wc.send("IPC_DOWN_92", { type: "response", callbackId: "cb-reload", eventName: "ns-ntApi-92" }, { ok: true });
    assert.equal(responseCalls, 1, "main-frame reload clears stale pending calls");

    mockElectron.ipcMain.emit(
        "IPC_UP_92",
        { sender: wc },
        { type: "request", callbackId: "cb-crash", eventName: "ns-ntApi-92" },
        [
            { cmdName: "nodeIKernelMsgService/getNavCheck", payload: [] },
        ],
    );
    wcEmitter.emit("render-process-gone", {}, { reason: "crashed" });
    wc.send("IPC_DOWN_92", { type: "response", callbackId: "cb-crash", eventName: "ns-ntApi-92" }, { ok: true });
    assert.equal(responseCalls, 1, "render-process-gone clears stale pending calls");

    off();
    wc.destroy();
});
