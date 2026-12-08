import type {
    Cleanup,
    CloverChatApi,
    CloverDomApi,
    CloverPageApi,
    CloverStoresApi,
    CloverStyleHandle,
    CloverVueApi,
    CloverWebpackApi,
} from "../../sdk/shared/hooks";
import type { CloverLogger } from "../../sdk/shared/log";
import type { CloverUiApi, SettingsPageConfig } from "../../sdk/shared/settings";
import type { RendererEntry, RendererPluginUpdateEvent } from "../../shared/ipc";
import { errorMessage } from "../../sdk/shared/errors";
import { createFontsApi } from "../core/fonts-api";
import { createPluginBridgeApi } from "../core/plugin-bridge";
import { createRuntimeApi } from "../core/runtime-api";
import { createUiApi } from "../core/ui-api";
import { createChatHook } from "./hooks/chat";
import { createDomHook } from "./hooks/dom";
import { createPageHook } from "./hooks/page";
import { createStoresHook } from "./hooks/stores";
import { createVueHook } from "./hooks/vue";
import { createWebpackHook } from "./hooks/webpack";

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
    },
};

const PLUGIN_STACK_URL_RE = /clover:\/\/plugin\/([^/]+)\//;

let importMapInstalled = false;
let currentEvaluatingOwner: string | null = null;
const activePlugins = new Map<string, ActiveRendererPlugin>();

async function ensureImportMap(): Promise<void> {
    if (importMapInstalled || typeof document === "undefined") {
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

function resolveCurrentOwner(boundOwner?: string): string | null {
    if (boundOwner) {
        return boundOwner;
    }
    if (currentEvaluatingOwner) {
        return currentEvaluatingOwner;
    }
    const stack = new Error("owner-probe").stack;
    if (stack) {
        const match = PLUGIN_STACK_URL_RE.exec(stack);
        if (match?.[1]) {
            try {
                return decodeURIComponent(match[1]);
            }
            catch {
                return match[1];
            }
        }
    }
    return null;
}

function trackCleanup<T extends Cleanup | CloverStyleHandle>(fn: T, boundOwner?: string): T {
    const owner = resolveCurrentOwner(boundOwner);
    if (!owner || owner === "clovernt-ui") {
        return fn;
    }
    const active = activePlugins.get(owner);
    if (active) {
        active.cleanups.push(fn);
    }
    else if (boundOwner) {
        // Plugin already unloaded while an async task was in flight; clean up immediately.
        try {
            fn();
        }
        catch {
            // ignore immediate cleanup error
        }
    }
    return fn;
}

const win = window as unknown as {
    __clovernt_ipc__?: PreloadIpcBridge;
    clovernt?: PreloadIpcBridge & Record<string, unknown>;
    __cloverntLoadRendererEntries__?: (entries: RendererEntry[]) => Promise<void>;
    __cloverntApplyRendererUpdate__?: (update: RendererPluginUpdateEvent) => Promise<void>;
};

const ipc = (win.__clovernt_ipc__ ?? win.clovernt)!;
Reflect.deleteProperty(win, "__clovernt_ipc__");

const rawUi = createUiApi();
const rawRuntime = createRuntimeApi();
const rawFonts = createFontsApi();
const rawBridge = createPluginBridgeApi();

const pageController = createPageHook(ipc.invoke);
const rawPage = pageController.api;
const rawDom = createDomHook(pageController);
const webpackController = createWebpackHook(msg => ipc.log("clovernt-webpack").debug?.(msg));
const rawWebpack = webpackController.api;
const rawVue = createVueHook();
const rawStores = createStoresHook(rawWebpack, rawVue);
const rawChat = createChatHook(rawDom, rawVue, rawStores);

function createScopedUi(boundOwner?: string): CloverUiApi {
    return {
        ...rawUi,
        registerSettingsPage(config: SettingsPageConfig): () => void {
            return trackCleanup(rawUi.registerSettingsPage(config), boundOwner);
        },
    };
}

function createScopedPage(boundOwner?: string): CloverPageApi {
    return {
        info: () => rawPage.info(),
        whenReady: () => rawPage.whenReady(),
        onRouteChange: (listener, options) => trackCleanup(rawPage.onRouteChange(listener, options), boundOwner),
    };
}

function createScopedDom(boundOwner?: string): CloverDomApi {
    return {
        observe: (selector, onEnter, options) => trackCleanup(rawDom.observe(selector, onEnter, options), boundOwner),
        injectStyle: (css, options) => trackCleanup(rawDom.injectStyle(css, options), boundOwner),
    };
}

function createScopedWebpack(boundOwner?: string): CloverWebpackApi {
    return {
        find: filter => rawWebpack.find(filter),
        waitFor: (filter, options) => rawWebpack.waitFor(filter, options),
        onLoad: (filter, cb) => trackCleanup(rawWebpack.onLoad(filter, cb), boundOwner),
        patchExport: (filter, patcher) => trackCleanup(rawWebpack.patchExport(filter, patcher), boundOwner),
        patchProto: (target, prop, patch) => trackCleanup(rawWebpack.patchProto(target, prop, patch), boundOwner),
    };
}

function createScopedStores(boundOwner?: string): CloverStoresApi {
    return {
        get: query => rawStores.get(query),
        waitFor: (query, options) => rawStores.waitFor(query, options),
        onReady: (query, cb) => trackCleanup(rawStores.onReady(query, cb), boundOwner),
    };
}

function createScopedVue(boundOwner?: string): CloverVueApi {
    return {
        onApp: cb => trackCleanup(rawVue.onApp(cb), boundOwner),
        onComponent: (match, hooks) => trackCleanup(rawVue.onComponent(match, hooks), boundOwner),
        getInstance: (el, options) => rawVue.getInstance(el, options),
        forceUpdate: match => rawVue.forceUpdate(match),
    };
}

function createScopedChat(boundOwner?: string): CloverChatApi {
    return {
        getMessage: el => rawChat.getMessage(el),
        onMessage: handler => trackCleanup(rawChat.onMessage(handler), boundOwner),
        registerMenu: (scope, provider) => trackCleanup(rawChat.registerMenu(scope, provider), boundOwner),
    };
}

function createOwnerScopedClovernt(boundOwner?: string) {
    const scopedUi = createScopedUi(boundOwner);
    return {
        ...ipc,
        on(channel: string, listener: (...args: unknown[]) => void): () => void {
            return trackCleanup(ipc.on(channel, listener), boundOwner);
        },
        ui: scopedUi,
        runtime: rawRuntime,
        fonts: rawFonts,
        bridge: rawBridge,
        page: createScopedPage(boundOwner),
        dom: createScopedDom(boundOwner),
        webpack: createScopedWebpack(boundOwner),
        stores: createScopedStores(boundOwner),
        vue: createScopedVue(boundOwner),
        chat: createScopedChat(boundOwner),
    };
}

const cloverntGlobal = createOwnerScopedClovernt();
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
    const pluginCtx = entry.name === "clovernt-ui"
        ? cloverntGlobal
        : createOwnerScopedClovernt(entry.name);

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
                    const ret = await (candidate as (ctx: typeof cloverntGlobal) => unknown)(pluginCtx);
                    if (typeof ret === "function") {
                        state.cleanups.push(ret as () => unknown);
                    }
                }
                else if (candidate && typeof candidate === "object" && typeof (candidate as { onLoad?: unknown }).onLoad === "function") {
                    const obj = candidate as { onLoad: (ctx: typeof cloverntGlobal) => unknown; onUnload?: () => unknown };
                    await obj.onLoad(pluginCtx);
                    if (typeof obj.onUnload === "function") {
                        state.cleanups.push(() => obj.onUnload!());
                    }
                }
                else if (typeof ns.onLoad === "function") {
                    await (ns.onLoad as (ctx: typeof cloverntGlobal) => unknown)(pluginCtx);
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
