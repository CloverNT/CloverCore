const assert = require("node:assert/strict");
const fs = require("node:fs");
const { tmpdir } = require("node:os");
const { join, resolve } = require("node:path");
const { after, before, test } = require("node:test");
const vm = require("node:vm");
const { buildSync } = require("esbuild");

let scratch;
let helpers;

before(() => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-esm-runtime-"));
    const fakeElectron = join(scratch, "node_modules", "electron", "index.js");
    fs.mkdirSync(join(scratch, "node_modules", "electron"), { recursive: true });
    fs.writeFileSync(fakeElectron, [
        "module.exports = {",
        "  app: { on() {}, whenReady: () => Promise.resolve(), isReady: () => true },",
        "  protocol: { registerSchemesAsPrivileged() {} },",
        "  session: { defaultSession: { protocol: { handle() {} } } },",
        "};",
    ].join("\n"));

    const bundle = join(scratch, "esm-helpers.cjs");
    buildSync({
        stdin: {
            resolveDir: resolve(__dirname, "../src"),
            contents: [
                "export * from \"./main/module-format\";",
                "export * from \"./main/preload-compiler\";",
                "export { resolveCloverUrlToFile } from \"./main/protocol\";",
            ].join("\n"),
        },
        platform: "node",
        bundle: true,
        outfile: bundle,
        format: "cjs",
        external: ["electron"],
    });
    helpers = require(bundle);
});

after(() => fs.rmSync(scratch, { recursive: true, force: true }));

test("detectFileFormat handles extensions, package.json type, clover.json format, and typeless JS syntax", () => {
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

test("compilePreloadBundle preserves ESM live bindings, circular imports, SDK imports, electron externals, and import.meta", () => {
    const coreDir = resolve(__dirname, "..", "..");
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

    const exposed = {};
    const sandboxRequire = id => {
        if (id === "electron") {
            return {
                contextBridge: {
                    exposeInMainWorld(name, val) {
                        exposed[name] = val;
                    },
                },
            };
        }
        throw new Error(`unexpected sandbox require: ${id}`);
    };

    const factory = vm.runInNewContext(code, { Object, Promise, JSON, console });
    factory(sandboxRequire, {
        log: () => ({}),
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

function rejectSandboxRequire(id) {
    throw new Error(`unexpected sandbox require: ${id}`);
}

function noopUnsubscribe() {}

function runPreload(files, entryName, ctx) {
    const coreDir = resolve(__dirname, "..", "..");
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
    const factory = vm.runInNewContext(code, { Object, Promise, JSON, console });
    return factory(rejectSandboxRequire, ctx);
}

function recordingContext() {
    const sent = [];
    return {
        sent,
        ctx: {
            log: () => ({}),
            invoke: () => Promise.resolve(),
            send: (...args) => sent.push(args),
            on: () => noopUnsubscribe,
        },
    };
}

test("preload function entry returns its cleanup function", () => {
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
    assert.equal(typeof result, "function");
    result();
    assert.deepEqual(sent, [
        ["loaded"],
        ["cleaned"],
    ]);
});

test("preload entry may return a promise resolving to its cleanup", async () => {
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
    assert.equal(typeof cleanup, "function");
    assert.deepEqual(sent, [
        ["loaded"],
    ]);
    cleanup();
    assert.deepEqual(sent, [
        ["loaded"],
        ["cleaned"],
    ]);
});

test("preload object entry runs onLoad cleanup and onUnload", async () => {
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
    await result();
    assert.deepEqual(sent, [
        ["load"],
        ["load-cleanup"],
        ["unload"],
    ]);
});

test("preload entry with top-level await is dispatched after its module resolves", async () => {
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

test("preload entry without top-level await still awaits a top-level-await dependency", async () => {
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

test("preload dynamic import resolves to the imported module namespace", async () => {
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

test("preload top-level-await modules in a cycle fail at compile time", () => {
    const coreDir = resolve(__dirname, "..", "..");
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

test("preload CommonJS entry cannot require a top-level-await module", () => {
    const coreDir = resolve(__dirname, "..", "..");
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

test("resolveCloverUrlToFile serves active SDK and plugin files with @v<epoch> and blocks traversal", () => {
    const root = fs.mkdtempSync(join(scratch, "proto-"));
    const sdkDir = join(root, "sdk");
    const pluginDir = join(root, "plugins", "Alpha");
    const secretDir = join(root, "secret");
    fs.mkdirSync(join(sdkDir, "sdk"), { recursive: true });
    fs.mkdirSync(join(pluginDir, "ui"), { recursive: true });
    fs.mkdirSync(secretDir, { recursive: true });

    const sdkEntry = join(sdkDir, "sdk", "index.js");
    const uiEntry = join(pluginDir, "ui", "panel.js");
    const secretFile = join(secretDir, "token.txt");
    fs.writeFileSync(sdkEntry, "export {};");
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

    assert.equal(helpers.resolveCloverUrlToFile("clover://sdk/sdk/index.js", sdkDir, getUnits), fs.realpathSync(sdkEntry));
    assert.equal(helpers.resolveCloverUrlToFile("clover://plugin/Alpha%23ui/@v3/ui/panel.js", sdkDir, getUnits), fs.realpathSync(uiEntry));
    assert.equal(helpers.resolveCloverUrlToFile("clover://plugin/Alpha/ui/panel.js", sdkDir, getUnits), fs.realpathSync(uiEntry));

    for (const bad of [
        "clover://plugin/Alpha%23ui/@v3/../../secret/token.txt",
        "clover://plugin/Alpha%23ui/%2e%2e/secret/token.txt",
        "clover://plugin/UnloadedPlugin/ui/panel.js",
        "clover://sdk/ ../secret/token.txt",
        "https://example.com/ui/panel.js",
    ]) {
        assert.equal(helpers.resolveCloverUrlToFile(bad, sdkDir, getUnits), null, bad);
    }
});

test("resolveBuiltinSdkFile generically resolves clover:* and @clovernt/sdk/* with builtins priority and sdk fallback", () => {
    const sdkDir = fs.mkdtempSync(join(scratch, "sdk-generic-"));
    fs.mkdirSync(join(sdkDir, "sdk", "builtins"), { recursive: true });
    fs.mkdirSync(join(sdkDir, "shared"), { recursive: true });

    const ntSdk = join(sdkDir, "sdk", "nt.js");
    const ntBuiltin = join(sdkDir, "sdk", "builtins", "nt.js");
    const msgSdk = join(sdkDir, "sdk", "msg.js");
    const customBuiltin = join(sdkDir, "sdk", "builtins", "custom-mod.js");
    const customSdk = join(sdkDir, "sdk", "extra-mod.js");
    const ambientDecl = join(sdkDir, "sdk", "builtins", "ambient.d.js");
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
