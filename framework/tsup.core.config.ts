import { cpSync, rmSync } from "node:fs";

import { build } from "esbuild";
import { defineConfig, type Options } from "tsup";

/**
 * CJS -> runtime
 * ESM -> dev tree-shaking
 */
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
