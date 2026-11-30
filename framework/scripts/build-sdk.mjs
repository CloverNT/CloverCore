#!/usr/bin/env node
import { execFileSync } from "node:child_process";
import { cpSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join, resolve } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";

import { build } from "esbuild";

/*
 * SDK 按模块输出 ESM，而不是打成一个文件。插件打包器（Vite/Rollup）配合
 * package.json 的 sideEffects:false 才能整块丢掉没引用的模块；单文件里
 * 每个模块的顶层初始化都在同一作用域，tree-shake 不掉。
 */
const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const out = join(root, "dist", "sdk");
const tsc = join(dirname(createRequire(import.meta.url).resolve("typescript/package.json")), "bin", "tsc");

rmSync(out, { recursive: true, force: true });
mkdirSync(out, { recursive: true });

await build({
    absWorkingDir: root,
    entryPoints: ["src/sdk/*.ts", "src/shared/*.ts"],
    outbase: "src",
    outdir: "dist/sdk",
    bundle: false,
    format: "esm",
    target: "es2021",
    platform: "neutral",
    logLevel: "info",
});

// 源码里的相对导入没有扩展名，esbuild 不补；Node 的 ESM 解析要求写上 .js。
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

console.log(`@clovernt/sdk ESM -> ${out}`);
