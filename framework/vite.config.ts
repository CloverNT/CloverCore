import { execFileSync, spawnSync } from "node:child_process";
import { cpSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, relative } from "node:path";
import ts from "typescript";
import { build, type ConfigEnv, type Plugin, type UserConfig } from "vite";

const root = import.meta.dirname;
const frameworkDist = join(root, "dist", "framework");
const sdkDist = join(root, "dist", "sdk");
const coreVersionScript = join(root, "..", "cmake", "Version.cmake");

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
            "./runtime": {
                types: "./sdk/runtime.d.ts",
                import: "./sdk/runtime.js",
                default: "./sdk/runtime.js",
            },
            "./settings": {
                types: "./sdk/settings.d.ts",
                import: "./sdk/settings.js",
                default: "./sdk/settings.js",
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
 * Vite needs one config object per output, and each output is its own `vite build` run driven by `--mode`. The
 * framework outputs are `core-main`, `core-preload` and `core-renderer`; `sdk` emits the published package.
 */
export default function config({ mode }: ConfigEnv): UserConfig | Promise<UserConfig> {
    switch (mode) {
        case "core-main":
            return configMain();
        case "core-preload":
            return configPreload();
        case "core-renderer":
            return configRenderer();
        case "sdk":
            return configSdk();
        default:
            throw new Error(`Unknown build mode "${mode}"`);
    }
}

/** Removes the previous framework outputs so a build never leaves a stale bundle behind. */
function prepareFramework(): void {
    mkdirSync(frameworkDist, { recursive: true });
    for (const entry of readdirSync(frameworkDist)) {
        rmSync(join(frameworkDist, entry), { recursive: true, force: true });
    }
}

async function configMain(): Promise<UserConfig> {
    prepareFramework();
    const bootstrap = JSON.stringify(await buildMainWorldBootstrap());
    return coreNodeBuild(
        "main",
        {
            MAIN_WORLD_BOOTSTRAP: bootstrap,
        },
        [
            copyAssets(),
        ],
    );
}

function configPreload(): UserConfig {
    return coreNodeBuild("preload", {}, []);
}

/**
 * Builds a Node half of the framework as CommonJS, which is what the native runtime loads from `framework/`. The
 * main process inlines the main-world bootstrap into its bundle.
 */
function coreNodeBuild(
    target: "main" | "preload",
    define: Record<string, string>,
    plugins: Plugin[],
): UserConfig {
    return {
        publicDir: false,
        define,
        build: {
            outDir: frameworkDist,
            emptyOutDir: false,
            target: "node24",
            minify: true,
            sourcemap: false,
            lib: {
                entry: join(root, "src", target, "index.ts"),
                formats: ["cjs"],
                fileName: () => `clovernt-${target}.cjs`,
            },
            rolldownOptions: {
                external: ["electron", /^node:/],
            },
        },
        plugins,
    };
}

function configRenderer(): UserConfig {
    return {
        publicDir: false,
        build: {
            outDir: frameworkDist,
            emptyOutDir: false,
            target: "chrome140",
            minify: true,
            sourcemap: false,
            lib: {
                entry: join(root, "src", "renderer", "index.ts"),
                formats: ["iife"],
                name: "CloverntRenderer",
                fileName: () => "clovernt-renderer.js",
            },
        },
        plugins: [
            cssAsText(),
        ],
    };
}

/** The published SDK is the unbundled ESM tree under `dist/sdk/sdk` plus declarations and package files. */
function configSdk(): UserConfig {
    const types = new Map<string, string>();
    return {
        publicDir: false,
        build: {
            outDir: sdkDist,
            emptyOutDir: true,
            target: "es2024",
            minify: true,
            sourcemap: false,
            lib: {
                entry: moduleFiles(join(root, "src", "sdk")),
                formats: ["es"],
                fileName: (_format, name) => `${name}.js`,
            },
            rolldownOptions: {
                output: {
                    preserveModules: true,
                    preserveModulesRoot: join(root, "src"),
                },
            },
        },
        plugins: [
            sdkPackage(types),
        ],
    };
}

async function buildMainWorldBootstrap(): Promise<string> {
    const output = await build({
        configFile: false,
        logLevel: "silent",
        publicDir: false,
        build: {
            write: false,
            target: "chrome140",
            minify: true,
            sourcemap: false,
            lib: {
                entry: join(root, "src", "preload", "main-world.ts"),
                formats: ["iife"],
                name: "CloverntMainWorld",
                fileName: () => "main-world.js",
            },
        },
    });

    const bundles = Array.isArray(output)
        ? output
        : [output];
    for (const bundle of bundles) {
        if (!("output" in bundle))
            continue;
        const chunk = bundle.output.find(item => item.type === "chunk");
        if (chunk)
            return chunk.code;
    }
    throw new Error("Failed to build the main-world bootstrap");
}

function copyAssets(): Plugin {
    return {
        name: "clovernt:copy-assets",
        writeBundle() {
            cpSync(join(root, "assets"), join(frameworkDist, "assets"), { recursive: true });
        },
    };
}

/** Importing a stylesheet yields its source text instead of injecting a <style> tag. */
function cssAsText(): Plugin {
    const prefix = "\0clovernt:css-text:";

    return {
        name: "clovernt:css-as-text",
        enforce: "pre",
        resolveId(source, importer) {
            if (!source.endsWith(".css"))
                return;
            const path = importer
                ? join(dirname(importer), source)
                : join(root, source);
            // Keep the id from matching the built-in CSS pipeline.
            return `${prefix}${path}.js`;
        },
        load(id) {
            if (!id.startsWith(prefix))
                return;
            const path = id.slice(prefix.length, -".js".length);
            return `export default ${JSON.stringify(readFileSync(path, "utf8"))}`;
        },
    };
}

/** Vite emits only JavaScript; declarations and the package files the published SDK ships are added here. */
function sdkPackage(types: Map<string, string>): Plugin {
    return {
        name: "clovernt:sdk-package",
        enforce: "pre",
        buildStart() {
            types.clear();
            emitDeclarations(types);
            const index = types.get("sdk/index.d.ts");
            if (index && !index.includes("./builtins/ambient.d.ts")) {
                types.set("sdk/index.d.ts", `/// <reference path="./builtins/ambient.d.ts" />\n${index}`);
            }
        },
        writeBundle() {
            for (const [path, content] of types) {
                const file = join(sdkDist, path);
                mkdirSync(dirname(file), { recursive: true });
                writeFileSync(file, content);
            }
            cpSync(join(root, "src", "clovernt.gen.d.ts"), join(sdkDist, "clovernt.gen.d.ts"));
            cpSync(
                join(root, "src", "sdk", "builtins", "ambient.d.ts"),
                join(sdkDist, "sdk", "builtins", "ambient.d.ts"),
            );
            writeFileSync(
                join(sdkDist, "package.json"),
                `${JSON.stringify(sdkManifest())}\n`,
            );
            cpSync(join(root, "..", "LICENSE"), join(sdkDist, "LICENSE"));
            cpSync(join(root, "README.sdk.md"), join(sdkDist, "README.md"));
        },
    };
}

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

function readConfigFile(path: string): string {
    return readFileSync(path, "utf8");
}

/** Runs the declaration-only `tsconfig.sdk.json` emit, storing every file by its path under `dist/sdk`. */
function emitDeclarations(out: Map<string, string>): void {
    const project = ts.readConfigFile(join(root, "tsconfig.sdk.json"), readConfigFile);
    const { options, fileNames } = ts.parseJsonConfigFileContent(project.config, ts.sys, root);
    const program = ts.createProgram(fileNames, {
        ...options,
        noEmit: false,
        declaration: true,
        emitDeclarationOnly: true,
    });
    const diagnostics = ts.getPreEmitDiagnostics(program);
    const errors = diagnostics.filter(diagnostic => diagnostic.category === ts.DiagnosticCategory.Error);
    if (errors.length > 0) {
        const host = {
            getCanonicalFileName: (file: string) => file,
            getCurrentDirectory: () => root,
            getNewLine: () => "\n",
        };
        throw new Error(ts.formatDiagnostics(errors, host));
    }
    const result = program.emit(undefined, (fileName, text) => {
        out.set(relative(sdkDist, fileName), text);
    });
    if (result.emitSkipped) {
        throw new Error("TypeScript skipped the SDK declaration emit");
    }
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
