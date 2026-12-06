#!/usr/bin/env node
import { execFileSync } from "node:child_process";
import { cpSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join, resolve } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";

import { build } from "esbuild";

/**
 * Unbundled ESM -> bundlers can tree-shake unused modules.
 */
const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const out = join(root, "dist", "sdk");
const tsc = join(dirname(createRequire(import.meta.url).resolve("typescript/package.json")), "bin", "tsc");

rmSync(out, { recursive: true, force: true });
mkdirSync(out, { recursive: true });

await build({
    absWorkingDir: root,
    entryPoints: ["src/sdk/*.ts", "src/sdk/builtins/*.ts", "src/shared/*.ts"],
    outbase: "src",
    outdir: "dist/sdk",
    bundle: false,
    format: "esm",
    target: "es2021",
    platform: "neutral",
    logLevel: "info",
});

// esbuild keeps extensionless relative imports; Node ESM needs the .js suffix.
const specifier = /(["'])(\.{1,2}\/[^"']+)(["'])/g;
function withExtension(path) {
    return path.slice(path.lastIndexOf("/") + 1).includes(".")
        ? path
        : `${path}.js`;
}
for (const file of readdirSync(out, { recursive: true })) {
    if (!file.endsWith(".js")) {
        continue;
    }
    const target = join(out, file);
    const source = readFileSync(target, "utf8");
    const rewritten = source.replaceAll(specifier, (_, open, path, close) => `${open}${withExtension(path)}${close}`);
    if (rewritten !== source) {
        writeFileSync(target, rewritten);
    }
}

execFileSync(process.execPath, [
    tsc,
    "-p",
    join(root, "tsconfig.sdk.json"),
], { cwd: root, stdio: "inherit" });
cpSync(join(root, "src", "clovernt.gen.d.ts"), join(out, "clovernt.gen.d.ts"));
mkdirSync(join(out, "sdk", "builtins"), { recursive: true });
cpSync(join(root, "src", "sdk", "builtins", "ambient.d.ts"), join(out, "sdk", "builtins", "ambient.d.ts"));
const indexDtsPath = join(out, "sdk", "index.d.ts");
const indexDtsContent = readFileSync(indexDtsPath, "utf8");
if (!indexDtsContent.includes("./builtins/ambient.d.ts")) {
    writeFileSync(indexDtsPath, `/// <reference path="./builtins/ambient.d.ts" />\n${indexDtsContent}`);
}
writeFileSync(join(out, "package.json"), "{\n  \"type\": \"module\"\n}\n");

console.log(`@clovernt/sdk ESM -> ${out}`);
