import type { HeadersReceivedResponse, OnHeadersReceivedListenerDetails, Session } from "electron";

import type {
    Bridge,
    HostEnvironment,
    NtClientApi,
    PacketApi,
    PluginConfig,
    PluginListing,
    PluginScan,
    PluginStorage,
    ReadyEvent,
} from "../clovernt.gen";
import type { CloverLogger } from "../shared/log";
import type { CloverPluginLifecycleResult, CloverPluginLoader, CloverPluginUnitDescriptor } from "../shared/public";
import type { CloverEvents } from "./events";

export type LoadedPlugin = PluginListing;

export type DiscoveredPlugin = PluginScan;

export type PluginUnitDescriptor = CloverPluginUnitDescriptor;

export type LifecycleResult = CloverPluginLifecycleResult;

export type LoaderConfig = CloverPluginLoader;

export type EnvironmentInfo = HostEnvironment;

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
    readonly env: EnvironmentInfo;
    readonly plugins: LoadedPlugin[];
    readonly logger: CloverLogger;
    readonly events: CloverEvents;
    readonly bridge: Bridge;
    readonly packet: PacketApi;
    readonly nt: NtClientApi;
    readonly storage: PluginStorage;
    readonly electron: typeof import("electron");
    readonly app: {
        on: (event: string, listener: (...args: any[]) => void) => void;
    };
    readonly ipcMain: {
        on: (channel: string, listener: (...args: any[]) => void) => void;
        handle: (channel: string, listener: (...args: any[]) => unknown) => void;
    };

    config: <T extends Record<string, unknown> = Record<string, unknown>>(defaults?: T) => TypedPluginConfig<T>;

    onHeadersReceived: (
        session: Session,
        listener: (
            details: OnHeadersReceivedListenerDetails,
            callback: (response: HeadersReceivedResponse) => void,
        ) => void,
    ) => void;

    setTimeout: (handler: (...args: any[]) => void, ms?: number, ...args: any[]) => NodeJS.Timeout;

    setInterval: (handler: (...args: any[]) => void, ms?: number, ...args: any[]) => NodeJS.Timeout;

    onReady: (fn: (event?: ReadyEvent) => unknown) => void;

    onUnload: (fn: () => void) => void;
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
