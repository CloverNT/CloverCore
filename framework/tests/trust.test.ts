import type { IpcMainInvokeEvent, WebFrameMain } from "electron";

import type { CloverBinding } from "../packages/main/src/binding";
import type { Handler } from "../packages/main/src/ipc";
import assert from "node:assert/strict";
import fs from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import vm from "node:vm";
import { bundleCjs, bundleIife } from "./helpers/build.ts";
import { after, before, test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);

type TrustEntry = typeof import("./entries/trust.ts");

interface FakePage {
    sent: unknown[][];
    isDestroyed: () => boolean;
    mainFrame: { origin: string };
    send: (...args: unknown[]) => void;
}

interface FakeElectron {
    handlers: Map<string, (event: unknown) => unknown>;
    contents: FakePage[];
    openedPaths: string[];
    openedUrls: string[];
}

interface PreloadLogger {
    info?: (...args: unknown[]) => void;
}

interface PreloadBridge {
    plugin?: (name: string) => unknown;
}

interface PreloadApi {
    invoke: (channel: string, ...args: unknown[]) => Promise<unknown>;
    send: (channel: string, ...args: unknown[]) => void;
    on: (channel: string, listener: unknown) => () => void;
    bridge?: PreloadBridge;
    ui?: { registerSettingsPage?: (...args: unknown[]) => unknown };
    runtime?: { info?: (...args: unknown[]) => unknown };
    fonts?: { get?: (...args: unknown[]) => unknown };
}

interface PreloadPluginContext {
    name?: string;
    logger?: PreloadLogger;
    bridge?: PreloadBridge;
}

interface PreloadPage {
    clovernt?: PreloadApi;
    __demoPreloadCtx?: PreloadPluginContext;
}

interface MainWorldWindow {
    window?: MainWorldWindow;
    globalThis?: MainWorldWindow;
    clovernt?: PreloadApi;
    [key: string]: unknown;
}

let scratch: string;
let main: TrustEntry;
let electron: FakeElectron;
let preloadSource: string;

function noop() {
}

// Stand-in for the main-world IPC bridge; every method must return a Promise.
function stubIpcApi() {
    return {
        log() {
            return {};
        },
        async invoke() {
            return {};
        },
        send() {
        },
        on() {
            return noop;
        },
    };
}

function fakePage(origin: string, destroyed = false): FakePage {
    return {
        sent: [] as unknown[][],
        isDestroyed: () => destroyed,
        mainFrame: { origin },
        send(...args: unknown[]) {
            this.sent.push(args);
        },
    };
}

before(async () => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-trust-"));
    const fake = join(scratch, "node_modules", "electron", "index.js");
    fs.mkdirSync(join(scratch, "node_modules", "electron"), { recursive: true });
    fs.writeFileSync(fake, [
        "const handlers = new Map();",
        "const contents = [];",
        "const openedPaths = [];",
        "const openedUrls = [];",
        "module.exports = {",
        "    ipcMain: {handle: (channel, handler) => handlers.set(channel, handler)},",
        "    webContents: {getAllWebContents: () => contents},",
        "    shell: {",
        "        openPath: async (p) => (openedPaths.push(p), ''),",
        "        openExternal: async (u) => void openedUrls.push(u),",
        "    },",
        "    BrowserWindow: {}, screen: {},",
        "    handlers, contents, openedPaths, openedUrls,",
        "};",
    ].join("\n"));
    const bundle = await bundleCjs({
        entry: join(import.meta.dirname, "entries", "trust.ts"),
        outDir: scratch,
        name: "main",
    });
    main = require(bundle) as TrustEntry;
    electron = require(fake) as FakeElectron;
    const preload = await bundleCjs({
        entry: resolve(import.meta.dirname, "../packages/preload/src/index.ts"),
        outDir: scratch,
        name: "preload",
        define: {
            MAIN_WORLD_BOOTSTRAP: JSON.stringify("bootstrap()"),
        },
    });
    preloadSource = fs.readFileSync(preload, "utf8");
});
after(() => fs.rmSync(scratch, { recursive: true, force: true }));

function event(origin: string | null): Pick<IpcMainInvokeEvent, "senderFrame"> {
    return {
        senderFrame: origin === null
            ? null
            : { origin } as unknown as WebFrameMain,
    };
}

void test("only QQ's own pages are trusted", () => {
    assert.equal(main.TRUSTED_ORIGIN, "app://.");
    assert.ok(main.isTrustedOrigin("app://."));
    for (const origin of [
        "app://pagehost",
        "https://pd.qq.com",
        "null",
        "",
        undefined,
        null,
    ]) {
        assert.ok(!main.isTrustedOrigin(origin), String(origin));
    }
    assert.ok(main.isTrustedSender(event("app://.")));
    assert.ok(!main.isTrustedSender(event(null)), "a closed or navigated frame is not trusted");
});

void test("handlers turn away other pages unless opened to every page", async () => {
    // Handlers return non-contract values to prove the trust gate runs first.
    main.handle("clovernt:ui:get-plugins", (() => "plugins") as unknown as Handler<"clovernt:ui:get-plugins">);
    main.handle("clovernt:ui:get-fonts", (() => "fonts") as unknown as Handler<"clovernt:ui:get-fonts">, { anyOrigin: true });
    const plugins = electron.handlers.get("clovernt:ui:get-plugins");
    const fonts = electron.handlers.get("clovernt:ui:get-fonts");
    assert.ok(plugins);
    assert.ok(fonts);
    assert.equal(await plugins(event("app://.")), "plugins");
    for (const origin of ["app://pagehost", "https://pd.qq.com", null]) {
        assert.throws(() => plugins(event(origin)), /is not available to/, String(origin));
        assert.equal(await fonts(event(origin)), "fonts");
    }
});

function emptyChoice(family = "") {
    return {
        family,
        regular: "",
        bold: "",
        features: {},
        faces: [],
    };
}

let bootstrapSource: string;
before(async () => {
    bootstrapSource = await bundleIife({
        entry: resolve(import.meta.dirname, "../packages/renderer/src/runtime/main-world.ts"),
        target: "chrome128",
    });
});

interface PreloadOptions {
    subframe?: boolean;
    oopif?: boolean;
    withIsMainFrame?: boolean;
    slowBootstrap?: boolean;
    preloadEntries?: unknown[];
}

async function runPreload(origin: string, {
    subframe = false,
    oopif = false,
    withIsMainFrame = true,
    slowBootstrap = false,
    preloadEntries,
}: PreloadOptions = {}) {
    const did = {
        exposed: [] as string[],
        invoked: [] as string[],
        sent: [] as unknown[],
        listened: [] as string[],
        inserted: [] as string[],
        executed: [] as string[],
    };
    const frameId = subframe ? 42 : 7;
    const webFrame = {
        routingId: frameId,
        get top() {
            return oopif
                ? null
                : { routingId: 7 };
        },
        insertCSS: (css: string) => {
            did.inserted.push(css);
            return "sheet";
        },
        removeInsertedCSS() {
        },
        executeJavaScript: async (code: string) => {
            if (slowBootstrap && code === "bootstrap()") {
                await new Promise(done => {
                    setImmediate(done);
                });
                await new Promise(done => {
                    setImmediate(done);
                });
            }
            did.executed.push(code);
        },
    };
    const proc: { contextIsolated: boolean; isMainFrame?: boolean } = { contextIsolated: true };
    if (withIsMainFrame) {
        proc.isMainFrame = !subframe;
    }
    const stub = {
        contextBridge: {
            exposeInMainWorld: (name: string) => did.exposed.push(name),
        },
        ipcRenderer: {
            invoke: async (channel: string): Promise<unknown> => {
                did.invoked.push(channel);
                if (channel === "clovernt:ui:get-fonts") {
                    return {
                        ui: emptyChoice("Test Sans"),
                        mono: emptyChoice(),
                    };
                }
                if (channel === "clovernt:renderer-entries") {
                    return [
                        { name: "clovernt-ui", source: "ui()" },
                    ];
                }
                if (channel === "my-plugin:ping") {
                    return "pong";
                }
                if (channel === "my-plugin:fail") {
                    throw new Error("Error invoking remote method 'my-plugin:fail': Error: Error: connection refused");
                }
                if (channel === "my-plugin:type-fail") {
                    throw new Error("Error invoking remote method 'my-plugin:type-fail': TypeError: invalid payload");
                }
                throw new Error(`unexpected ${channel}`);
            },
            on: (channel: string) => did.listened.push(channel),
            send: (channel: string, ...args: unknown[]) => did.sent.push(channel, ...args),
            sendSync: (channel: string) => channel === "clovernt:preload-entries"
                ? preloadEntries
                : undefined,
            removeListener() {},
        },
        webFrame,
    };
    const module = { exports: {} };
    const page = vm.createContext({
        module,
        exports: module.exports,
        require: (id: string): unknown => id === "electron"
            ? stub
            : require(id) as unknown,
        location: { origin },
        process: proc,
        console,
    }) as PreloadPage;
    vm.runInContext(preloadSource, page);
    for (let i = 0; i < 8; i++) {
        await new Promise(done => {
            setImmediate(done);
        });
    }
    return { did, page };
}

void test("the preload gives other pages the fonts and nothing else", async () => {
    for (const withIsMainFrame of [true, false]) {
        const own = await runPreload("app://.", { slowBootstrap: true, withIsMainFrame });
        assert.equal(typeof own.page.clovernt?.invoke, "function");
        assert.deepEqual(own.did.exposed, ["__clovernt_ipc__"]);
        assert.equal(own.did.executed[0], "bootstrap()", "the bootstrap completes before the entries even when async");
        assert.ok(own.did.executed[1]?.includes("ui()"));
        assert.match(own.did.inserted[0] ?? "", /Test Sans/);

        const childFrame = await runPreload("app://.", { subframe: true, withIsMainFrame });
        assert.deepEqual(childFrame.did.exposed, []);
        assert.deepEqual(childFrame.did.executed, [], "subframes do not re-run main-world bootstrap or renderer entries");
    }

    const oopifChild = await runPreload("app://.", { subframe: true, oopif: true, withIsMainFrame: false });
    assert.deepEqual(oopifChild.did.executed, []);

    for (const origin of ["https://pd.qq.com", "app://pagehost", "null"]) {
        const { did, page } = await runPreload(origin);
        assert.equal(page.clovernt, undefined, origin);
        assert.deepEqual(did.exposed, [], origin);
        assert.deepEqual(did.executed, [], origin);
        assert.deepEqual(did.invoked, ["clovernt:ui:get-fonts"], origin);
        assert.deepEqual(did.listened, ["clovernt:ui:fonts-changed"], origin);
        assert.equal(did.inserted.length, 1, origin);
        assert.match(did.inserted[0], /Test Sans/, origin);
    }
});

void test("main-world bootstrap succeeds when contextBridge defines non-configurable __clovernt_ipc__", () => {
    const win = vm.createContext({
        localStorage: {
            getItem: () => null,
            setItem() {
            },
            removeItem() {
            },
        },
        HTMLElement: class HTMLElement {
        },
        CustomEvent: class CustomEvent {
        },
        dispatchEvent() {
        },
        addEventListener() {
        },
        console,
    }) as MainWorldWindow;
    win.window = win;
    win.globalThis = win;
    // Electron's contextBridge.exposeInMainWorld defines window[key] as ReadOnly | DontDelete (configurable: false).
    Object.defineProperty(win, "__clovernt_ipc__", {
        value: stubIpcApi(),
        writable: false,
        configurable: false,
        enumerable: true,
    });
    vm.runInContext(bootstrapSource, win);
    assert.equal(typeof win.clovernt?.invoke, "function");
    assert.equal(typeof win.clovernt?.ui?.registerSettingsPage, "function");
    assert.equal(typeof win.clovernt?.runtime?.info, "function");
    assert.equal(typeof win.clovernt?.fonts?.get, "function");
});

void test("preload IPC bridge blocks internal Electron, QQNT, and native CloverNT channels", async () => {
    const own = await runPreload("app://.", {
        preloadEntries: [
            {
                name: "DemoPreload",
                epoch: 1,
                code: "(function(_req, ctx) { globalThis.__demoPreloadCtx = ctx; ctx.logger.info('ready'); })",
            },
        ],
    });
    assert.equal(typeof own.page.clovernt?.bridge?.plugin, "function");
    assert.equal(own.page.__demoPreloadCtx?.name, "DemoPreload");
    assert.equal(typeof own.page.__demoPreloadCtx?.logger?.info, "function");
    assert.equal(typeof own.page.__demoPreloadCtx?.bridge?.plugin, "function");
    assert.ok(own.did.sent.includes("DemoPreload"), "ctx.logger scopes logs to the preload plugin name");

    const { page, did } = await runPreload("app://.");
    const api = page.clovernt;
    assert.ok(api);
    for (const channel of [
        "",
        "clovernt:renderer-entries",
        "clovernt:log",
        "clovernt:ui:unknown",
        "IPC_UP_1",
        "IPC_DOWN_2",
        "ELECTRON_BROWSER_GET_BUILTIN",
        "electron:internal",
        "___!boot",
        "nodeIKernelMsg",
    ]) {
        assert.throws(() => {
            void api.invoke(channel);
        }, /IPC channel/, `invoke ${channel}`);
        assert.throws(() => api.send(channel), /IPC channel/, `send ${channel}`);
        assert.throws(() => api.on(channel, () => {
        }), /IPC channel/, `on ${channel}`);
    }
    assert.throws(() => api.send("clovernt:ui:get-plugins"), /IPC channel/, "clovernt:* cannot be sent directly");
    assert.throws(() => api.on("clovernt:ui:get-plugins", () => {
    }), /IPC channel/, "invoke-only clovernt:* cannot be listened to");
    assert.throws(() => api.on("my-plugin:event", null), {
        name: "TypeError",
        message: /IPC listener must be a function/,
    });

    assert.equal(await api.invoke("my-plugin:ping"), "pong");
    api.send("my-plugin:notify", 1);
    assert.ok(did.sent.includes("my-plugin:notify"));
    const off = api.on("clovernt:ui:plugins-changed", () => {
    });
    off();
});

void test("errors are unwrapped without nested Error: or Electron IPC prefixes", async () => {
    assert.equal(main.errorMessage(new Error("Error: TypeError: Error: boom")), "boom");
    assert.equal(main.errorMessage("Error invoking remote method 'clovernt:ui:set-guard': TypeError: bad mask"), "bad mask");
    assert.equal(main.errorMessage("Error:"), "Error:");

    const typed = main.unwrapError(new Error("Error invoking remote method 'x': TypeError: Error: bad input"));
    assert.ok(typed instanceof TypeError);
    assert.equal(typed.message, "bad input");

    const { page } = await runPreload("app://.");
    const api = page.clovernt;
    assert.ok(api);
    await assert.rejects(async () => api.invoke("my-plugin:fail"), {
        name: "Error",
        message: "connection refused",
    });
    await assert.rejects(async () => api.invoke("my-plugin:type-fail"), {
        name: "TypeError",
        message: "invalid payload",
    });
});

void test("openTarget rejects malformed URLs, non-HTTPS URLs, traversal, files, and symlinks", async () => {
    const root = fs.mkdtempSync(join(scratch, "shell-"));
    const pluginsDir = join(root, "plugins");
    const outsideDir = join(root, "outside");
    const validPlugin = join(pluginsDir, "GoodPlugin");
    fs.mkdirSync(validPlugin, { recursive: true });
    fs.mkdirSync(outsideDir, { recursive: true });
    fs.writeFileSync(join(pluginsDir, "NotADir.txt"), "hi");
    try {
        fs.symlinkSync(outsideDir, join(pluginsDir, "EscapedLink"), "junction");
    }
    catch {
        // Skip symlink creation if environment forbids it.
    }
    const binding = { coreDir: root, pluginsDir } as unknown as CloverBinding;

    assert.match(await main.openTarget(binding, { kind: "external", url: "not a url" }), /无效的外部链接/);
    assert.match(await main.openTarget(binding, { kind: "external", url: "http://example.com" }), /HTTPS/);
    assert.equal(await main.openTarget(binding, { kind: "external", url: "https://example.com/a" }), "");
    assert.equal(electron.openedUrls.at(-1), "https://example.com/a");

    for (const bad of [
        "",
        ".",
        "..",
        "../outside",
        "a/b",
        String.raw`a\b`,
        "NotADir.txt",
        "Missing",
        "EscapedLink",
    ]) {
        assert.match(await main.openTarget(binding, { kind: "plugin", name: bad }), /无效的插件目录/, bad);
    }
    assert.equal(await main.openTarget(binding, { kind: "plugin", name: "GoodPlugin" }), "");
    assert.equal(electron.openedPaths.at(-1), fs.realpathSync(validPlugin));
});

void test("broadcasts reach QQ's pages, and font changes reach every page", () => {
    const own = fakePage("app://.");
    const web = fakePage("https://pd.qq.com");
    const closed = fakePage("app://.", true);
    electron.contents.push(own, web, closed);
    main.broadcast("clovernt:ui:plugins-changed");
    main.broadcastToAll(
        "clovernt:ui:fonts-changed",
        {
            ui: emptyChoice(),
            mono: emptyChoice(),
        },
    );
    assert.deepEqual(own.sent.map(([channel]) => channel), ["clovernt:ui:plugins-changed", "clovernt:ui:fonts-changed"]);
    assert.deepEqual(web.sent.map(([channel]) => channel), ["clovernt:ui:fonts-changed"]);
    assert.deepEqual(closed.sent, []);
});

void test("built framework bundles match native runtime expected filenames and inline MAIN_WORLD_BOOTSTRAP", () => {
    const fwDir = resolve(import.meta.dirname, "../dist/framework");
    for (const expected of [
        "clovernt-main.cjs",
        "clovernt-debug.cjs",
        "electron-headless.js",
        "clovernt-preload.cjs",
        "clovernt-renderer.js",
    ]) {
        assert.ok(fs.existsSync(join(fwDir, expected)), `dist/framework/${expected} exists`);
    }
    const builtPreload = join(fwDir, "clovernt-preload.cjs");
    const code = fs.readFileSync(builtPreload, "utf8");
    assert.ok(!/\bMAIN_WORLD_BOOTSTRAP\b/.test(code), "MAIN_WORLD_BOOTSTRAP must be replaced at build time");
    assert.ok(code.includes("__cloverntLoadRendererEntries__"), "inlined main-world bootstrap code is present in preload bundle");
});
