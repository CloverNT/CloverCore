import type { InlineConfig } from "tsdown";
import { join } from "node:path";
import { build } from "tsdown";

const frameworkRoot = join(import.meta.dirname, "..", "..");

export interface CjsBundleOptions {
    entry: string;
    outDir: string;
    name?: string;
    plugins?: InlineConfig["plugins"];
    define?: Record<string, string>;
}

export interface IifeBundleOptions {
    entry: string;
    target?: string;
    define?: Record<string, string>;
}

/** Bundles one module to CommonJS and returns the written file path. */
export async function bundleCjs(options: CjsBundleOptions): Promise<string> {
    const { entry, outDir, name = "bundle", plugins, define } = options;
    await build({
        config: false,
        cwd: frameworkRoot,
        entry: { [name]: entry },
        outDir,
        format: "cjs",
        platform: "node",
        target: "node24",
        dts: false,
        sourcemap: false,
        clean: false,
        write: true,
        logLevel: "silent",
        outExtensions: () => ({ js: ".cjs" }),
        deps: {
            neverBundle: [/^electron$/],
        },
        plugins,
        define,
    });
    return join(outDir, `${name}.cjs`);
}

/** Bundles one browser module to IIFE and returns the code without writing it. */
export async function bundleIife(options: IifeBundleOptions): Promise<string> {
    const { entry, target = "chrome140", define } = options;
    const handle = await build({
        config: false,
        cwd: frameworkRoot,
        entry: { bundle: entry },
        format: "iife",
        platform: "browser",
        target,
        dts: false,
        sourcemap: false,
        clean: false,
        write: false,
        logLevel: "silent",
        outExtensions: () => ({ js: ".js" }),
        define,
    });
    const chunk = handle.bundles[0]?.chunks.find(item => item.type === "chunk");
    if (!chunk || chunk.type !== "chunk") {
        throw new Error(`IIFE bundle of ${entry} produced no chunk`);
    }
    return chunk.code;
}
