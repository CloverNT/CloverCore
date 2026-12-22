import type { PluginActionResult, PluginScan } from "../packages/protocol/src/clovernt.gen";
import type { PluginActionRequest } from "../packages/protocol/src/ipc";
import type { TestContext } from "./helpers/node-test.ts";
import assert from "node:assert/strict";
import { Buffer } from "node:buffer";
import fs from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { bundleCjs } from "./helpers/build.ts";
import { after, before, test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);

type PluginsEntry = typeof import("./entries/plugins.ts");

/** The parts of the native binding that the plugin listing and actions touch. */
type PluginBinding = Parameters<PluginsEntry["collectPlugins"]>[0];

function binding(pluginsDir: string, pluginManager: Partial<PluginBinding["pluginManager"]>): PluginBinding {
    return {
        pluginsDir,
        pluginManager: pluginManager as PluginBinding["pluginManager"],
    } as PluginBinding;
}

function scan(name: string, fields: Partial<PluginScan> = {}): PluginScan {
    return {
        name,
        type: "cloverjs",
        loaded: false,
        disabled: false,
        unloadable: true,
        builtin: false,
        passive: false,
        ...fields,
    };
}

function lifecycle(count: number = 0): PluginActionResult {
    return { ok: true, error: "", count };
}

const png = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR42mP4//8/AAX+Av4zEpUUAAAAAElFTkSuQmCC", "base64");
const jpeg = Buffer.from("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAf/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFAEBAAAAAAAAAAAAAAAAAAAAAP/EABQRAQAAAAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/AL+AD//Z", "base64");
const webp = Buffer.from("UklGRiQAAABXRUJQVlA4IBgAAAAwAQCdASoBAAEAAUAmJaQAA3AA/vz0AAA=", "base64");

let scratch: string;
let collectPlugins: PluginsEntry["collectPlugins"];
let runPluginAction: PluginsEntry["runPluginAction"];
before(async () => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-plugins-"));
    const bundle = await bundleCjs({
        entry: join(import.meta.dirname, "entries", "plugins.ts"),
        outDir: scratch,
        name: "main",
    });
    ({ collectPlugins, runPluginAction } = require(bundle) as PluginsEntry);
});
after(() => fs.rmSync(scratch, { recursive: true, force: true }));

function fixture() {
    const pluginsDir = fs.mkdtempSync(join(scratch, "plugins-"));
    const root = join(pluginsDir, "Greeting");
    fs.mkdirSync(root);
    const scan = [
        {
            name: "cloverjs:Greeting",
            type: "cloverjs",
            loaded: true,
            disabled: false,
            unloadable: true,
            builtin: false,
            passive: false,
        },
        {
            name: "CloverCore",
            type: "core",
            loaded: true,
            disabled: false,
            unloadable: false,
            builtin: true,
            passive: false,
        },
    ];
    const env = binding(pluginsDir, {
        scan: () => scan,
    });
    const item = (extra: Record<string, unknown> = {}) => {
        fs.writeFileSync(join(root, "clover.json"), JSON.stringify({
            name: "Greeting",
            type: "js",
            entry: "main.js",
            ...extra,
        }));
        const plugins = collectPlugins(env);
        assert.equal(plugins.length, 1, "builtin plugins are not listed");
        return plugins[0];
    };
    return { root, item };
}

void test("manifest fields the native scan lacks are merged into the plugin item", () => {
    const { item } = fixture();
    const plugin = item({
        rendererEntry: "renderer.js",
        dependencies: { Base: "*", Other: "^1.2.0" },
        optionalDependencies: { Extra: ">=2" },
    });
    assert.equal(plugin.id, "cloverjs:Greeting");
    assert.equal(plugin.name, "Greeting");
    assert.equal(plugin.kind, "js");
    assert.deepEqual(plugin.entries, ["main", "renderer"]);
    assert.deepEqual(plugin.dependencies, [
        { name: "Base", version: undefined, optional: false },
        { name: "Other", version: "^1.2.0", optional: false },
        { name: "Extra", version: ">=2", optional: true },
    ]);
});

void test("a relative raster logo produces a MIME-matched data URL", () => {
    const { root, item } = fixture();
    fs.mkdirSync(join(root, "assets"));
    for (const [ext, mime, bytes] of [
        ["PNG", "png", png],
        ["jpg", "jpeg", jpeg],
        ["jpeg", "jpeg", jpeg],
        ["webp", "webp", webp],
    ] as Array<[string, string, Buffer]>) {
        const name = `assets/icon.${ext}`;
        fs.writeFileSync(join(root, name), bytes);
        assert.equal(item({ logo: `./${name}` }).logoDataUrl, `data:image/${mime};base64,${bytes.toString("base64")}`);
    }
});

void test("missing, invalid, non-raster or oversized logos leave the plugin without one", () => {
    const { root, item } = fixture();
    fs.writeFileSync(join(root, "fake.png"), "<svg xmlns='http://www.w3.org/2000/svg'/>");
    fs.writeFileSync(join(root, "wrong.jpeg"), png);
    fs.writeFileSync(join(root, "too-large.png"), Buffer.concat([
        png,
        Buffer.alloc(256 * 1024 + 1 - png.length),
    ]));
    fs.writeFileSync(join(root, "empty.png"), "");
    fs.writeFileSync(join(root, "forbidden.svg"), png);
    fs.mkdirSync(join(root, "directory.png"));
    for (const invalid of [
        undefined,
        null,
        "",
        {},
        3,
        "missing.png",
        "fake.png",
        "wrong.jpeg",
        "too-large.png",
        "empty.png",
        "directory.png",
        "forbidden.svg",
    ]) {
        assert.equal(item({ logo: invalid }).logoDataUrl, undefined, JSON.stringify(invalid));
    }
});

void test("paths that leave the plugin directory are rejected before any file access", (t: TestContext) => {
    const { root, item } = fixture();
    const realpath = t.mock.method(fs, "realpathSync");
    for (const invalid of [
        "../other/icon.png",
        "assets/../icon.png",
        String.raw`..\other\icon.png`,
        join(root, "icon.png"),
        "/tmp/icon.png",
        "https://example.invalid/icon.png",
        "file:///icon.png",
        "data:image/png;base64,icon.png",
        String.raw`\\server\share\icon.png`,
        String.raw`C:\icon.png`,
        "C:icon.png",
        "icon:stream.png",
    ]) {
        assert.equal(item({ logo: invalid }).logoDataUrl, undefined, invalid);
    }
    assert.equal(realpath.mock.callCount(), 0);
});

void test("directory links cannot redirect logo reads", () => {
    const { root, item } = fixture();
    const other = fs.mkdtempSync(join(scratch, "sibling-"));
    fs.writeFileSync(join(other, "icon.png"), png);
    fs.symlinkSync(other, join(root, "redirect"), process.platform === "win32"
        ? "junction"
        : "dir");
    assert.equal(item({ logo: "redirect/icon.png" }).logoDataUrl, undefined);
});

void test("file symlinks cannot redirect logo reads", (t: TestContext) => {
    const { root, item } = fixture();
    const other = join(scratch, "other.png");
    fs.writeFileSync(other, png);
    try {
        fs.symlinkSync(other, join(root, "icon.png"), "file");
    }
    catch (error) {
        const code = error instanceof Error && "code" in error
            ? String(error.code)
            : "";
        if (process.platform === "win32" && code === "EPERM") {
            return t.skip("File symlink creation requires Windows Developer Mode or privilege");
        }
        throw error;
    }
    assert.equal(item({ logo: "icon.png" }).logoDataUrl, undefined);
});

void test("missing or malformed clover.json falls back to scan metadata without failing collectPlugins", () => {
    const pluginsDir = fs.mkdtempSync(join(scratch, "plugins-broken-"));
    const brokenRoot = join(pluginsDir, "Broken");
    fs.mkdirSync(brokenRoot);
    fs.writeFileSync(join(brokenRoot, "clover.json"), "{not-valid-json");

    const env = binding(pluginsDir, {
        scan: () => [
            scan("cloverjs:Broken"),
            scan("ext:NoDiskManifest", { type: "ext", loaded: true }),
        ],
    });

    const items = collectPlugins(env);
    assert.equal(items.length, 2);
    assert.deepEqual(items.map(p => ({ id: p.id, entries: p.entries, dependencies: p.dependencies })), [
        { id: "ext:NoDiskManifest", entries: [], dependencies: [] },
        { id: "cloverjs:Broken", entries: [], dependencies: [] },
    ]);
});

void test("runPluginAction validates action kind and plugin name", () => {
    const calls: unknown[][] = [];
    const env = binding(scratch, {
        loadWithResult: (name: string) => {
            calls.push(["load", name]);
            return lifecycle();
        },
        unloadWithResult: (name: string) => {
            calls.push(["unload", name]);
            return lifecycle();
        },
        reloadWithResult: (name: string) => {
            calls.push(["reload", name]);
            return lifecycle();
        },
        enableWithResult: (name: string) => {
            calls.push(["enable", name]);
            return lifecycle();
        },
        disableWithResult: (name: string) => {
            calls.push(["disable", name]);
            return lifecycle();
        },
        rescanWithResult: () => {
            calls.push(["rescan"]);
            return lifecycle(2);
        },
    });

    assert.deepEqual(runPluginAction(env, { action: "rescan" }), { ok: true, error: "", count: 2 });
    assert.deepEqual(runPluginAction(env, { action: "reload", name: "cloverjs:Greeting" }), {
        ok: true,
        error: "",
        count: 0,
    });
    assert.deepEqual(runPluginAction(env, { action: "disable", name: "cloverjs:Greeting" }), {
        ok: true,
        error: "",
        count: 0,
    });
    assert.deepEqual(runPluginAction(env, { action: "enable", name: "cloverjs:Greeting" }), {
        ok: true,
        error: "",
        count: 0,
    });
    assert.deepEqual(calls, [
        ["rescan"],
        ["reload", "cloverjs:Greeting"],
        ["disable", "cloverjs:Greeting"],
        ["enable", "cloverjs:Greeting"],
    ]);

    assert.throws(() => runPluginAction(env, { action: "__proto__", name: "x" } as unknown as PluginActionRequest), TypeError);
    assert.throws(() => runPluginAction(env, { action: "load", name: "" }), TypeError);
});

void test("mixed plugins map clovermixed to kind 'mixed' and aggregate active platform unit entries", () => {
    const pluginsDir = fs.mkdtempSync(join(scratch, "plugins-mixed-"));
    const root = join(pluginsDir, "HybridDemo");
    fs.mkdirSync(root);

    let currentPlatform: string = process.platform;
    if (process.platform === "win32")
        currentPlatform = "windows";
    else if (process.platform === "darwin")
        currentPlatform = "macos";
    const otherPlatform = currentPlatform === "windows"
        ? "linux"
        : "windows";

    fs.writeFileSync(
        join(root, "clover.json"),
        JSON.stringify({
            name: "HybridDemo",
            type: "mixed",
            plugins: [
                {
                    id: "ui",
                    type: "js",
                    rendererEntry: "dist/renderer.js",
                    entry: "dist/main.js",
                },
                {
                    id: "core",
                    type: "native",
                    entry: "bin/core.dll",
                    platform: currentPlatform,
                },
                {
                    id: "foreign-preload",
                    type: "js",
                    preloadEntry: "dist/preload.js",
                    platform: otherPlatform,
                },
            ],
            dependencies: { CoreHelper: "^1.0.0" },
        }),
    );

    const calls: unknown[][] = [];
    const env = binding(pluginsDir, {
        scan: () => [
            scan("clovermixed:HybridDemo", {
                type: "clovermixed",
                version: "1.2.0",
                author: "CloverNT",
                description: "Native + JS hybrid plugin",
                loaded: true,
            }),
        ],
        loadWithResult: (name: string) => {
            calls.push(["load", name]);
            return lifecycle();
        },
        unloadWithResult: (name: string) => {
            calls.push(["unload", name]);
            return lifecycle();
        },
        reloadWithResult: (name: string) => {
            calls.push(["reload", name]);
            return lifecycle();
        },
        rescanWithResult: () => lifecycle(1),
    });

    const items = collectPlugins(env);
    assert.equal(items.length, 1);
    const [mixed] = items;
    assert.equal(mixed.id, "clovermixed:HybridDemo");
    assert.equal(mixed.name, "HybridDemo");
    assert.equal(mixed.type, "clovermixed");
    assert.equal(mixed.kind, "mixed");
    assert.deepEqual(mixed.entries, ["native", "main", "renderer"]);
    assert.deepEqual(mixed.dependencies, [
        { name: "CoreHelper", version: "^1.0.0", optional: false },
    ]);

    assert.deepEqual(runPluginAction(env, { action: "reload", name: "clovermixed:HybridDemo" }), {
        ok: true,
        error: "",
        count: 0,
    });
    assert.deepEqual(calls, [
        ["reload", "clovermixed:HybridDemo"],
    ]);
});

void test("collectPlugins reflects .disabled marker file and orders active plugins before disabled ones", () => {
    const pluginsDir = fs.mkdtempSync(join(scratch, "plugins-disabled-"));
    const alphaDir = join(pluginsDir, "Alpha");
    const betaDir = join(pluginsDir, "Beta");
    fs.mkdirSync(alphaDir);
    fs.mkdirSync(betaDir);
    fs.writeFileSync(join(alphaDir, "clover.json"), JSON.stringify({ name: "Alpha", type: "js", entry: "index.js" }));
    fs.writeFileSync(join(betaDir, "clover.json"), JSON.stringify({ name: "Beta", type: "js", entry: "index.js" }));
    fs.writeFileSync(join(alphaDir, ".disabled"), "");

    const env = binding(pluginsDir, {
        scan: () => [
            scan("cloverjs:Alpha", { disabled: true }),
            scan("cloverjs:Beta", { loaded: true, disabled: false }),
        ],
    });

    const items = collectPlugins(env);
    assert.deepEqual(
        items.map(p => ({ name: p.name, loaded: p.loaded, disabled: p.disabled })),
        [
            { name: "Beta", loaded: true, disabled: false },
            { name: "Alpha", loaded: false, disabled: true },
        ],
    );
});
