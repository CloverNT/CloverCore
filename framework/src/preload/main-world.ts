import type { CloverLogger } from "../sdk/shared/log";
import type { SettingsPageConfig } from "../sdk/shared/settings";
import type { RendererEntry, RendererPluginUpdateEvent } from "../shared/ipc";
import { createFontsApi } from "../renderer/core/fonts-api";
import { createPluginBridgeApi } from "../renderer/core/plugin-bridge";
import { createRuntimeApi } from "../renderer/core/runtime-api";
import { createUiApi } from "../renderer/core/ui-api";
import { errorMessage } from "../sdk/shared/errors";

interface PreloadIpcBridge {
    log: (scope: string) => CloverLogger;
    invoke: (channel: string, ...args: unknown[]) => Promise<unknown>;
    send: (channel: string, ...args: unknown[]) => void;
    on: (channel: string, listener: (...args: unknown[]) => void) => () => void;
}

interface ActiveRendererPlugin {
    epoch: number;
    cleanups: Array<() => unknown>;
}

const IMPORT_MAP = {
    imports: {
        "@clovernt/sdk": "clover://sdk/sdk/index.js",
        "@clovernt/sdk/": "clover://sdk/sdk/",
        "clover:core": "clover://sdk/sdk/builtins/core.js",
        "clover:renderer": "clover://sdk/sdk/builtins/renderer.js",
        "clover:settings": "clover://sdk/sdk/settings.js",
    },
};

let importMapInstalled = false;
let currentEvaluatingOwner: string | null = null;
const activePlugins = new Map<string, ActiveRendererPlugin>();

async function ensureImportMap(): Promise<void> {
    if (importMapInstalled) {
        return;
    }
    if (!document.head && !document.documentElement) {
        await new Promise<void>(resolve => {
            if (document.readyState !== "loading") {
                resolve();
                return;
            }
            document.addEventListener("DOMContentLoaded", () => resolve(), { once: true });
        });
    }
    if (importMapInstalled) {
        return;
    }
    const target = document.head ?? document.documentElement;
    if (!target) {
        return;
    }
    const script = document.createElement("script");
    script.type = "importmap";
    script.dataset.clovernt = "importmap";
    script.textContent = JSON.stringify(IMPORT_MAP);
    target.prepend(script);
    importMapInstalled = true;
}

const rawUi = createUiApi();
const scopedUi = {
    ...rawUi,
    registerSettingsPage(config: SettingsPageConfig): () => void {
        const unregister = rawUi.registerSettingsPage(config);
        if (currentEvaluatingOwner) {
            const active = activePlugins.get(currentEvaluatingOwner);
            active?.cleanups.push(unregister);
        }
        return unregister;
    },
};

const win = window as unknown as {
    __clovernt_ipc__?: PreloadIpcBridge;
    clovernt?: PreloadIpcBridge & Record<string, unknown>;
    __cloverntLoadRendererEntries__?: (entries: RendererEntry[]) => Promise<void>;
    __cloverntApplyRendererUpdate__?: (update: RendererPluginUpdateEvent) => Promise<void>;
};

const ipc = (win.__clovernt_ipc__ ?? win.clovernt)!;
Reflect.deleteProperty(win, "__clovernt_ipc__");

const cloverntGlobal = {
    ...ipc,
    ui: scopedUi,
    runtime: createRuntimeApi(),
    fonts: createFontsApi(),
    bridge: createPluginBridgeApi(),
};
win.clovernt = cloverntGlobal;

async function unloadRendererPlugin(name: string): Promise<void> {
    const existing = activePlugins.get(name);
    if (!existing) {
        return;
    }
    activePlugins.delete(name);
    for (const cleanup of existing.cleanups.toReversed()) {
        try {
            await cleanup();
        }
        catch (error: unknown) {
            ipc.log(`clovernt:${name}`).error(`renderer cleanup failed: ${errorMessage(error)}`);
        }
    }
}

async function runSingleRendererEntry(entry: RendererEntry): Promise<void> {
    const epoch = typeof entry.epoch === "number"
        ? entry.epoch
        : 0;
    const prev = activePlugins.get(entry.name);
    if (prev && prev.epoch === epoch) {
        return;
    }
    if (prev) {
        await unloadRendererPlugin(entry.name);
    }

    const state: ActiveRendererPlugin = {
        epoch,
        cleanups: [],
    };
    activePlugins.set(entry.name, state);

    try {
        if (entry.mode === "esm") {
            await ensureImportMap();
            const prevOwner = currentEvaluatingOwner;
            currentEvaluatingOwner = entry.name;
            let ns: Record<string, unknown>;
            try {
                ns = (await import(entry.moduleUrl)) as Record<string, unknown>;
            }
            finally {
                currentEvaluatingOwner = prevOwner;
            }

            const candidate = "default" in ns && ns.default !== undefined
                ? ns.default
                : ns;
            const prevHookOwner = currentEvaluatingOwner;
            currentEvaluatingOwner = entry.name;
            try {
                if (typeof candidate === "function") {
                    const ret = await (candidate as (ctx: typeof cloverntGlobal) => unknown)(cloverntGlobal);
                    if (typeof ret === "function") {
                        state.cleanups.push(ret as () => unknown);
                    }
                }
                else if (candidate && typeof candidate === "object" && typeof (candidate as { onLoad?: unknown }).onLoad === "function") {
                    const obj = candidate as { onLoad: (ctx: typeof cloverntGlobal) => unknown; onUnload?: () => unknown };
                    await obj.onLoad(cloverntGlobal);
                    if (typeof obj.onUnload === "function") {
                        state.cleanups.push(() => obj.onUnload!());
                    }
                }
                else if (typeof ns.onLoad === "function") {
                    await (ns.onLoad as (ctx: typeof cloverntGlobal) => unknown)(cloverntGlobal);
                }
                if (typeof ns.onUnload === "function") {
                    state.cleanups.push(() => (ns.onUnload as () => unknown)());
                }
            }
            finally {
                currentEvaluatingOwner = prevHookOwner;
            }
        }
        else {
            const prevOwner = currentEvaluatingOwner;
            currentEvaluatingOwner = entry.name;
            try {
                const sourceUrl = entry.name === "clovernt-ui"
                    ? "clover://framework/clovernt-renderer.js"
                    : `clover://plugin/${encodeURIComponent(entry.name)}/renderer.cjs`;
                // eslint-disable-next-line no-eval -- executes classic script entry in main world
                (0, eval)(`(function(){\n${entry.source}\n})();\n//# sourceURL=${sourceUrl}`);
            }
            finally {
                currentEvaluatingOwner = prevOwner;
            }
        }
    }
    catch (error: unknown) {
        ipc.log(`clovernt:${entry.name}`).error(`renderer entry failed: ${errorMessage(error)}`);
    }
}

win.__cloverntLoadRendererEntries__ = async (entries: RendererEntry[]) => {
    for (const entry of entries) {
        await runSingleRendererEntry(entry);
    }
};

win.__cloverntApplyRendererUpdate__ = async (update: RendererPluginUpdateEvent) => {
    if (!update || typeof update !== "object") {
        return;
    }
    if (update.action === "unload") {
        await unloadRendererPlugin(update.name);
    }
    else if (update.action === "load") {
        await runSingleRendererEntry(update.entry);
    }
};
