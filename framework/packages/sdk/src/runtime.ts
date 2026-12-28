import type {
    Bridge,
    CloverPluginLoaderConfig,
    HostEnvironment,
    NtClientApi,
    PacketApi,
    PluginListing,
    StorageOpenOptions,
} from "./clovernt.gen";
import type { CloverCommands } from "./commands";
import type { CloverEvents } from "./events";
import type { CloverJsHook } from "./jshook";
import type { SqliteOpenOptions, TypedPluginConfig, TypedPluginStorage, TypedSqliteDatabase } from "./plugin";
import type {
    CloverChatApi,
    CloverDomApi,
    CloverIpcApi,
    CloverPageApi,
    CloverStoresApi,
    CloverVueApi,
    CloverWebpackApi,
    CloverWindowsApi,
} from "./shared/hooks";
import type { CloverLogger } from "./shared/log";
import type { CloverFontsApi, CloverRendererBridgeApi, CloverRuntimeApi } from "./shared/public";
import type { CloverUiApi } from "./shared/settings";
import { missingRuntimeBinding } from "./loader";

export interface Deasync {
    loopWhile: (predicate: () => boolean) => void;

    await: <T>(promise: PromiseLike<T>) => T;
}

export interface MainCloverApi {
    readonly version: string;
    readonly loaderVersion: string;
    readonly qqVersion: string;
    readonly coreDir: string;
    readonly pluginsDir: string;
    readonly env: HostEnvironment;
    readonly plugins: PluginListing[];
    readonly deasync: Deasync;
    readonly events: CloverEvents;
    readonly commands: CloverCommands;
    readonly bridge: Bridge;
    readonly jsHook: CloverJsHook;
    readonly packet: PacketApi;
    readonly nt: NtClientApi;
    readonly ipc: CloverIpcApi;
    readonly windows: CloverWindowsApi;

    log: (scope: string) => CloverLogger;

    storage: {
        (options?: StorageOpenOptions): TypedPluginStorage;
        (pluginName: string, options?: StorageOpenOptions): TypedPluginStorage;
    };

    sqlite: (filename?: string, options?: boolean | SqliteOpenOptions) => TypedSqliteDatabase;

    config: {
        <T extends Record<string, unknown> = Record<string, unknown>>(defaults?: T): TypedPluginConfig<T>;
        <T extends Record<string, unknown> = Record<string, unknown>>(
            pluginName: string,
            defaults?: T,
        ): TypedPluginConfig<T>;
    };

    loadPlugin: (name: string) => boolean;

    unloadPlugin: (name: string) => boolean;

    reloadPlugin: (name: string) => boolean;

    enablePlugin: (name: string) => boolean;

    disablePlugin: (name: string) => boolean;

    isPluginDisabled: (name: string) => boolean;

    rescan: () => number;

    registerLoader: (config: CloverPluginLoaderConfig) => boolean;

    unregisterLoader: (id: string) => boolean;
}

export interface PreloadCloverApi {
    readonly bridge: CloverRendererBridgeApi;

    log: (scope: string) => CloverLogger;

    invoke: (channel: string, ...args: unknown[]) => Promise<unknown>;

    send: (channel: string, ...args: unknown[]) => void;

    on: (channel: string, listener: (...args: unknown[]) => void) => () => void;
}

export interface RendererCloverApi extends PreloadCloverApi {
    readonly ui: CloverUiApi;

    readonly runtime: CloverRuntimeApi;

    readonly fonts: CloverFontsApi;

    readonly page: CloverPageApi;

    readonly dom: CloverDomApi;

    readonly webpack: CloverWebpackApi;

    readonly stores: CloverStoresApi;

    readonly vue: CloverVueApi;

    readonly chat: CloverChatApi;

    /** Available when CloverRenderer native module is injected into the renderer process. */
    readonly jsHook?: CloverJsHook;
}

export type CloverApi = MainCloverApi | PreloadCloverApi | RendererCloverApi;

/**
 * The runtime object installed by the framework, read on every access so a runtime installed after this copy loaded is
 * the one plugins see.
 */
export function cloverntGlobal(): MainCloverApi {
    const installed = (globalThis as { clovernt?: MainCloverApi }).clovernt;
    if (!installed) {
        throw missingRuntimeBinding("clovernt");
    }
    return installed;
}

/** The preload/renderer IPC runtime (`globalThis.clovernt`), or `undefined` outside a trusted QQ page. */
export function preloadGlobal(): PreloadCloverApi | undefined {
    const installed = cloverntGlobal() as unknown as Record<string, unknown>;
    if (
        typeof installed.invoke === "function"
        && typeof installed.send === "function"
        && typeof installed.on === "function"
    ) {
        return installed as unknown as PreloadCloverApi;
    }
    return undefined;
}

/** The renderer main-world runtime (`window.clovernt`), or `undefined` outside a trusted top-level renderer page. */
export function rendererGlobal(): RendererCloverApi | undefined {
    const installed = cloverntGlobal() as unknown as Record<string, unknown>;
    if ("ui" in installed && typeof installed.invoke === "function") {
        return installed as unknown as RendererCloverApi;
    }
    return undefined;
}

export const clovernt: MainCloverApi = new Proxy({}, {
    get: (_target, property): unknown => Reflect.get(cloverntGlobal(), property),
    set: (_target, property, value) => Reflect.set(cloverntGlobal(), property, value),
    has: (_target, property) => property in cloverntGlobal(),
}) as MainCloverApi;

export const cloverntPreload: PreloadCloverApi = new Proxy({}, {
    get: (_target, property): unknown => Reflect.get(preloadGlobal() ?? {}, property),
}) as PreloadCloverApi;

export const cloverntRenderer: RendererCloverApi = new Proxy({}, {
    get: (_target, property): unknown => Reflect.get(rendererGlobal() ?? {}, property),
}) as RendererCloverApi;
