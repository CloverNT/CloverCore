const assert = require("node:assert/strict");
const { Buffer } = require("node:buffer");
const fs = require("node:fs");
const { tmpdir } = require("node:os");
const { join, resolve } = require("node:path");
const { after, before, test } = require("node:test");
const { buildSync } = require("esbuild");

const png = Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR42mP4//8/AAX+Av4zEpUUAAAAAElFTkSuQmCC", "base64");
const jpeg = Buffer.from("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAf/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFAEBAAAAAAAAAAAAAAAAAAAAAP/EABQRAQAAAAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/AL+AD//Z", "base64");
const webp = Buffer.from("UklGRiQAAABXRUJQVlA4IBgAAAAwAQCdASoBAAEAAUAmJaQAA3AA/vz0AAA=", "base64");

let scratch;
let collectPlugins;
let runPluginAction;
before(() => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-plugins-"));
    const bundle = join(scratch, "main.cjs");
    buildSync({
        stdin: {
            resolveDir: resolve(__dirname, "../src/main"),
            contents: "export {collectPlugins, runPluginAction} from \"./plugins\";",
        },
        platform: "node",
        bundle: true,
        outfile: bundle,
        format: "cjs",
    });
    ({ collectPlugins, runPluginAction } = require(bundle));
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
            unloadable: true,
            builtin: false,
            passive: false,
        },
        {
            name: "CloverCore",
            type: "core",
            loaded: true,
            unloadable: false,
            builtin: true,
            passive: false,
        },
    ];
    const binding = {
        pluginsDir,
        pluginManager: {
            scan: () => scan,
        },
    };
    const item = (extra = {}) => {
        fs.writeFileSync(join(root, "clover.json"), JSON.stringify({
            name: "Greeting",
            type: "js",
            entry: "main.js",
            ...extra,
        }));
        const plugins = collectPlugins(binding);
        assert.equal(plugins.length, 1, "builtin plugins are not listed");
        return plugins[0];
    };
    return { root, item };
}

test("manifest fields the native scan lacks are merged into the plugin item", () => {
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

test("a relative raster logo produces a MIME-matched data URL", () => {
    const { root, item } = fixture();
    fs.mkdirSync(join(root, "assets"));
    for (const [ext, mime, bytes] of [
        ["PNG", "png", png],
        ["jpg", "jpeg", jpeg],
        ["jpeg", "jpeg", jpeg],
        ["webp", "webp", webp],
    ]) {
        const name = `assets/icon.${ext}`;
        fs.writeFileSync(join(root, name), bytes);
        assert.equal(item({ logo: `./${name}` }).logoDataUrl, `data:image/${mime};base64,${bytes.toString("base64")}`);
    }
});

test("missing, invalid, non-raster or oversized logos leave the plugin without one", () => {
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

test("paths that leave the plugin directory are rejected before any file access", t => {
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

test("directory links cannot redirect logo reads", () => {
    const { root, item } = fixture();
    const other = fs.mkdtempSync(join(scratch, "sibling-"));
    fs.writeFileSync(join(other, "icon.png"), png);
    fs.symlinkSync(other, join(root, "redirect"), process.platform === "win32"
        ? "junction"
        : "dir");
    assert.equal(item({ logo: "redirect/icon.png" }).logoDataUrl, undefined);
});

test("file symlinks cannot redirect logo reads", t => {
    const { root, item } = fixture();
    const other = join(scratch, "other.png");
    fs.writeFileSync(other, png);
    try {
        fs.symlinkSync(other, join(root, "icon.png"), "file");
    }
    catch (error) {
        if (process.platform === "win32" && error.code === "EPERM")
            return t.skip("File symlink creation requires Windows Developer Mode or privilege");
        throw error;
    }
    assert.equal(item({ logo: "icon.png" }).logoDataUrl, undefined);
});

test("missing or malformed clover.json falls back to scan metadata without failing collectPlugins", () => {
    const pluginsDir = fs.mkdtempSync(join(scratch, "plugins-broken-"));
    const brokenRoot = join(pluginsDir, "Broken");
    fs.mkdirSync(brokenRoot);
    fs.writeFileSync(join(brokenRoot, "clover.json"), "{not-valid-json");

    const binding = {
        pluginsDir,
        pluginManager: {
            scan: () => [
                {
                    name: "cloverjs:Broken",
                    type: "cloverjs",
                    loaded: false,
                    unloadable: true,
                    builtin: false,
                    passive: false,
                },
                {
                    name: "ext:NoDiskManifest",
                    type: "ext",
                    loaded: true,
                    unloadable: true,
                    builtin: false,
                    passive: false,
                },
            ],
        },
    };

    const items = collectPlugins(binding);
    assert.equal(items.length, 2);
    assert.deepEqual(items.map(p => ({ id: p.id, entries: p.entries, dependencies: p.dependencies })), [
        { id: "ext:NoDiskManifest", entries: [], dependencies: [] },
        { id: "cloverjs:Broken", entries: [], dependencies: [] },
    ]);
});

test("runPluginAction validates action kind and plugin name", () => {
    const calls = [];
    const binding = {
        pluginsDir: scratch,
        pluginManager: {
            loadWithResult: name => {
                calls.push(["load", name]);
                return { ok: true, error: "", count: 0 };
            },
            unloadWithResult: name => {
                calls.push(["unload", name]);
                return { ok: true, error: "", count: 0 };
            },
            reloadWithResult: name => {
                calls.push(["reload", name]);
                return { ok: true, error: "", count: 0 };
            },
            enableWithResult: name => {
                calls.push(["enable", name]);
                return { ok: true, error: "", count: 0 };
            },
            disableWithResult: name => {
                calls.push(["disable", name]);
                return { ok: true, error: "", count: 0 };
            },
            rescanWithResult: () => {
                calls.push(["rescan"]);
                return { ok: true, error: "", count: 2 };
            },
        },
    };

    assert.deepEqual(runPluginAction(binding, { action: "rescan" }), { ok: true, error: "", count: 2 });
    assert.deepEqual(runPluginAction(binding, { action: "reload", name: "cloverjs:Greeting" }), {
        ok: true,
        error: "",
        count: 0,
    });
    assert.deepEqual(runPluginAction(binding, { action: "disable", name: "cloverjs:Greeting" }), {
        ok: true,
        error: "",
        count: 0,
    });
    assert.deepEqual(runPluginAction(binding, { action: "enable", name: "cloverjs:Greeting" }), {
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

    assert.throws(() => runPluginAction(binding, null), TypeError);
    assert.throws(() => runPluginAction(binding, { action: "__proto__", name: "x" }), TypeError);
    assert.throws(() => runPluginAction(binding, { action: "load", name: "" }), TypeError);
});

test("mixed plugins map clovermixed to kind 'mixed' and aggregate active platform unit entries", () => {
    const pluginsDir = fs.mkdtempSync(join(scratch, "plugins-mixed-"));
    const root = join(pluginsDir, "HybridDemo");
    fs.mkdirSync(root);

    const currentPlatform = process.platform === "win32"
        ? "windows"
        : process.platform;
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

    const calls = [];
    const binding = {
        pluginsDir,
        pluginManager: {
            scan: () => [
                {
                    name: "clovermixed:HybridDemo",
                    type: "clovermixed",
                    version: "1.2.0",
                    author: "CloverNT",
                    description: "Native + JS hybrid plugin",
                    loaded: true,
                    unloadable: true,
                    builtin: false,
                    passive: false,
                },
            ],
            loadWithResult: name => {
                calls.push(["load", name]);
                return { ok: true, error: "", count: 0 };
            },
            unloadWithResult: name => {
                calls.push(["unload", name]);
                return { ok: true, error: "", count: 0 };
            },
            reloadWithResult: name => {
                calls.push(["reload", name]);
                return { ok: true, error: "", count: 0 };
            },
            rescanWithResult: () => ({ ok: true, error: "", count: 1 }),
        },
    };

    const items = collectPlugins(binding);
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

    assert.deepEqual(runPluginAction(binding, { action: "reload", name: "clovermixed:HybridDemo" }), {
        ok: true,
        error: "",
        count: 0,
    });
    assert.deepEqual(calls, [
        ["reload", "clovermixed:HybridDemo"],
    ]);
});

test("collectPlugins reflects .disabled marker file and orders active plugins before disabled ones", () => {
    const pluginsDir = fs.mkdtempSync(join(scratch, "plugins-disabled-"));
    const alphaDir = join(pluginsDir, "Alpha");
    const betaDir = join(pluginsDir, "Beta");
    fs.mkdirSync(alphaDir);
    fs.mkdirSync(betaDir);
    fs.writeFileSync(join(alphaDir, "clover.json"), JSON.stringify({ name: "Alpha", type: "js", entry: "index.js" }));
    fs.writeFileSync(join(betaDir, "clover.json"), JSON.stringify({ name: "Beta", type: "js", entry: "index.js" }));
    fs.writeFileSync(join(alphaDir, ".disabled"), "");

    const binding = {
        pluginsDir,
        pluginManager: {
            scan: () => [
                {
                    name: "cloverjs:Alpha",
                    type: "cloverjs",
                    loaded: false,
                    disabled: true,
                    unloadable: true,
                    builtin: false,
                    passive: false,
                },
                {
                    name: "cloverjs:Beta",
                    type: "cloverjs",
                    loaded: true,
                    disabled: false,
                    unloadable: true,
                    builtin: false,
                    passive: false,
                },
            ],
        },
    };

    const items = collectPlugins(binding);
    assert.deepEqual(
        items.map(p => ({ name: p.name, loaded: p.loaded, disabled: p.disabled })),
        [
            { name: "Beta", loaded: true, disabled: false },
            { name: "Alpha", loaded: false, disabled: true },
        ],
    );
});
