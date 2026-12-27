import type {
    Cleanup,
    CloverMutableWindowOptions,
    CloverPageInfo,
    CloverWindowFilter,
    CloverWindowInfo,
    CloverWindowKind,
    CloverWindowsApi,
} from "../../sdk/src/shared/hooks";
import type { CloverLogger } from "../../sdk/src/shared/log";
import { createRequire } from "node:module";
import {
    BrowserWindow,
    type BrowserWindowConstructorOptions,
    webContents,
    type WebContents,
    type WebPreferences,
} from "electron";
import { isTrustedOrigin } from "../../protocol/src/trust";
import { inferWindowKind, normalizeRoute } from "../../protocol/src/window-kind";
import { errorMessage } from "../../sdk/src/shared/errors";
import { observeWebContentsLifecycle } from "./web-contents-lifecycle";

const ALLOWED_MUTABLE_WEB_PREFS = [
    "backgroundThrottling",
    "spellcheck",
    "autoplayPolicy",
    "defaultFontSize",
    "minimumFontSize",
] as const;

interface BeforeCreateEntry {
    id: number;
    owner: string;
    handler: (options: CloverMutableWindowOptions) => void;
}

interface CreatedEntry {
    id: number;
    owner: string;
    handler: (win: CloverWindowInfo) => Cleanup | void;
    cleanups: Map<number, Cleanup>;
}

const reportedPages = new Map<number, CloverPageInfo>();
const notifiedWindowIds = new Set<number>();
const trackedContents = new WeakSet<WebContents>();
const ownedBlankAuxWindows = new Map<number, Set<BrowserWindow>>();
const beforeCreateEntries: BeforeCreateEntry[] = [];
const createdEntries: CreatedEntry[] = [];
const globalScopedWindowsCache = new Map<string, CloverWindowsApi>();
let nextHookId = 1;
let installedOnModule: object | null = null;
let activeElectron: typeof import("electron") | null = null;
let activeLogger: CloverLogger | undefined;

function getElectron(): typeof import("electron") {
    if (activeElectron) {
        return activeElectron;
    }
    try {
        const req = createRequire(__filename);
        return req("electron") as typeof import("electron");
    }
    catch {
        return { BrowserWindow, webContents } as unknown as typeof import("electron");
    }
}

function logWarn(msg: string): void {
    activeLogger?.warn(msg);
}

function isTrustedContents(contents: WebContents): boolean {
    if (contents.isDestroyed()) {
        return false;
    }
    if (isTrustedOrigin(contents.mainFrame?.origin)) {
        return true;
    }
    const url = typeof contents.getURL === "function"
        ? contents.getURL()
        : "";
    return url.startsWith("app://.");
}

function matchesWindowFilter(info: CloverWindowInfo, filter?: CloverWindowFilter): boolean {
    if (!filter?.kind) {
        return true;
    }
    return Array.isArray(filter.kind)
        ? filter.kind.includes(info.kind)
        : info.kind === filter.kind;
}

function isBlankAuxUrl(url: string | undefined): boolean {
    if (typeof url !== "string") {
        return false;
    }
    const trimmed = url.trim().toLowerCase();
    return trimmed === "" || trimmed === "about:blank";
}

function trackBlankAuxWindow(ownerId: number, childWindow: BrowserWindow): void {
    if (!childWindow || typeof childWindow.isDestroyed !== "function" || childWindow.isDestroyed()) {
        return;
    }
    let set = ownedBlankAuxWindows.get(ownerId);
    if (!set) {
        set = new Set();
        ownedBlankAuxWindows.set(ownerId, set);
    }
    if (set.has(childWindow)) {
        return;
    }
    set.add(childWindow);
    const removeChild = (): void => {
        const cur = ownedBlankAuxWindows.get(ownerId);
        if (!cur) {
            return;
        }
        cur.delete(childWindow);
        if (cur.size === 0) {
            ownedBlankAuxWindows.delete(ownerId);
        }
    };
    const emitter = childWindow as unknown as {
        once?: (event: string, listener: () => void) => void;
    };
    emitter.once?.("closed", removeChild);
}

function disposeOwnedBlankAuxWindows(ownerId: number): void {
    const children = ownedBlankAuxWindows.get(ownerId);
    if (!children || children.size === 0) {
        return;
    }
    ownedBlankAuxWindows.delete(ownerId);
    for (const childWindow of [...children]) {
        try {
            if (typeof childWindow.isDestroyed === "function" && childWindow.isDestroyed()) {
                continue;
            }
            const childUrl = typeof childWindow.webContents?.getURL === "function"
                ? childWindow.webContents.getURL()
                : "";
            if (!isBlankAuxUrl(childUrl)) {
                continue;
            }
            if (typeof childWindow.close === "function") {
                childWindow.close();
            }
            // QQNT may intercept close() to hide pooled aux windows; destroy guarantees
            // the orphaned about:blank document cannot keep pinning the old opener realm.
            if (
                typeof childWindow.isDestroyed === "function"
                && !childWindow.isDestroyed()
                && typeof childWindow.destroy === "function"
            ) {
                childWindow.destroy();
            }
        }
        catch (error: unknown) {
            logWarn(`failed to dispose auxiliary about:blank window for owner ${ownerId}: ${errorMessage(error)}`);
        }
    }
}

function buildWindowInfo(contents: WebContents, electronMod = getElectron()): CloverWindowInfo | null {
    if (!isTrustedContents(contents)) {
        return null;
    }
    const reported = reportedPages.get(contents.id);
    const url = (typeof contents.getURL === "function"
        ? contents.getURL()
        : "") || reported?.url || "";
    const route = reported?.route || normalizeRoute(url);
    const bw = typeof electronMod.BrowserWindow?.fromWebContents === "function"
        ? electronMod.BrowserWindow.fromWebContents(contents)
        : null;
    const name = reported?.name || "";
    const kind = reported?.kind && reported.kind !== "other"
        ? reported.kind
        : inferWindowKind(name, route, url);

    return {
        id: contents.id,
        kind,
        name,
        route,
        url,
        browserWindow: bw,
        reload: () => {
            if (!contents.isDestroyed()) {
                disposeOwnedBlankAuxWindows(contents.id);
                contents.reload();
            }
        },
        openDevTools: () => {
            if (!contents.isDestroyed()) {
                contents.openDevTools({ mode: "detach" });
            }
        },
    };
}

function notifyCreatedIfReady(contents: WebContents, electronMod = getElectron()): boolean {
    if (contents.isDestroyed()) {
        return false;
    }
    if (notifiedWindowIds.has(contents.id)) {
        return true;
    }
    const info = buildWindowInfo(contents, electronMod);
    if (!info) {
        return false;
    }
    notifiedWindowIds.add(contents.id);
    for (const entry of [...createdEntries]) {
        try {
            const cleanup = entry.handler(info);
            if (typeof cleanup === "function") {
                entry.cleanups.set(info.id, cleanup);
            }
        }
        catch (error: unknown) {
            logWarn(`windows.onCreated handler (${entry.owner}) failed: ${errorMessage(error)}`);
        }
    }
    return true;
}

function cleanupDestroyedWindow(contentsId: number): void {
    disposeOwnedBlankAuxWindows(contentsId);
    reportedPages.delete(contentsId);
    notifiedWindowIds.delete(contentsId);
    for (const entry of createdEntries) {
        const cleanup = entry.cleanups.get(contentsId);
        if (cleanup) {
            entry.cleanups.delete(contentsId);
            try {
                cleanup();
            }
            catch (error: unknown) {
                logWarn(`windows.onCreated cleanup (${entry.owner}) failed: ${errorMessage(error)}`);
            }
        }
    }
}

function trackWebContentsLifecycle(contents: WebContents, electronMod: typeof import("electron")): void {
    if (!contents || trackedContents.has(contents)) {
        return;
    }
    trackedContents.add(contents);

    const id = contents.id;
    const emitter = contents as unknown as {
        on?: (event: string, listener: (...args: any[]) => void) => void;
        removeListener?: (event: string, listener: (...args: any[]) => void) => void;
    };

    let readyListenersAttached = false;
    const detachReadyListeners = (): void => {
        if (!readyListenersAttached) {
            return;
        }
        readyListenersAttached = false;
        emitter.removeListener?.("did-navigate", onMaybeReady);
        emitter.removeListener?.("did-navigate-in-page", onMaybeReady);
        emitter.removeListener?.("dom-ready", onMaybeReady);
    };

    function onMaybeReady(): void {
        if (notifyCreatedIfReady(contents, electronMod)) {
            detachReadyListeners();
        }
    }

    observeWebContentsLifecycle(contents, {
        onDestroyed: () => {
            detachReadyListeners();
            cleanupDestroyedWindow(id);
        },
        onMainFrameNavigate: () => {
            disposeOwnedBlankAuxWindows(id);
            reportedPages.delete(id);
        },
        onRenderProcessGone: () => {
            disposeOwnedBlankAuxWindows(id);
            reportedPages.delete(id);
        },
        onDidCreateWindow: (childWindow, details) => {
            if (!isBlankAuxUrl(details.url)) {
                return;
            }
            const ownerUrl = typeof contents.getURL === "function"
                ? contents.getURL().toLowerCase()
                : "";
            if (ownerUrl.includes("qqbrowser")) {
                return;
            }
            trackBlankAuxWindow(id, childWindow);
        },
    });

    if (!notifyCreatedIfReady(contents, electronMod) && typeof emitter.on === "function") {
        readyListenersAttached = true;
        emitter.on("did-navigate", onMaybeReady);
        emitter.on("did-navigate-in-page", onMaybeReady);
        emitter.on("dom-ready", onMaybeReady);
    }
}

export function sanitizeBeforeCreateOptions(
    rawOptions: BrowserWindowConstructorOptions | undefined,
): BrowserWindowConstructorOptions {
    const base = rawOptions && typeof rawOptions === "object"
        ? { ...rawOptions }
        : {};
    if (beforeCreateEntries.length === 0) {
        return base;
    }

    const origWp: WebPreferences | undefined = base.webPreferences && typeof base.webPreferences === "object"
        ? { ...base.webPreferences }
        : undefined;

    const mutableWp: NonNullable<CloverMutableWindowOptions["webPreferences"]> = {};
    if (origWp) {
        for (const key of ALLOWED_MUTABLE_WEB_PREFS) {
            if (origWp[key] !== undefined) {
                (mutableWp as Record<string, unknown>)[key] = origWp[key];
            }
        }
    }

    const draft: CloverMutableWindowOptions = {
        ...base,
        webPreferences: mutableWp,
    };

    for (const entry of [...beforeCreateEntries]) {
        try {
            entry.handler(draft);
        }
        catch (error: unknown) {
            logWarn(`windows.onBeforeCreate handler (${entry.owner}) failed: ${errorMessage(error)}`);
        }
    }

    const safeWp: WebPreferences = origWp
        ? { ...origWp }
        : {};
    if (draft.webPreferences && typeof draft.webPreferences === "object") {
        for (const key of ALLOWED_MUTABLE_WEB_PREFS) {
            const val = (draft.webPreferences as Record<string, unknown>)[key];
            if (val !== undefined) {
                (safeWp as Record<string, unknown>)[key] = val;
            }
        }
    }
    if (origWp) {
        safeWp.preload = origWp.preload;
        safeWp.sandbox = origWp.sandbox;
        safeWp.contextIsolation = origWp.contextIsolation;
        safeWp.nodeIntegration = origWp.nodeIntegration;
        safeWp.nodeIntegrationInWorker = origWp.nodeIntegrationInWorker;
        safeWp.nodeIntegrationInSubFrames = origWp.nodeIntegrationInSubFrames;
        safeWp.webSecurity = origWp.webSecurity;
        safeWp.allowRunningInsecureContent = origWp.allowRunningInsecureContent;
        safeWp.experimentalFeatures = origWp.experimentalFeatures;
    }

    return {
        ...draft,
        webPreferences: origWp || Object.keys(safeWp).length > 0
            ? safeWp
            : undefined,
    };
}

export function installWindowsHook(
    logger?: CloverLogger,
    electronOverride?: typeof import("electron"),
): void {
    activeLogger = logger;
    const electronMod = electronOverride ?? getElectron();
    activeElectron = electronMod;
    if (installedOnModule === electronMod) {
        return;
    }
    installedOnModule = electronMod;

    const OriginalBrowserWindow = electronMod.BrowserWindow;
    if (typeof OriginalBrowserWindow === "function") {
        const PatchedBrowserWindow = new Proxy(OriginalBrowserWindow, {
            construct(Target, argArray, newTarget) {
                const typedArgs = argArray as unknown[];
                const rawOpts = typedArgs[0] as BrowserWindowConstructorOptions | undefined;
                const finalOpts = sanitizeBeforeCreateOptions(rawOpts);
                const nextArgs = typedArgs.length > 0
                    ? [
                            finalOpts,
                            ...typedArgs.slice(1),
                        ]
                    : [finalOpts];
                const instance = Reflect.construct(Target, nextArgs, newTarget) as BrowserWindow;
                if (instance?.webContents) {
                    trackWebContentsLifecycle(instance.webContents, electronMod);
                }
                return instance;
            },
        });

        try {
            const desc = Object.getOwnPropertyDescriptor(electronMod, "BrowserWindow");
            if (!desc || desc.configurable) {
                Object.defineProperty(electronMod, "BrowserWindow", {
                    configurable: true,
                    enumerable: desc?.enumerable ?? true,
                    get: () => PatchedBrowserWindow,
                });
            }
        }
        catch (error: unknown) {
            logWarn(`failed to install BrowserWindow constructor proxy: ${errorMessage(error)}`);
        }
    }

    if (typeof electronMod.webContents?.getAllWebContents === "function") {
        for (const contents of electronMod.webContents.getAllWebContents()) {
            trackWebContentsLifecycle(contents, electronMod);
        }
    }
    if (typeof electronMod.app?.on === "function") {
        electronMod.app.on("web-contents-created", (_event, contents) => {
            trackWebContentsLifecycle(contents, electronMod);
        });
    }
}

export function reportPageInfo(webContentsId: number, info: CloverPageInfo): void {
    if (!info || typeof info !== "object") {
        return;
    }
    const route = typeof info.route === "string"
        ? info.route
        : "";
    const name = typeof info.name === "string"
        ? info.name
        : "";
    const url = typeof info.url === "string"
        ? info.url
        : "";
    const kind = typeof info.kind === "string"
        ? info.kind
        : inferWindowKind(name, route, url);
    reportedPages.set(webContentsId, { kind, name, route, url });

    const electronMod = getElectron();
    if (typeof electronMod.webContents?.fromId === "function") {
        const contents = electronMod.webContents.fromId(webContentsId);
        if (contents) {
            notifyCreatedIfReady(contents, electronMod);
        }
    }
}

export function getWindowKindForWebContents(webContentsId: number): CloverWindowKind {
    const reported = reportedPages.get(webContentsId);
    if (reported) {
        return reported.kind;
    }
    const electronMod = getElectron();
    const contents = typeof electronMod.webContents?.fromId === "function"
        ? electronMod.webContents.fromId(webContentsId)
        : undefined;
    if (!contents || contents.isDestroyed()) {
        return "other";
    }
    const url = typeof contents.getURL === "function"
        ? contents.getURL()
        : "";
    return inferWindowKind("", normalizeRoute(url), url);
}

export function listWindows(filter?: CloverWindowFilter): CloverWindowInfo[] {
    const electronMod = getElectron();
    if (typeof electronMod.webContents?.getAllWebContents !== "function") {
        return [];
    }
    const out: CloverWindowInfo[] = [];
    for (const contents of electronMod.webContents.getAllWebContents()) {
        const info = buildWindowInfo(contents, electronMod);
        if (info && matchesWindowFilter(info, filter)) {
            out.push(info);
        }
    }
    return out;
}

export function reloadWindows(filter?: CloverWindowFilter): number {
    const targets = listWindows(filter);
    for (const win of targets) {
        win.reload();
    }
    return targets.length;
}

function removeCreatedEntry(entry: CreatedEntry): void {
    const idx = createdEntries.indexOf(entry);
    if (idx >= 0) {
        createdEntries.splice(idx, 1);
    }
    for (const cleanup of [
        ...entry.cleanups.values(),
    ].toReversed()) {
        try {
            cleanup();
        }
        catch (error: unknown) {
            logWarn(`windows.onCreated cleanup (${entry.owner}) failed: ${errorMessage(error)}`);
        }
    }
    entry.cleanups.clear();
}

export function clearWindowsOwner(ownerKey: string): void {
    globalScopedWindowsCache.delete(ownerKey);
    for (let i = beforeCreateEntries.length - 1; i >= 0; i--) {
        if (beforeCreateEntries[i].owner === ownerKey) {
            beforeCreateEntries.splice(i, 1);
        }
    }
    for (const entry of [...createdEntries]) {
        if (entry.owner === ownerKey) {
            removeCreatedEntry(entry);
        }
    }
}

export function createScopedWindowsApi(
    ownerKey: string,
    registerCleanup?: (fn: () => void) => boolean,
): CloverWindowsApi {
    if (!registerCleanup) {
        const cached = globalScopedWindowsCache.get(ownerKey);
        if (cached) {
            return cached;
        }
    }
    const api: CloverWindowsApi = {
        list: filter => listWindows(filter),
        reload: filter => reloadWindows(filter),
        onBeforeCreate(handler) {
            if (typeof handler !== "function") {
                throw new TypeError("windows.onBeforeCreate: handler must be a function");
            }
            const entry: BeforeCreateEntry = {
                id: nextHookId++,
                owner: ownerKey,
                handler,
            };
            beforeCreateEntries.push(entry);
            let active = true;
            const cleanup: Cleanup = () => {
                if (!active) {
                    return;
                }
                active = false;
                const idx = beforeCreateEntries.indexOf(entry);
                if (idx >= 0) {
                    beforeCreateEntries.splice(idx, 1);
                }
            };
            if (registerCleanup && !registerCleanup(cleanup)) {
                cleanup();
            }
            return cleanup;
        },
        onCreated(handler, options) {
            if (typeof handler !== "function") {
                throw new TypeError("windows.onCreated: handler must be a function");
            }
            const entry: CreatedEntry = {
                id: nextHookId++,
                owner: ownerKey,
                handler,
                cleanups: new Map(),
            };
            createdEntries.push(entry);
            let active = true;
            const cleanup: Cleanup = () => {
                if (!active) {
                    return;
                }
                active = false;
                removeCreatedEntry(entry);
            };
            if (registerCleanup && !registerCleanup(cleanup)) {
                cleanup();
                return cleanup;
            }
            if (options?.immediate ?? true) {
                for (const win of listWindows()) {
                    if (!active) {
                        break;
                    }
                    notifiedWindowIds.add(win.id);
                    try {
                        const winCleanup = handler(win);
                        if (typeof winCleanup === "function") {
                            entry.cleanups.set(win.id, winCleanup);
                        }
                    }
                    catch (error: unknown) {
                        logWarn(`windows.onCreated immediate handler (${ownerKey}) failed: ${errorMessage(error)}`);
                    }
                }
            }
            return cleanup;
        },
    };
    if (!registerCleanup) {
        globalScopedWindowsCache.set(ownerKey, api);
    }
    return api;
}
