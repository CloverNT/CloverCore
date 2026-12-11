import type { UserConfig } from "tsdown";
import { execFileSync, spawnSync } from "node:child_process";
import { cpSync, existsSync, mkdirSync, readdirSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import process from "node:process";
import { defineConfig } from "tsdown";

const root = import.meta.dirname;
const frameworkDist = join(root, "dist", "framework");
const sdkDist = join(root, "dist", "sdk");
const coreVersionScript = join(root, "..", "cmake", "Version.cmake");

const sdkTypes = join(root, "src", "sdk", "builtins", "ambient.d.ts");

/** Importing a stylesheet yields its source text instead of emitting a separate asset. */
const cssAsText = {
    name: "clovernt:css-as-text",
    resolveId(source: string, importer: string | undefined) {
        if (!source.endsWith(".css"))
            return;
        const path = importer === undefined
            ? join(root, source)
            : join(dirname(importer), source);
        // Keep the id from matching the built-in CSS pipeline.
        return `\0clovernt:css-text:${path}.js`;
    },
    load(id: string) {
        const prefix = "\0clovernt:css-text:";
        if (!id.startsWith(prefix))
            return;
        const path = id.slice(prefix.length, -".js".length);
        return `export default ${JSON.stringify(readFileSync(path, "utf8"))}`;
    },
};

/** The published manifest; versions come from the C++ side so the SDK always reports its core's version. */
function sdkManifest() {
    const version = coreVersion();

    return {
        name: "@clovernt/sdk",
        type: "module",
        version,
        description: "Type declarations and runtime proxies for CloverNT JavaScript plugins.",
        license: "SEE LICENSE IN LICENSE",
        repository: {
            type: "git",
            url: "git+https://github.com/CloverNT/CloverCore.git",
            directory: "framework",
        },
        publishConfig: {
            access: "public",
        },
        sideEffects: [
            "./sdk/runtime.js",
            "./sdk/plugin.js",
            "./sdk/builtins/*.js",
        ],
        exports: {
            ".": {
                types: "./sdk/index.d.ts",
                import: "./sdk/index.js",
                default: "./sdk/index.js",
            },
            "./builtins/*": {
                types: "./sdk/builtins/*.d.ts",
                import: "./sdk/builtins/*.js",
                default: "./sdk/builtins/*.js",
            },
            "./events": {
                types: "./sdk/events.d.ts",
                import: "./sdk/events.js",
                default: "./sdk/events.js",
            },
            "./msg": {
                types: "./sdk/msg.d.ts",
                import: "./sdk/msg.js",
                default: "./sdk/msg.js",
            },
            "./nt": {
                types: "./sdk/nt.d.ts",
                import: "./sdk/nt.js",
                default: "./sdk/nt.js",
            },
            "./plugin": {
                types: "./sdk/plugin.d.ts",
                import: "./sdk/plugin.js",
                default: "./sdk/plugin.js",
            },
            "./preload": {
                types: "./sdk/preload.d.ts",
                import: "./sdk/preload.js",
                default: "./sdk/preload.js",
            },
            "./runtime": {
                types: "./sdk/runtime.d.ts",
                import: "./sdk/runtime.js",
                default: "./sdk/runtime.js",
            },
        },
        main: "./sdk/index.js",
        types: "./sdk/index.d.ts",
        files: [
            "LICENSE",
            "README.md",
            "clovernt.gen.d.ts",
            "sdk",
        ],
        cloverCore: {
            version,
            commit: git(["rev-parse", "HEAD"]),
        },
        peerDependencies: {
            "@types/node": "*",
            electron: "*",
        },
        peerDependenciesMeta: {
            "@types/node": {
                optional: true,
            },
            electron: {
                optional: true,
            },
        },
    };
}

/**
 * Builds the renderer main-world bootstrap, takes its minified code and returns the compiler `define` that inlines it
 * into the preload bundle (`webFrame.executeJavaScript(MAIN_WORLD_BOOTSTRAP)`).
 */
async function mainWorldBootstrapDefine(): Promise<Record<string, string>> {
    // The nested build runs from this directory and would pick up this config again, so it runs without one.
    const { build } = await import("tsdown");
    const bundles = await build({
        config: false,
        cwd: root,
        entry: join(root, "src", "renderer", "runtime", "main-world.ts"),
        format: "iife",
        outExtensions: () => ({ js: ".js" }),
        globalName: "CloverntMainWorld",
        platform: "browser",
        target: "chrome140",
        minify: true,
        dts: false,
        sourcemap: false,
        clean: false,
        write: false,
        logLevel: "silent",
    });
    const code = bundles.bundles[0]?.chunks.find(chunk => chunk.type === "chunk")?.code;
    if (code === undefined) {
        throw new Error("Failed to build the main-world bootstrap");
    }
    return {
        MAIN_WORLD_BOOTSTRAP: JSON.stringify(code),
    };
}

function configDebug(name: string): UserConfig {
    return {
        entry: {
            [name]: join(root, "src", "debug", "headless-entry.ts"),
        },
        outDir: frameworkDist,
        clean: false,
        format: "cjs",
        platform: "node",
        target: "node24",
        deps: {
            neverBundle: [/^node:/],
        },
        minify: true,
        dts: false,
        sourcemap: false,
        tsconfig: "tsconfig.tsdown.json",
        outExtensions: () => ({ js: ".cjs" }),
    };
}

function configMain(name: string): UserConfig {
    return {
        entry: {
            [name]: join(root, "src", "main", "index.ts"),
        },
        outDir: frameworkDist,
        clean: false,
        format: "cjs",
        platform: "node",
        target: "node24",
        external: ["electron", /^node:/],
        minify: true,
        dts: false,
        sourcemap: false,
        // Skips tsdown's bundled declaration step; `build:dts` emits the SDK declarations instead.
        tsconfig: "tsconfig.tsdown.json",
        outExtensions: () => ({ js: ".cjs" }),
        hooks: {
            "build:prepare": prepareFramework,
        },
    };
}

/** The preload bundle injects the main-world bootstrap, so the bootstrap is built first and inlined via `define`. */
async function configPreload(name: string): Promise<UserConfig> {
    return {
        entry: {
            [name]: join(root, "src", "preload", "index.ts"),
        },
        outDir: frameworkDist,
        clean: false,
        format: "cjs",
        platform: "node",
        target: "node24",
        external: ["electron", /^node:/],
        minify: true,
        dts: false,
        sourcemap: false,
        // Skips tsdown's bundled declaration step; `build:dts` emits the SDK declarations instead.
        tsconfig: "tsconfig.tsdown.json",
        outExtensions: () => ({ js: ".cjs" }),
        define: await mainWorldBootstrapDefine(),
    };
}

function configRenderer(name: string): UserConfig {
    return {
        entry: {
            [name]: join(root, "src", "renderer", "index.ts"),
        },
        outDir: frameworkDist,
        clean: false,
        format: "iife",
        outExtensions: () => ({ js: ".js" }),
        // The script works in its own scope and publishes `clovernt` itself, so it exports no global binding.
        platform: "browser",
        target: "chrome140",
        // Rolldown's minifier mangles names the IIFE keeps for itself, so compression and reprinting run without it.
        minify: { mangle: false, compress: true, codegen: true },
        dts: false,
        sourcemap: false,
        plugins: [cssAsText],
        hooks: {
            "build:done": () => {
                const iifeOut = join(frameworkDist, `${name}.iife.js`);
                if (existsSync(iifeOut)) {
                    renameSync(iifeOut, join(frameworkDist, `${name}.js`));
                }
            },
        },
    };
}

/** The published SDK is the unbundled ESM tree under `dist/sdk/sdk` plus declarations and package files. */
function configSdk(): UserConfig {
    return {
        entry: moduleFiles(join(root, "src", "sdk")),
        root: join(root, "src"),
        outDir: sdkDist,
        clean: true,
        format: "es",
        platform: "neutral",
        target: "es2024",
        unbundle: true,
        minify: true,
        sourcemap: false,
        outExtensions: () => ({ js: ".js" }),
        dts: false,
        hooks: {
            "build:done": copySdkFiles,
        },
    };
}

/**
 * Emits the SDK declarations only, keeping their JSDoc so plugins can read them. Sources are copied out of the
 * framework's module graph first: there they would pick up the framework's own `electron` and sibling types.
 */
function configSdkDts(): UserConfig {
    // The declarations are all this target produces. A throwaway entry keeps tsdown running its hooks; it is removed
    // with the bundle it produces.
    return {
        entry: {
            "clovernt-dts": join(root, "src", "sdk", "plugin.ts"),
        },
        outDir: sdkDist,
        clean: false,
        format: "es",
        dts: false,
        hooks: {
            "build:done": () => {
                emitSdkDts();
                for (const file of readdirSync(sdkDist)) {
                    if (file.startsWith("clovernt-dts."))
                        rmSync(join(sdkDist, file), { force: true });
                }
            },
        },
    };
}

/**
 * Runs a plain `tsc` over a copy of the SDK sources so the declarations never see the framework's module graph, and
 * copies the result into the published tree.
 */
function emitSdkDts(): void {
    const tmp = join(root, "node_modules", ".sdk-declarations");
    const out = join(tmp, "out", "sdk");
    rmSync(tmp, { recursive: true, force: true });
    mkdirSync(tmp, { recursive: true });
    cpSync(join(root, "src", "sdk"), join(tmp, "src", "sdk"), { recursive: true });
    cpSync(join(root, "src", "clovernt.gen.d.ts"), join(tmp, "src", "clovernt.gen.d.ts"));
    writeFileSync(join(tmp, "tsconfig.json"), `${JSON.stringify({
        compilerOptions: {
            // Preprocess-only: nothing is type-checked, so the SDK's peers need not be resolvable here.
            noCheck: true,
            // Relative paths: `tsc` would map absolute ones onto the wrong tree below `outDir`.
            outDir: "out",
            rootDir: "src",
            noEmit: false,
            declaration: true,
            emitDeclarationOnly: true,
            removeComments: false,
        },
        include: ["src/**/*.ts"],
    }, null, 4)}\n`);
    const result = spawnSync(process.execPath, [
        join(root, "node_modules", "typescript", "bin", "tsc"),
        "-p",
        join(tmp, "tsconfig.json"),
    ], { cwd: tmp, encoding: "utf8" });
    if (result.status !== 0) {
        throw new Error(`SDK declaration emit failed:\n${result.stdout}${result.stderr}`);
    }
    copyDeclarations(out, join(sdkDist, "sdk"));
    rmSync(tmp, { recursive: true, force: true });

    const index = join(sdkDist, "sdk", "index.d.ts");
    const text = readFileSync(index, "utf8");
    if (text.includes("./builtins/ambient.d.ts"))
        return;
    writeFileSync(index, `/// <reference path="./builtins/ambient.d.ts" />\n${text}`);
}

/** Copies the emitted declarations into the published SDK tree. */
function copyDeclarations(from: string, to: string): void {
    for (const entry of readdirSync(from, { withFileTypes: true })) {
        const source = join(from, entry.name);
        const target = join(to, entry.name);
        if (entry.isDirectory()) {
            copyDeclarations(source, target);
        }
        else if (entry.name.endsWith(".d.ts")) {
            mkdirSync(to, { recursive: true });
            cpSync(source, target);
        }
    }
}

/**
 * tsdown picks a single config by its `--filter` name, and that name also becomes the entry chunk's file name:
 * `clovernt-main`, `clovernt-preload` and `clovernt-renderer` build the framework, `sdk` and `clovernt-dts` the SDK.
 */
export default defineConfig(async inline => {
    const filter = String(inline.filter);
    const builds: Record<string, (() => UserConfig | Promise<UserConfig>) | undefined> = {
        "clovernt-main": () => configMain(filter),
        "clovernt-debug": () => configDebug(filter),
        // eslint-disable-next-line require-await
        "clovernt-preload": async () => configPreload(filter),
        "clovernt-renderer": () => configRenderer(filter),
        sdk: () => configSdk(),
        "clovernt-dts": () => configSdkDts(),
    };
    const build = builds[filter];
    if (build === undefined)
        throw new Error(`Unknown build target "${filter}"`);
    return {
        ...await build(),
        name: filter,
    };
});

/** Reads the core version string, the same one the runtime reports as `ctx.version`. */
function coreVersion(): string {
    // Repo-relative git lookups in the script resolve against its own location, so run it where it lives.
    const { status, stderr } = spawnSync("cmake", ["-DFIELD=full", "-P", coreVersionScript], {
        cwd: join(root, ".."),
        encoding: "utf8",
    });
    if (status !== 0) {
        throw new Error(`cmake/Version.cmake failed with exit code ${status}: ${stderr.trim()}`);
    }
    // `message()` in script mode writes to stderr; cmake may log warnings first, so take the last line.
    const version = stderr.trim().split("\n").at(-1)?.trim() ?? "";
    if (!version) {
        throw new Error("cmake/Version.cmake returned no version");
    }
    return version;
}

function git(args: string[]): string {
    return execFileSync("git", args, {
        cwd: join(root, ".."),
        encoding: "utf8",
    }).trim();
}

/**
 * Removes the previous framework outputs and copies the plugin UI assets, both done once by the `clovernt-main` run so
 * the other framework runs never race on `dist/framework`.
 */
function prepareFramework(): void {
    mkdirSync(frameworkDist, { recursive: true });
    for (const entry of readdirSync(frameworkDist)) {
        rmSync(join(frameworkDist, entry), { recursive: true, force: true });
    }
    cpSync(join(root, "assets"), join(frameworkDist, "assets"), { recursive: true });
}

/** Adds the declarations and package files the published SDK ships next to its modules. */
function copySdkFiles(): void {
    cpSync(join(root, "src", "clovernt.gen.d.ts"), join(sdkDist, "clovernt.gen.d.ts"));
    cpSync(sdkTypes, join(sdkDist, "sdk", "builtins", "ambient.d.ts"));
    writeFileSync(join(sdkDist, "package.json"), `${JSON.stringify(sdkManifest(), null, 4)}\n`);
    cpSync(join(root, "..", "LICENSE"), join(sdkDist, "LICENSE"));
    cpSync(join(root, "README.sdk.md"), join(sdkDist, "README.md"));
}

function moduleFiles(dir: string): string[] {
    return readdirSync(dir, { withFileTypes: true }).flatMap(entry => {
        const path = join(dir, entry.name);
        if (entry.isDirectory())
            return moduleFiles(path);
        return entry.name.endsWith(".ts") && !entry.name.endsWith(".d.ts")
            ? [path]
            : [];
    });
}
