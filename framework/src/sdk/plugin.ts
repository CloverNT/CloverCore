import type { HeadersReceivedResponse, OnHeadersReceivedListenerDetails, Session } from "electron";

import type {
    Bridge,
    HostEnvironment,
    NtClientApi,
    PacketApi,
    PluginConfig,
    PluginListing,
    PluginStorage,
    ReadyEvent,
} from "../clovernt.gen";
import type { CloverEvents } from "./events";
import type { PreloadCloverApi, RendererCloverApi } from "./runtime";
import type { Cleanup, CloverIpcApi, CloverWindowsApi } from "./shared/hooks";
import type { CloverLogger } from "./shared/log";

export interface TypedPluginConfig<T extends Record<string, unknown> = Record<string, unknown>>
    extends Omit<PluginConfig, "all" | "get" | "set" | "patch"> {
    all: () => T;
    get: <K extends keyof T & string>(key: K, fallback?: T[K]) => T[K];
    set: <K extends keyof T & string>(key: K, value: T[K]) => void;
    patch: (partial: Partial<T>) => void;
}

export interface CloverContext {
    readonly name: string;
    readonly version: string;
    readonly loaderVersion: string;
    readonly qqVersion: string;
    readonly coreDir: string;
    readonly pluginsDir: string;
    readonly configDir: string;
    readonly dataDir: string;
    readonly env: HostEnvironment;
    readonly plugins: PluginListing[];
    readonly logger: CloverLogger;
    readonly events: CloverEvents;
    readonly bridge: Bridge;
    readonly packet: PacketApi;
    readonly nt: NtClientApi;
    readonly ipc: CloverIpcApi;
    readonly windows: CloverWindowsApi;
    readonly storage: PluginStorage;
    readonly electron: typeof import("electron");
    readonly app: {
        on: (event: string, listener: (...args: any[]) => void) => Cleanup;
    };
    readonly ipcMain: {
        on: (channel: string, listener: (...args: any[]) => void) => Cleanup;
        handle: (channel: string, listener: (...args: any[]) => unknown) => Cleanup;
    };

    config: <T extends Record<string, unknown> = Record<string, unknown>>(defaults?: T) => TypedPluginConfig<T>;

    onHeadersReceived: (
        session: Session,
        listener: (
            details: OnHeadersReceivedListenerDetails,
            callback: (response: HeadersReceivedResponse) => void,
        ) => void,
    ) => Cleanup;

    setTimeout: (handler: (...args: any[]) => void, ms?: number, ...args: any[]) => NodeJS.Timeout;

    setInterval: (handler: (...args: any[]) => void, ms?: number, ...args: any[]) => NodeJS.Timeout;

    onReady: (fn: (event?: ReadyEvent) => unknown) => void;

    onUnload: (fn: () => void) => Cleanup;
}

export interface PluginHooks {
    onLoad: (ctx: CloverContext) => unknown;

    onUnload?: () => unknown;
}

export type PluginSetup = (ctx: CloverContext) => unknown | (() => unknown);

export type PluginDefinition = PluginHooks | PluginSetup;

export function definePlugin(setup: PluginSetup): PluginSetup;
export function definePlugin<T extends PluginHooks>(hooks: T): T;
export function definePlugin(plugin: PluginDefinition): PluginDefinition {
    return plugin;
}

export interface CloverPreloadContext extends PreloadCloverApi {
    readonly name: string;
    readonly logger: CloverLogger;
}

export interface PreloadPluginHooks {
    onLoad: (ctx: CloverPreloadContext) => unknown;
}

export type PreloadPluginSetup = (ctx: CloverPreloadContext) => unknown;

export type PreloadPluginDefinition = PreloadPluginHooks | PreloadPluginSetup;

export function definePreloadPlugin(setup: PreloadPluginSetup): PreloadPluginSetup;
export function definePreloadPlugin<T extends PreloadPluginHooks>(hooks: T): T;
export function definePreloadPlugin(plugin: PreloadPluginDefinition): PreloadPluginDefinition {
    return plugin;
}

export interface CloverRendererContext extends RendererCloverApi {
    readonly name: string;
    readonly logger: CloverLogger;

    onUnload: (fn: () => unknown) => Cleanup;
}

export interface RendererPluginHooks {
    onLoad: (ctx: CloverRendererContext) => unknown;

    onUnload?: () => unknown;
}

export type RendererPluginSetup = (ctx: CloverRendererContext) => unknown | (() => unknown);

export type RendererPluginDefinition = RendererPluginHooks | RendererPluginSetup;

export function defineRendererPlugin(setup: RendererPluginSetup): RendererPluginSetup;
export function defineRendererPlugin<T extends RendererPluginHooks>(hooks: T): T;
export function defineRendererPlugin(plugin: RendererPluginDefinition): RendererPluginDefinition {
    return plugin;
}
