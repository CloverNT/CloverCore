import type { ActiveJsUnit, CloverBinding } from "../packages/main/src/binding";
import type { PreloadEntry, RendererEntry } from "../packages/protocol/src/ipc";
import type { CloverLogger } from "../packages/sdk/src/shared/log";
import assert from "node:assert/strict";
import fs from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import vm from "node:vm";
import { bundleCjs } from "./helpers/build.ts";
import { after, before, test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);

type EsmRuntimeEntry = typeof import("./entries/esm-runtime.ts");

type PreloadCleanup = () => unknown;
type PreloadResult = PreloadCleanup | Promise<PreloadCleanup>;

interface RunContext {
    log: () => unknown;
    invoke: () => Promise<void>;
    send: (...args: unknown[]) => void;
    on: () => () => void;
}

type SandboxRequire = (id: string) => unknown;
type SandboxFactory = (hostRequire: SandboxRequire, ctx: RunContext) => PreloadResult | undefined;

interface RecordingContext {
    sent: unknown[][];
    ctx: RunContext;
}

let scratch: string;
let helpers: EsmRuntimeEntry;

before(async () => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-esm-runtime-"));
    const fakeElectron = join(scratch, "node_modules", "electron", "index.js");
    fs.mkdirSync(join(scratch, "node_modules", "electron"), { recursive: true });
    fs.writeFileSync(fakeElectron, [
        "const handlers = new Map();",
        "const listeners = new Map();",
        "module.exports = {",
        "  __handlers: handlers,",
        "  __listeners: listeners,",
        "  app: { on() {}, whenReady: () => Promise.resolve(), isReady: () => true },",
        "  BrowserWindow: { getAllWindows: () => [] },",
        "  ipcMain: {",
        "    handle(ch, fn) { handlers.set(ch, fn); },",
        "    on(ch, fn) { listeners.set(ch, fn); },",
        "    removeHandler(ch) { handlers.delete(ch); },",
        "  },",
        "  protocol: { registerSchemesAsPrivileged() {} },",
        "  session: { defaultSession: { protocol: { handle() {} } } },",
        "  webContents: { getAllWebContents: () => [] },",
        "};",
    ].join("\n"));

    const bundle = await bundleCjs({
        entry: join(import.meta.dirname, "entries", "esm-runtime.ts"),
        outDir: scratch,
        name: "esm-helpers",
    });
    helpers = require(bundle) as EsmRuntimeEntry;
});

after(() => {
    fs.rmSync(scratch, { recursive: true, force: true });
});

void test("detectFileFormat handles extensions, package.json type, clover.json format, and typeless JS syntax", () => {
    const pluginDir = fs.mkdtempSync(join(scratch, "fmt-"));
    const mjsFile = join(pluginDir, "a.mjs");
    const cjsFile = join(pluginDir, "b.cjs");
    const esmJs = join(pluginDir, "esm.js");
    const cjsJs = join(pluginDir, "cjs.js");

    assert.equal(helpers.detectFileFormat(mjsFile, "module.exports = 1;", { pluginDir }), "esm");
    assert.equal(helpers.detectFileFormat(cjsFile, "export const x = 1;", { pluginDir }), "cjs");
    assert.equal(helpers.detectFileFormat(esmJs, "import { definePlugin } from '@clovernt/sdk';\nexport default definePlugin(() => {});", { pluginDir }), "esm");
    assert.equal(helpers.detectFileFormat(esmJs, "const url = import.meta.url;\nconsole.log(url);", { pluginDir }), "esm");
    assert.equal(helpers.detectFileFormat(esmJs, "await Promise.resolve();", { pluginDir }), "esm");
    assert.equal(helpers.detectFileFormat(cjsJs, "exports.onLoad = function() {};", { pluginDir }), "cjs");
    assert.equal(helpers.detectFileFormat(cjsJs, "console.log('side effect');", { pluginDir, manifestFormat: "esm" }), "esm");

    fs.writeFileSync(join(pluginDir, "package.json"), JSON.stringify({ type: "module" }));
    assert.equal(helpers.detectFileFormat(cjsJs, "console.log('pkg module');", { pluginDir }), "esm");
});

void test("compilePreloadBundle preserves ESM live bindings, circular imports, SDK imports, electron externals, and import.meta", () => {
    const coreDir = resolve(import.meta.dirname, "..", "..");
    const pluginDir = fs.mkdtempSync(join(scratch, "preload-plugin-"));

    fs.writeFileSync(join(pluginDir, "circle-a.js"), [
        "import { readFromA } from './circle-b.js';",
        "export let count = 10;",
        "export function bump() { count += 5; return count; }",
        "export function tag() { return 'circle-ok'; }",
        "export const fromB = readFromA();",
    ].join("\n"));

    fs.writeFileSync(join(pluginDir, "circle-b.js"), [
        "import { tag } from './circle-a.js';",
        "export function readFromA() { return tag(); }",
    ].join("\n"));

    fs.writeFileSync(join(pluginDir, "data.json"), JSON.stringify({ magic: 99 }));

    fs.writeFileSync(join(pluginDir, "preload.mjs"), [
        "import { contextBridge } from 'electron';",
        "import { Peers, ChatType } from '@clovernt/sdk';",
        "import { count, bump, fromB } from './circle-a.js';",
        "import data from './data.json';",
        "export default function(ctx) {",
        "  const before = count;",
        "  const after = bump();",
        "  const liveAfter = count;",
        "  const peer = Peers.group(12345);",
        "  contextBridge.exposeInMainWorld('probeApi', {",
        "    before,",
        "    after,",
        "    liveAfter,",
        "    fromB,",
        "    magic: data.magic,",
        "    isGroup: peer.chatType === ChatType.Group,",
        "    metaUrl: import.meta.url,",
        "    hasCtxLog: typeof ctx.log === 'function',",
        "  });",
        "}",
    ].join("\n"));

    const code = helpers.compilePreloadBundle({
        ownerKey: "DemoPlugin",
        pluginDir,
        entryPath: join(pluginDir, "preload.mjs"),
        coreDir,
        epoch: 1,
    });

    const exposed: Record<string, Record<string, unknown>> = {};
    const sandboxRequire: SandboxRequire = (id: string) => {
        if (id === "electron") {
            return {
                contextBridge: {
                    exposeInMainWorld(name: string, val: Record<string, unknown>) {
                        exposed[name] = val;
                    },
                },
            };
        }
        throw new Error(`unexpected sandbox require: ${id}`);
    };

    const factory = vm.runInNewContext(code, { Object, Promise, JSON, console }) as SandboxFactory;
    void factory(sandboxRequire, {
        log: () => ({}),
        invoke: async () => {
        },
        send: () => {
        },
        on: () => noopUnsubscribe,
    });

    assert.deepEqual({ ...exposed.probeApi }, {
        before: 10,
        after: 15,
        liveAfter: 15,
        fromB: "circle-ok",
        magic: 99,
        isGroup: true,
        metaUrl: "clover://plugin/DemoPlugin/preload.mjs",
        hasCtxLog: true,
    });
});

function rejectSandboxRequire(id: string): never {
    throw new Error(`unexpected sandbox require: ${id}`);
}

function noopUnsubscribe(): void {
}

function runPreload(files: Record<string, string>, entryName: string, ctx: RunContext): PreloadResult | undefined {
    const coreDir = resolve(import.meta.dirname, "..", "..");
    const pluginDir = fs.mkdtempSync(join(scratch, "preload-run-"));
    for (const [name, source] of Object.entries(files)) {
        fs.writeFileSync(join(pluginDir, name), source);
    }
    const code = helpers.compilePreloadBundle({
        ownerKey: "LifecyclePlugin",
        pluginDir,
        entryPath: join(pluginDir, entryName),
        coreDir,
        epoch: 1,
    });
    const factory = vm.runInNewContext(code, { Object, Promise, JSON, console }) as SandboxFactory;
    return factory(rejectSandboxRequire, ctx);
}

function recordingContext(): RecordingContext {
    const sent: unknown[][] = [];
    return {
        sent,
        ctx: {
            log: () => ({}),
            invoke: async () => {
            },
            send: (...args: unknown[]) => {
                sent.push(args);
            },
            on: () => noopUnsubscribe,
        },
    };
}

void test("preload function entry returns its cleanup function", () => {
    const { sent, ctx } = recordingContext();
    const result = runPreload({
        "preload.mjs": [
            "export default function(ctx) {",
            "  ctx.send('loaded');",
            "  return () => ctx.send('cleaned');",
            "}",
        ].join("\n"),
    }, "preload.mjs", ctx);

    assert.deepEqual(sent, [
        ["loaded"],
    ]);
    assert.deepEqual(typeof result, "function");
    assert.notEqual(result, undefined);
    assert.notEqual(result instanceof Promise, true);
    if (typeof result !== "function") {
        throw new TypeError("expected cleanup function");
    }
    result();
    assert.deepEqual(sent, [
        ["loaded"],
        ["cleaned"],
    ]);
});

void test("preload entry may return a promise resolving to its cleanup", async () => {
    const { sent, ctx } = recordingContext();
    const result = runPreload({
        "preload.mjs": [
            "export default async function(ctx) {",
            "  await Promise.resolve();",
            "  ctx.send('loaded');",
            "  return () => ctx.send('cleaned');",
            "}",
        ].join("\n"),
    }, "preload.mjs", ctx);

    const cleanup = await result;
    assert.deepEqual(typeof cleanup, "function");
    assert.deepEqual(sent, [
        ["loaded"],
    ]);
    if (typeof cleanup !== "function") {
        throw new TypeError("expected cleanup function");
    }
    cleanup();
    assert.deepEqual(sent, [
        ["loaded"],
        ["cleaned"],
    ]);
});

void test("preload object entry runs onLoad cleanup and onUnload", async () => {
    const { sent, ctx } = recordingContext();
    const result = runPreload({
        "preload.mjs": [
            "let api;",
            "export default {",
            "  onLoad(ctx) {",
            "    api = ctx;",
            "    ctx.send('load');",
            "    return () => ctx.send('load-cleanup');",
            "  },",
            "  onUnload() { api.send('unload'); },",
            "}",
        ].join("\n"),
    }, "preload.mjs", ctx);

    assert.deepEqual(sent, [
        ["load"],
    ]);
    assert.notEqual(result, undefined);
    const disposable = result as PreloadCleanup;
    await disposable();
    assert.deepEqual(sent, [
        ["load"],
        ["load-cleanup"],
        ["unload"],
    ]);
});

void test("preload entry with top-level await is dispatched after its module resolves", async () => {
    const { sent, ctx } = recordingContext();
    const result = runPreload({
        "dep.mjs": [
            "export const ready = await Promise.resolve(7);",
        ].join("\n"),
        "preload.mjs": [
            "import { ready } from './dep.mjs';",
            "export default function(ctx) { ctx.send('entry', ready); }",
        ].join("\n"),
    }, "preload.mjs", ctx);

    await result;
    assert.deepEqual(sent, [
        ["entry", 7],
    ]);
});

void test("preload entry without top-level await still awaits a top-level-await dependency", async () => {
    const { sent, ctx } = recordingContext();
    const result = runPreload({
        "dep.mjs": [
            "export const ready = await Promise.resolve('dep-ready');",
        ].join("\n"),
        "preload.mjs": [
            "import { ready } from './dep.mjs';",
            "export function value() { return ready; }",
            "export default function(ctx) { ctx.send('entry', value()); }",
        ].join("\n"),
    }, "preload.mjs", ctx);

    await result;
    assert.deepEqual(sent, [
        ["entry", "dep-ready"],
    ]);
});

void test("preload dynamic import resolves to the imported module namespace", async () => {
    const { sent, ctx } = recordingContext();
    const result = runPreload({
        "dep.mjs": [
            "export const value = 'dynamic';",
        ].join("\n"),
        "preload.mjs": [
            "export default async function(ctx) {",
            "  const mod = await import('./dep.mjs');",
            "  ctx.send('dyn', mod.value);",
            "}",
        ].join("\n"),
    }, "preload.mjs", ctx);

    await result;
    assert.deepEqual(sent, [
        ["dyn", "dynamic"],
    ]);
});

void test("preload top-level-await modules in a cycle fail at compile time", () => {
    const coreDir = resolve(import.meta.dirname, "..", "..");
    const pluginDir = fs.mkdtempSync(join(scratch, "preload-tla-cycle-"));
    fs.writeFileSync(join(pluginDir, "a.mjs"), [
        "import { b } from './b.mjs';",
        "export const a = 'a';",
        "export const both = () => a + b;",
        "await Promise.resolve();",
    ].join("\n"));
    fs.writeFileSync(join(pluginDir, "b.mjs"), [
        "import { a } from './a.mjs';",
        "export const b = 'b';",
        "export const seen = () => a;",
        "await Promise.resolve();",
    ].join("\n"));

    assert.throws(() => helpers.compilePreloadBundle({
        ownerKey: "LifecyclePlugin",
        pluginDir,
        entryPath: join(pluginDir, "a.mjs"),
        coreDir,
        epoch: 1,
    }), /top-level-await modules form a cycle/);
});

void test("preload CommonJS entry cannot require a top-level-await module", () => {
    const coreDir = resolve(import.meta.dirname, "..", "..");
    const pluginDir = fs.mkdtempSync(join(scratch, "preload-cjs-tla-"));
    fs.writeFileSync(join(pluginDir, "dep.mjs"), "export const ready = await Promise.resolve(1);\n");
    fs.writeFileSync(join(pluginDir, "preload.cjs"), "const dep = require('./dep.mjs');\nmodule.exports = () => dep;\n");

    assert.throws(() => helpers.compilePreloadBundle({
        ownerKey: "LifecyclePlugin",
        pluginDir,
        entryPath: join(pluginDir, "preload.cjs"),
        coreDir,
        epoch: 1,
    }), /cannot require top-level-await module/);
});

void test("resolveCloverUrlToFile serves active SDK and plugin files with @v<epoch> and blocks traversal", () => {
    const root = fs.mkdtempSync(join(scratch, "proto-"));
    const sdkDir = join(root, "sdk");
    const frameworkDir = join(root, "framework");
    const pluginDir = join(root, "plugins", "Alpha");
    const secretDir = join(root, "secret");
    fs.mkdirSync(join(sdkDir, "sdk"), { recursive: true });
    fs.mkdirSync(frameworkDir, { recursive: true });
    fs.mkdirSync(join(pluginDir, "ui"), { recursive: true });
    fs.mkdirSync(secretDir, { recursive: true });

    const sdkEntry = join(sdkDir, "index.js");
    const rendererEntry = join(frameworkDir, "clovernt-renderer.js");
    const uiEntry = join(pluginDir, "ui", "panel.js");
    const secretFile = join(secretDir, "token.txt");
    fs.writeFileSync(sdkEntry, "export {};");
    fs.writeFileSync(rendererEntry, "export {};");
    fs.writeFileSync(uiEntry, "export const ok = true;");
    fs.writeFileSync(secretFile, "top-secret");

    const getUnits = () => [
        {
            key: "Alpha#ui",
            name: "Alpha",
            directory: pluginDir,
            epoch: 3,
        },
    ];

    assert.equal(helpers.resolveCloverUrlToFile("clover://sdk/index.js", sdkDir, getUnits, frameworkDir), fs.realpathSync(sdkEntry));
    assert.equal(helpers.resolveCloverUrlToFile("clover://framework/clovernt-renderer.js", sdkDir, getUnits, frameworkDir), fs.realpathSync(rendererEntry));
    assert.equal(helpers.resolveCloverUrlToFile("clover://plugin/Alpha%23ui/@v3/ui/panel.js", sdkDir, getUnits, frameworkDir), fs.realpathSync(uiEntry));
    assert.equal(helpers.resolveCloverUrlToFile("clover://plugin/Alpha/ui/panel.js", sdkDir, getUnits, frameworkDir), fs.realpathSync(uiEntry));

    for (const bad of [
        "clover://plugin/Alpha%23ui/@v3/../../secret/token.txt",
        "clover://plugin/Alpha%23ui/%2e%2e/secret/token.txt",
        "clover://plugin/UnloadedPlugin/ui/panel.js",
        "clover://framework/../secret/token.txt",
        "clover://sdk/ ../secret/token.txt",
        "https://example.com/ui/panel.js",
    ]) {
        assert.equal(helpers.resolveCloverUrlToFile(bad, sdkDir, getUnits, frameworkDir), null, bad);
    }
});

void test("resolveBuiltinSdkFile generically resolves clover:* and @clovernt/sdk/* with builtins priority and sdk fallback", () => {
    const sdkDir = fs.mkdtempSync(join(scratch, "sdk-generic-"));
    fs.mkdirSync(join(sdkDir, "builtins"), { recursive: true });
    fs.mkdirSync(join(sdkDir, "shared"), { recursive: true });

    const ntSdk = join(sdkDir, "nt.js");
    const ntBuiltin = join(sdkDir, "builtins", "nt.js");
    const msgSdk = join(sdkDir, "msg.js");
    const customBuiltin = join(sdkDir, "builtins", "custom-mod.js");
    const customSdk = join(sdkDir, "extra-mod.js");
    const ambientDecl = join(sdkDir, "builtins", "ambient.d.js");
    const sharedWire = join(sdkDir, "shared", "wire.js");

    for (const f of [
        ntSdk,
        ntBuiltin,
        msgSdk,
        customBuiltin,
        customSdk,
        ambientDecl,
        sharedWire,
    ]) {
        fs.writeFileSync(f, "export {};\n");
    }

    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "clover:nt"), fs.realpathSync(ntBuiltin));
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "clover:msg"), fs.realpathSync(msgSdk));
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "clover:custom-mod"), fs.realpathSync(customBuiltin));
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "clover:extra-mod"), fs.realpathSync(customSdk));
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "@clovernt/sdk/nt"), fs.realpathSync(ntSdk));
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "@clovernt/sdk/shared/wire"), fs.realpathSync(sharedWire));
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "clover:ambient.d"), null);
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "clover:../outside"), null);
    assert.equal(helpers.resolveBuiltinSdkFile(sdkDir, "clover:missing"), null);
});

interface FakeElectronDouble {
    __handlers: Map<string, (event: unknown) => Promise<RendererEntry[]> | RendererEntry[]>;
    __listeners: Map<string, (event: { senderFrame: { origin: string }; returnValue?: PreloadEntry[] }) => void>;
}

void test("installPluginEntries emits preload and renderer entries in the exact topological order returned by getActiveJsUnits", async () => {
    const coreDir = fs.mkdtempSync(join(scratch, "core-order-"));
    fs.mkdirSync(join(coreDir, "framework"), { recursive: true });
    fs.writeFileSync(join(coreDir, "framework", "clovernt-renderer.js"), "// ui bootstrap\n");

    const pluginsRoot = fs.mkdtempSync(join(scratch, "plugins-order-"));
    const makeUnit = (name: string, opts: { preloadCode?: string; rendererCode?: string }): ActiveJsUnit => {
        const dir = join(pluginsRoot, name);
        fs.mkdirSync(dir, { recursive: true });
        let preloadPath: string | undefined;
        let rendererPath: string | undefined;
        if (opts.preloadCode) {
            preloadPath = join(dir, "preload.cjs");
            fs.writeFileSync(preloadPath, opts.preloadCode);
        }
        if (opts.rendererCode) {
            rendererPath = join(dir, "renderer.mjs");
            fs.writeFileSync(rendererPath, opts.rendererCode);
        }
        return {
            key: name,
            name,
            directory: dir,
            epoch: 0,
            preloadPath,
            rendererPath,
        };
    };

    const unitsInTopologicalOrder: ActiveJsUnit[] = [
        makeUnit("ChatFolders", {
            rendererCode: "export default () => {};\n",
        }),
        makeUnit("ThemeCore", {
            preloadCode: "module.exports = () => {};\n",
            rendererCode: "export default () => { globalThis.__cloverThemeCore = {}; };\n",
        }),
        makeUnit("QQ_OreUI", {
            preloadCode: "module.exports = () => {};\n",
            rendererCode: "export default () => {};\n",
        }),
        makeUnit("QQ_Telegram", {
            rendererCode: "export default () => {};\n",
        }),
        makeUnit("QQ_WinUI3", {
            rendererCode: "export default () => {};\n",
        }),
    ];

    const fakeElectronMod = require(join(scratch, "node_modules", "electron", "index.js")) as FakeElectronDouble;
    const binding = {
        coreDir,
        getActiveJsUnits: () => unitsInTopologicalOrder,
        setLifecycleHook: () => {},
    } as unknown as CloverBinding;
    const logger: CloverLogger = {
        debug: () => {},
        info: () => {},
        warn: () => {},
        error: (msg: string) => {
            throw new Error(`unexpected error log: ${msg}`);
        },
        fatal: (msg: string) => {
            throw new Error(`unexpected fatal log: ${msg}`);
        },
    };

    helpers.installPluginEntries(binding, logger);

    const trustedEvent: { senderFrame: { origin: string }; returnValue?: PreloadEntry[] } = {
        senderFrame: { origin: "app://." },
        returnValue: undefined,
    };
    const preloadListener = fakeElectronMod.__listeners.get(helpers.Channel.PreloadEntries);
    assert.equal(typeof preloadListener, "function");
    preloadListener?.(trustedEvent);
    assert.deepEqual(trustedEvent.returnValue?.map(entry => entry.name), ["ThemeCore", "QQ_OreUI"]);

    const rendererHandler = fakeElectronMod.__handlers.get(helpers.Channel.RendererEntries);
    assert.equal(typeof rendererHandler, "function");
    const rendererEntries = await rendererHandler!(trustedEvent);
    assert.deepEqual(rendererEntries.map(entry => entry.name), [
        "clovernt-ui",
        "ChatFolders",
        "ThemeCore",
        "QQ_OreUI",
        "QQ_Telegram",
        "QQ_WinUI3",
    ]);
    assert.deepEqual(rendererEntries[0], {
        name: "clovernt-ui",
        mode: "esm",
        moduleUrl: "clover://framework/clovernt-renderer.js",
        epoch: 0,
    });
});
