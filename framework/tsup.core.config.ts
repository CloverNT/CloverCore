import { cpSync, rmSync } from "node:fs";

import { build } from "esbuild";
import { defineConfig, type Options } from "tsup";

// 主进程和预加载走 CJS，由 CloverCore 在 Node 里 require；
// 渲染进程是 IIFE，被 executeJavaScript 当纯文本执行，不能有 import/export。
// 运行期产物放 dist/framework，SDK 的 ESM 与声明放 dist/sdk。
export default defineConfig(async (): Promise<Options[]> => {
    for (const f of ["clovernt-main.js", "clovernt-preload.js", "clovernt-renderer.js"]) {
        rmSync(`dist/framework/${f}`, { force: true });
    }
    rmSync("dist/framework/assets", { recursive: true, force: true });

    const bootstrap = await build({
        entryPoints: ["src/preload/main-world.ts"],
        bundle: true,
        platform: "browser",
        target: "chrome128",
        format: "iife",
        write: false,
    });

    return [
        {
            entry: {
                "clovernt-main": "src/main/index.ts",
                "clovernt-preload": "src/preload/index.ts",
            },
            define: {
                MAIN_WORLD_BOOTSTRAP: JSON.stringify(bootstrap.outputFiles[0].text),
            },
            format: ["cjs"],
            outExtension: () => ({ js: ".js" }),
            outDir: "dist/framework",
            target: "node22",
            platform: "node",
            external: ["electron"],
            clean: false,
            treeshake: true,
            onSuccess: () => {
                cpSync("assets", "dist/framework/assets", { recursive: true });
                return Promise.resolve();
            },
        },
        {
            entry: { "clovernt-renderer": "src/renderer/index.ts" },
            format: ["iife"],
            outDir: "dist/framework",
            outExtension: () => ({ js: ".js" }),
            target: "chrome128",
            platform: "browser",
            loader: { ".css": "text" },
            clean: false,
            treeshake: true,
        },
    ];
});
