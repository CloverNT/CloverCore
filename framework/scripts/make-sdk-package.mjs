#!/usr/bin/env node
import { cpSync, existsSync, mkdirSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");

const { values: args } = parseArgs({
    options: {
        dist: {
            type: "string",
            default: join(root, "dist"),
        },
        "sdk-dir": {
            type: "string",
            default: "",
        },
        out: {
            type: "string",
            default: join(root, "sdk-package"),
        },
        version: { type: "string", default: "0.0.0-local" },
        "core-version": { type: "string", default: "" },
        commit: { type: "string", default: "" },
        license: {
            type: "string",
            default: join(root, "..", "LICENSE"),
        },
        readme: {
            type: "string",
            default: join(root, "README.sdk.md"),
        },
    },
});

const semver = /^(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)(?:-(?:0|[1-9]\d*|\d*[a-z-][0-9a-z-]*)(?:\.(?:0|[1-9]\d*|\d*[a-z-][0-9a-z-]*))*)?(?:\+[0-9a-z-]+(?:\.[0-9a-z-]+)*)?$/i;
if (!semver.test(args.version)) {
    throw new Error(`--version "${args.version}" is not a valid semver version`);
}

const dist = resolve(args.dist);
const out = resolve(args.out);
// CI passes the SDK artifact directory; locally default to dist/sdk.
const sdkDir = args["sdk-dir"]
    ? resolve(args["sdk-dir"])
    : join(dist, "sdk");
for (const f of [
    join(sdkDir, "sdk", "index.js"),
    join(sdkDir, "sdk", "index.d.ts"),
    resolve(args.license),
    resolve(args.readme),
]) {
    if (!existsSync(f)) {
        throw new Error(`missing ${f} (run \`npm run build\` first?)`);
    }
}

// Modules are emitted separately: ship the entry, its deps and the declarations.
rmSync(out, { recursive: true, force: true });
mkdirSync(out, { recursive: true });
cpSync(sdkDir, out, { recursive: true });
cpSync(resolve(args.license), join(out, "LICENSE"));
cpSync(resolve(args.readme), join(out, "README.md"));

const pkg = {
    name: "@clovernt/sdk",
    version: args.version,
    description: "Type definitions and runtime proxy for CloverNT JavaScript plugins (generated from CloverCore).",
    license: "SEE LICENSE IN LICENSE",
    type: "module",
    main: "./sdk/index.js",
    module: "./sdk/index.js",
    types: "./sdk/index.d.ts",
    exports: {
        ".": { types: "./sdk/index.d.ts", import: "./sdk/index.js", default: "./sdk/index.js" },
        "./nt": { types: "./sdk/nt.d.ts", import: "./sdk/nt.js", default: "./sdk/nt.js" },
        "./msg": { types: "./sdk/msg.d.ts", import: "./sdk/msg.js", default: "./sdk/msg.js" },
        "./events": { types: "./sdk/events.d.ts", import: "./sdk/events.js", default: "./sdk/events.js" },
        "./plugin": { types: "./sdk/plugin.d.ts", import: "./sdk/plugin.js", default: "./sdk/plugin.js" },
        "./runtime": { types: "./sdk/runtime.d.ts", import: "./sdk/runtime.js", default: "./sdk/runtime.js" },
        "./settings": { types: "./sdk/settings.d.ts", import: "./sdk/settings.js", default: "./sdk/settings.js" },
        "./builtins/*": { types: "./sdk/builtins/*.d.ts", import: "./sdk/builtins/*.js", default: "./sdk/builtins/*.js" },
    },
    sideEffects: false,
    files: [
        "sdk",
        "shared",
        "clovernt.gen.d.ts",
        "LICENSE",
        "README.md",
    ],
    repository: { type: "git", url: "git+https://github.com/CloverNT/CloverCore.git", directory: "framework" },
    peerDependencies: { electron: "*", "@types/node": "*" },
    peerDependenciesMeta: {
        electron: { optional: true },
        "@types/node": { optional: true },
    },
    cloverCore: { version: args["core-version"] || undefined, commit: args.commit || undefined },
};
writeFileSync(join(out, "package.json"), `${JSON.stringify(pkg, null, 2)}\n`);

console.log(`@clovernt/sdk ${args.version} -> ${out}`);
