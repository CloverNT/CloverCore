import type { RendererEntry, RendererPluginUpdateEvent } from "../../../protocol/src/ipc";
import type { CloverJsHook } from "../../../sdk/src/jshook";
import type { CloverRendererContext } from "../../../sdk/src/plugin";
import type {
    Cleanup,
    CloverChatApi,
    CloverDomApi,
    CloverPageApi,
    CloverStoresApi,
    CloverStyleHandle,
    CloverVueApi,
    CloverWebpackApi,
    WaitOptions,
} from "../../../sdk/src/shared/hooks";
import type { CloverLogger } from "../../../sdk/src/shared/log";
import type {
    CloverFontsApi,
    CloverFontSettings,
    CloverRendererBridgeApi,
    CloverRendererPluginBridge,
    CloverRuntimeApi,
} from "../../../sdk/src/shared/public";
import type { CloverSettingsHost, CloverUiApi, SettingsPageConfig } from "../../../sdk/src/shared/settings";
import { errorMessage } from "../../../sdk/src/shared/errors";
import { createFontsApi } from "../core/fonts-api";
import { createPluginBridgeApi } from "../core/plugin-bridge";
import { createRuntimeApi } from "../core/runtime-api";
import { createUiApi } from "../core/ui-api";
import { uiRegistry } from "../core/ui-registry";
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

interface PluginAbortController {
    readonly signal: AbortSignal;
    abort: (reason?: unknown) => void;
}

function createPluginAbortController(): PluginAbortController {
    if (typeof AbortController === "function") {
        return new AbortController();
    }
    let aborted = false;
    let reason: unknown;
    const listeners = new Set<() => void>();
    const signal = {
        get aborted() {
            return aborted;
        },
        get reason() {
            return reason;
        },
        addEventListener(type: string, listener: (() => void) | { handleEvent: () => void }) {
            if (type !== "abort") {
                return;
            }
            const fn = typeof listener === "function"
                ? listener
                : () => listener.handleEvent();
            if (aborted) {
                fn();
                return;
            }
            listeners.add(fn);
        },
        removeEventListener(type: string, listener: (() => void) | { handleEvent: () => void }) {
            if (type === "abort" && typeof listener === "function") {
                listeners.delete(listener);
            }
        },
    } as unknown as AbortSignal;
    return {
        signal,
        abort(nextReason?: unknown) {
            if (aborted) {
                return;
            }
            aborted = true;
            reason = nextReason ?? new Error("Aborted");
            for (const fn of [...listeners]) {
                listeners.delete(fn);
                try {
                    fn();
                }
                catch {}
            }
        },
    };
}

interface ActiveRendererPlugin {
    epoch: number;
    cleanups: Set<() => unknown>;
    abortController: PluginAbortController;
}

const IMPORT_MAP = {
    imports: {
        "@clovernt/sdk": "clover://sdk/index.js",
        "@clovernt/sdk/": "clover://sdk/",
        "clover:core": "clover://sdk/builtins/core.js",
        "clover:preload": "clover://sdk/builtins/preload.js",
        "clover:renderer": "clover://sdk/builtins/renderer.js",
    },
};

const PLUGIN_STACK_URL_RE = /clover:\/\/plugin\/([^/]+)\//;

let importMapInstalled = false;
let currentEvaluatingOwner: string | null = null;
let isPageUnloading = false;
const activePlugins = new Map<string, ActiveRendererPlugin>();
let rendererUpdateQueue: Promise<void> = Promise.resolve();

function enqueueRendererTask(task: () => Promise<void>): Promise<void> {
    const run = rendererUpdateQueue.then(task, task);
    rendererUpdateQueue = run.catch(() => {});
    return run;
}

function mergeWaitOptions(options: WaitOptions | undefined, boundOwner?: string): WaitOptions | undefined {
    const owner = resolveCurrentOwner(boundOwner);
    if (!owner || owner === "clovernt-ui") {
        return options;
    }
    const active = activePlugins.get(owner);
    let ownerSignal: AbortSignal;
    if (active) {
        ownerSignal = active.abortController.signal;
    }
    else if (boundOwner) {
        const alreadyAborted = createPluginAbortController();
        alreadyAborted.abort(new Error(`Plugin '${boundOwner}' unloaded`));
        ownerSignal = alreadyAborted.signal;
    }
    else {
        return options;
    }

    const userSignal = options?.signal;
    if (!userSignal) {
        return { ...options, signal: ownerSignal };
    }
    if (typeof AbortSignal !== "undefined" && typeof AbortSignal.any === "function") {
        return {
            ...options,
            signal: AbortSignal.any([userSignal, ownerSignal]),
        };
    }
    const combined = createPluginAbortController();
    const forward = (src: AbortSignal): void => {
        combined.abort(src.reason);
    };
    if (userSignal.aborted) {
        forward(userSignal);
    }
    else if (ownerSignal.aborted) {
        forward(ownerSignal);
    }
    else {
        userSignal.addEventListener("abort", () => forward(userSignal), { once: true });
        ownerSignal.addEventListener("abort", () => forward(ownerSignal), { once: true });
    }
    return { ...options, signal: combined.signal };
}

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
    if (!active) {
        if (boundOwner) {
            try {
                fn();
            }
            catch {}
        }
        return fn;
    }

    let disposed = false;
    const wrapped = (() => {
        if (disposed) {
            return;
        }
        disposed = true;
        active.cleanups.delete(wrapped);
        fn();
    }) as T;

    const descriptors = Object.getOwnPropertyDescriptors(fn);
    for (const key of Reflect.ownKeys(descriptors)) {
        if (key === "length" || key === "name" || key === "prototype") {
            continue;
        }
        const desc = descriptors[key as keyof typeof descriptors];
        if (desc) {
            Object.defineProperty(wrapped, key, desc);
        }
    }

    active.cleanups.add(wrapped);
    return wrapped;
}

const win = window as unknown as {
    __clovernt_ipc__?: PreloadIpcBridge;
    __cloverntNativeJsHook__?: CloverJsHook & { clearOwner?: (owner: string) => void; clearContext?: () => void };
    __cloverntNativePlugins__?: Record<string, Readonly<Record<string, unknown>>>;
    __cloverntNotifyPageUnload__?: () => void;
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
const vueController = createVueHook();
const rawVue = vueController.api;
const rawStores = createStoresHook(rawWebpack, rawVue);
const rawChat = createChatHook(rawDom, rawVue, rawStores);

function createScopedUi(boundOwner?: string): CloverUiApi {
    return {
        ...rawUi,
        registerSettingsPage(config: SettingsPageConfig): () => void {
            return trackCleanup(rawUi.registerSettingsPage(config), boundOwner);
        },
        onSettingsPagesChange(listener) {
            return trackCleanup(rawUi.onSettingsPagesChange(listener), boundOwner);
        },
        mount(container, options) {
            const handle = rawUi.mount(container, options);
            const trackedDispose = trackCleanup(() => handle.dispose(), boundOwner);
            return {
                ...handle,
                dispose: trackedDispose,
            };
        },
        setHost(host: CloverSettingsHost | null, options) {
            rawUi.setHost(host, options);
            if (host !== null) {
                trackCleanup(() => {
                    if (uiRegistry().host === host) {
                        rawUi.setHost(null);
                    }
                }, boundOwner);
            }
        },
    };
}

function createScopedRuntime(boundOwner?: string): CloverRuntimeApi {
    return Object.freeze({
        ...rawRuntime,
        onPluginsChange(listener: () => void) {
            return trackCleanup(rawRuntime.onPluginsChange(listener), boundOwner);
        },
    });
}

function createScopedFonts(boundOwner?: string): CloverFontsApi {
    return Object.freeze({
        ...rawFonts,
        onChange(listener: (fonts: CloverFontSettings) => void) {
            return trackCleanup(rawFonts.onChange(listener), boundOwner);
        },
    });
}

function createScopedBridge(boundOwner?: string): CloverRendererBridgeApi {
    const scopedCache = new Map<string, CloverRendererPluginBridge>();
    return Object.freeze({
        plugin(pluginName: string): CloverRendererPluginBridge {
            const existing = scopedCache.get(pluginName);
            if (existing) {
                return existing;
            }
            const rawPlugin = rawBridge.plugin(pluginName);
            const scoped: CloverRendererPluginBridge = Object.freeze({
                pluginName: rawPlugin.pluginName,
                get transport() {
                    return rawPlugin.transport;
                },
                call: rawPlugin.call,
                callSync: rawPlugin.callSync,
                callWire: rawPlugin.callWire,
                callWireSync: rawPlugin.callWireSync,
                callTyped: rawPlugin.callTyped,
                sharedMemory: rawPlugin.sharedMemory,
                async subscribe<T = unknown>(name: string, onBatch: (batch: T[]) => void): Promise<() => void> {
                    const owner = resolveCurrentOwner(boundOwner);
                    const unsubscribe = await rawPlugin.subscribe(name, onBatch);
                    return trackCleanup(unsubscribe, owner ?? boundOwner);
                },
            });
            scopedCache.set(pluginName, scoped);
            return scoped;
        },
    });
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
        waitFor: (filter, options) => rawWebpack.waitFor(filter, mergeWaitOptions(options, boundOwner)),
        onLoad: (filter, cb) => trackCleanup(rawWebpack.onLoad(filter, cb), boundOwner),
        patchExport: (filter, patcher) => trackCleanup(rawWebpack.patchExport(filter, patcher), boundOwner),
        patchProto: (target, prop, patch) => trackCleanup(rawWebpack.patchProto(target, prop, patch), boundOwner),
    };
}

function createScopedStores(boundOwner?: string): CloverStoresApi {
    return {
        get: query => rawStores.get(query),
        waitFor: (query, options) => rawStores.waitFor(query, mergeWaitOptions(options, boundOwner)),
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

function createScopedJsHook(boundOwner?: string): CloverJsHook | undefined {
    const raw = win.__cloverntNativeJsHook__;
    if (!raw) {
        return undefined;
    }
    const wrapHandle = <T extends { remove: () => unknown }>(handle: T): T => {
        if (!handle || typeof handle !== "object" || typeof handle.remove !== "function") {
            return handle;
        }
        const origRemove = handle.remove.bind(handle);
        try {
            Object.defineProperty(handle, "remove", {
                configurable: true,
                enumerable: true,
                writable: true,
                value() {
                    if (isPageUnloading) {
                        return true;
                    }
                    return origRemove();
                },
            });
        }
        catch {}
        return handle;
    };
    const scoped: CloverJsHook = {
        status: () => raw.status(),
        discoverScripts: () => raw.discoverScripts(),
        inline(target, detour, options) {
            const owner = resolveCurrentOwner(boundOwner) ?? boundOwner ?? "renderer";
            const opts = { ...options, owner } as Parameters<CloverJsHook["inline"]>[2];
            const handle = wrapHandle(raw.inline(target, detour, opts));
            trackCleanup(() => {
                if (isPageUnloading) {
                    return;
                }
                try {
                    handle.remove();
                }
                catch {}
            }, owner);
            return handle;
        },
        inlineBatch(specs) {
            const owner = resolveCurrentOwner(boundOwner) ?? boundOwner ?? "renderer";
            const scopedSpecs = specs.map(spec => ({
                target: spec.target,
                detour: spec.detour,
                options: { ...spec.options, owner },
            }));
            const handles = raw.inlineBatch(scopedSpecs).map(wrapHandle);
            for (const handle of handles) {
                trackCleanup(() => {
                    if (isPageUnloading) {
                        return;
                    }
                    try {
                        handle.remove();
                    }
                    catch {}
                }, owner);
            }
            return handles;
        },
        patch(target, ops, options) {
            const owner = resolveCurrentOwner(boundOwner) ?? boundOwner ?? "renderer";
            const opts = { ...options, owner } as Parameters<CloverJsHook["patch"]>[2];
            const handle = wrapHandle(raw.patch(target, ops, opts));
            trackCleanup(() => {
                if (isPageUnloading) {
                    return;
                }
                try {
                    handle.remove();
                }
                catch {}
            }, owner);
            return handle;
        },
        search: query => raw.search(query),
        inspect: target => raw.inspect(target),
        enable: id => raw.enable(id),
        disable: id => raw.disable(id),
        remove: id => isPageUnloading || raw.remove(id),
        isEnabled: id => raw.isEnabled(id),
    };
    return Object.freeze(scoped);
}

function createOwnerScopedClovernt(boundOwner?: string) {
    const scopedUi = createScopedUi(boundOwner);
    let cachedJsHook: CloverJsHook | undefined;
    return {
        ...ipc,
        on(channel: string, listener: (...args: unknown[]) => void): () => void {
            return trackCleanup(ipc.on(channel, listener), boundOwner);
        },
        ui: scopedUi,
        runtime: createScopedRuntime(boundOwner),
        fonts: createScopedFonts(boundOwner),
        bridge: createScopedBridge(boundOwner),
        page: createScopedPage(boundOwner),
        dom: createScopedDom(boundOwner),
        webpack: createScopedWebpack(boundOwner),
        stores: createScopedStores(boundOwner),
        vue: createScopedVue(boundOwner),
        chat: createScopedChat(boundOwner),
        get jsHook(): CloverJsHook | undefined {
            if (!cachedJsHook) {
                cachedJsHook = createScopedJsHook(boundOwner);
            }
            return cachedJsHook;
        },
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
    existing.abortController.abort(new Error(`Plugin '${name}' unloaded`));
    const pending = [...existing.cleanups].toReversed();
    existing.cleanups.clear();
    for (const cleanup of pending) {
        try {
            await cleanup();
        }
        catch (error: unknown) {
            ipc.log(`clovernt:${name}`).error(`renderer cleanup failed: ${errorMessage(error)}`);
        }
    }
    try {
        win.__cloverntNativeJsHook__?.clearOwner?.(name);
    }
    catch {}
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
        cleanups: new Set(),
        abortController: createPluginAbortController(),
    };
    activePlugins.set(entry.name, state);
    const registerOnUnload = (fn: () => unknown): Cleanup => {
        if (typeof fn !== "function") {
            throw new TypeError("onUnload expects a cleanup function");
        }
        if (activePlugins.get(entry.name) !== state) {
            try {
                void fn();
            }
            catch {}
            return () => {};
        }
        let active = true;
        const wrapped = () => {
            if (!active) {
                return;
            }
            active = false;
            state.cleanups.delete(wrapped);
            return fn();
        };
        state.cleanups.add(wrapped);
        return () => {
            if (!active) {
                return;
            }
            active = false;
            state.cleanups.delete(wrapped);
        };
    };
    const pluginCtx: typeof cloverntGlobal | CloverRendererContext = entry.name === "clovernt-ui"
        ? cloverntGlobal
        : {
                ...createOwnerScopedClovernt(entry.name),
                name: entry.name,
                logger: ipc.log(entry.name),
                get native() {
                    return win.__cloverntNativePlugins__?.[entry.name];
                },
                onUnload: registerOnUnload,
            };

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
                let registeredUnload: unknown = null;
                if (typeof candidate === "function") {
                    const ret = await (candidate as (ctx: typeof pluginCtx) => unknown)(pluginCtx);
                    if (typeof ret === "function") {
                        state.cleanups.add(ret as () => unknown);
                    }
                }
                else if (candidate && typeof candidate === "object" && typeof (candidate as { onLoad?: unknown }).onLoad === "function") {
                    const obj = candidate as { onLoad: (ctx: typeof pluginCtx) => unknown; onUnload?: () => unknown };
                    await obj.onLoad(pluginCtx);
                    if (typeof obj.onUnload === "function") {
                        registeredUnload = obj.onUnload;
                        state.cleanups.add(() => obj.onUnload!());
                    }
                }
                else if (typeof ns.onLoad === "function") {
                    await (ns.onLoad as (ctx: typeof pluginCtx) => unknown)(pluginCtx);
                }
                if (typeof ns.onUnload === "function" && ns.onUnload !== registeredUnload) {
                    state.cleanups.add(() => (ns.onUnload as () => unknown)());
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
                const factory = (0, eval)(`(function(clovernt){\n${entry.source}\n})\n//# sourceURL=${sourceUrl}`) as (ctx: typeof pluginCtx) => unknown;
                const ret = await factory(pluginCtx);
                if (typeof ret === "function") {
                    state.cleanups.add(ret as () => unknown);
                }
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

function shouldPrewarmHooksForPage(): boolean {
    const info = rawPage.info();
    if (info.kind === "login" || info.kind === "setting" || info.kind === "profile") {
        return false;
    }
    const lowerRoute = info.route.toLowerCase();
    if (
        lowerRoute === "/tray-notification"
        || lowerRoute.startsWith("/tray-notification/")
        || lowerRoute === "/tray-menu"
        || lowerRoute.startsWith("/tray-menu/")
    ) {
        return false;
    }
    const lowerUrl = info.url.toLowerCase();
    return lowerUrl !== "about:blank"
        && !lowerUrl.includes("qqbrowser")
        && !lowerUrl.includes("hiddenwindow")
        && !lowerUrl.includes("hiddenpoolbasewin=1")
        && !lowerUrl.includes("screenshot.html")
        && !lowerUrl.includes("captcha.html")
        && !lowerUrl.includes("av-plugin");
}

win.__cloverntLoadRendererEntries__ = (entries: RendererEntry[]) => {
    if (
        entries.some(entry => entry.name !== "clovernt-ui" && entry.mode === "esm")
        && shouldPrewarmHooksForPage()
    ) {
        webpackController.prewarm();
        vueController.prewarm();
    }
    return enqueueRendererTask(async () => {
        for (const entry of entries) {
            await runSingleRendererEntry(entry);
        }
    });
};

win.__cloverntApplyRendererUpdate__ = (update: RendererPluginUpdateEvent) => enqueueRendererTask(async () => {
    if (!update || typeof update !== "object") {
        return;
    }
    if (update.action === "unload") {
        await unloadRendererPlugin(update.name);
    }
    else if (update.action === "load") {
        await runSingleRendererEntry(update.entry);
    }
});

if (typeof window !== "undefined" && typeof window.addEventListener === "function") {
    let pageCleaned = false;
    window.addEventListener("pagehide", (event: PageTransitionEvent) => {
        if (event && event.persisted) {
            return;
        }
        if (pageCleaned) {
            return;
        }
        pageCleaned = true;
        isPageUnloading = true;
        const names = Array.from(activePlugins.keys());
        for (const name of names) {
            const existing = activePlugins.get(name);
            if (!existing) {
                continue;
            }
            activePlugins.delete(name);
            try {
                existing.abortController.abort(new Error("Page unloading"));
            }
            catch {}
            const pending = [...existing.cleanups].toReversed();
            existing.cleanups.clear();
            for (const cleanup of pending) {
                try {
                    void cleanup();
                }
                catch {}
            }
        }
        try {
            win.__cloverntNotifyPageUnload__?.();
        }
        catch {}
        try {
            win.__cloverntNativeJsHook__?.clearContext?.();
        }
        catch {}
    }, { once: true });
}
