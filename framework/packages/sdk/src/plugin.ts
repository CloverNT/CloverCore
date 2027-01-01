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
    SqliteDatabase,
    SqliteRunResult,
    StorageCollection,
    StorageIndexOptions,
    StorageOpenOptions,
    StorageSortField,
    StorageUpdateResult,
} from "./clovernt.gen";
import type { CloverCommands } from "./commands";
import type { CloverEvents } from "./events";
import type { CloverJsHook } from "./jshook";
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

export type StorageBackendType = "sqlite" | "json";

export type SqliteTransactionMode = "deferred" | "immediate" | "exclusive";

export interface SqliteOpenOptions {
    readOnly?: boolean;
}

export type SqlParam = null | boolean | number | bigint | string | Uint8Array | ArrayBuffer;

export type SqlParams = readonly SqlParam[] | Record<string, SqlParam>;

export interface StorageFieldOps<V = unknown> {
    $eq?: V;
    $ne?: V;
    $gt?: V;
    $gte?: V;
    $lt?: V;
    $lte?: V;
    $in?: readonly V[];
    $nin?: readonly V[];
    $exists?: boolean;
    $contains?: string;
    $startsWith?: string;
    $endsWith?: string;
    $not?: V | StorageFieldOps<V>;
}

export type StorageDocument<T extends object = Record<string, unknown>> = T & {
    _id: string;
};

export type StorageInsertInput<T extends object = Record<string, unknown>> = T & {
    _id?: string;
    id?: string;
};

export type StorageFilter<T extends object = Record<string, unknown>> = {
    [K in keyof T]?: T[K] | StorageFieldOps<T[K]>;
} & {
    _id?: string | StorageFieldOps<string>;
    $and?: ReadonlyArray<StorageFilter<T>>;
    $or?: ReadonlyArray<StorageFilter<T>>;
    $not?: StorageFilter<T>;
    [dotPath: `${string}.${string}`]: unknown;
};

export type StorageSetFields<T extends object = Record<string, unknown>> = Partial<T> & {
    [dotPath: `${string}.${string}`]: unknown;
};

export interface StorageOperatorPatch<T extends object = Record<string, unknown>> {
    $set?: StorageSetFields<T>;
    $unset?: ReadonlyArray<keyof T & string | `${string}.${string}`> | Record<string, unknown>;
    $inc?: {
        [K in keyof T as NonNullable<T[K]> extends number ? K : never]?: number;
    } & {
        [dotPath: `${string}.${string}`]: number;
    };
    $push?: {
        [K in keyof T as NonNullable<T[K]> extends readonly unknown[] ? K : never]?: NonNullable<T[K]> extends ReadonlyArray<infer E> ? E : unknown;
    } & {
        [dotPath: `${string}.${string}`]: unknown;
    };
    $pull?: {
        [K in keyof T as NonNullable<T[K]> extends readonly unknown[] ? K : never]?: NonNullable<T[K]> extends ReadonlyArray<infer E> ? E : unknown;
    } & {
        [dotPath: `${string}.${string}`]: unknown;
    };
}

export type StoragePatch<T extends object = Record<string, unknown>> =
    | StorageOperatorPatch<T>
    | StorageSetFields<T>;

export interface TypedStorageSortField<T extends object = Record<string, unknown>>
    extends Omit<StorageSortField, "field"> {
    field: keyof T & string | "_id" | `${string}.${string}`;
    order?: "asc" | "desc";
}

export interface TypedStorageFindOptions<T extends object = Record<string, unknown>> {
    sort?:
        | Array<TypedStorageSortField<T>>
        | Partial<Record<keyof T & string | "_id" | `${string}.${string}`, 1 | -1 | "asc" | "desc">>;
    limit?: number;
    offset?: number;
}

export interface TypedStorageCollection<T extends object = Record<string, unknown>>
    extends Omit<
        StorageCollection,
        | "insert"
        | "insertMany"
        | "upsert"
        | "findById"
        | "findOne"
        | "find"
        | "count"
        | "exists"
        | "updateById"
        | "updateOne"
        | "updateMany"
        | "replaceById"
        | "deleteOne"
        | "deleteMany"
        | "ensureIndex"
        | "dropIndex"
    > {
    insert: (doc: StorageInsertInput<T>) => string;
    insertMany: (docs: ReadonlyArray<StorageInsertInput<T>>) => string[];
    upsert: (doc: StorageInsertInput<T>) => string;
    findById: (id: string) => StorageDocument<T> | undefined;
    findOne: (filter?: StorageFilter<T>) => StorageDocument<T> | undefined;
    find: (filter?: StorageFilter<T>, options?: TypedStorageFindOptions<T>) => Array<StorageDocument<T>>;
    count: (filter?: StorageFilter<T>) => number;
    exists: (filter?: StorageFilter<T>) => boolean;
    updateById: (id: string, patch: StoragePatch<T>) => boolean;
    updateOne: (filter: StorageFilter<T>, patch: StoragePatch<T>) => StorageUpdateResult;
    updateMany: (filter: StorageFilter<T>, patch: StoragePatch<T>) => StorageUpdateResult;
    replaceById: (id: string, doc: StorageInsertInput<T>) => boolean;
    deleteOne: (filter: StorageFilter<T>) => boolean;
    deleteMany: (filter: StorageFilter<T>) => number;
    ensureIndex: (field: keyof T & string | `${string}.${string}`, options?: StorageIndexOptions) => void;
    dropIndex: (field: keyof T & string | `${string}.${string}`) => boolean;
}

export interface TypedSqliteDatabase
    extends Omit<SqliteDatabase, "run" | "query" | "queryOne" | "transaction"> {
    run: (sql: string, params?: SqlParams) => SqliteRunResult;
    query: <TRow extends object = Record<string, unknown>>(sql: string, params?: SqlParams) => TRow[];
    queryOne: <TRow extends object = Record<string, unknown>>(sql: string, params?: SqlParams) => TRow | undefined;
    transaction: <R>(fn: () => R, mode?: SqliteTransactionMode) => R;
}

export interface TypedPluginStorage
    extends Omit<PluginStorage, "get" | "set" | "collection" | "transaction" | "sqlite"> {
    get: {
        <T>(key: string, fallback: T): T;
        <T = unknown>(key: string, fallback?: T): T | undefined;
    };
    set: <T = unknown>(key: string, value: T) => void;
    collection: <T extends object = Record<string, unknown>>(name: string) => TypedStorageCollection<T>;
    transaction: <R>(fn: () => R, mode?: SqliteTransactionMode) => R;
    sqlite: () => TypedSqliteDatabase | null;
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
    readonly commands: CloverCommands;
    readonly bridge: Bridge;
    readonly jsHook: CloverJsHook;
    readonly packet: PacketApi;
    readonly nt: NtClientApi;
    readonly ipc: CloverIpcApi;
    readonly windows: CloverWindowsApi;
    readonly storage: TypedPluginStorage;
    readonly electron: typeof import("electron");
    readonly app: {
        on: (event: string, listener: (...args: any[]) => void) => Cleanup;
    };
    readonly ipcMain: {
        on: (channel: string, listener: (...args: any[]) => void) => Cleanup;
        handle: (channel: string, listener: (...args: any[]) => unknown) => Cleanup;
    };

    openStorage: (options?: StorageOpenOptions) => TypedPluginStorage;

    sqlite: (filename?: string, options?: boolean | SqliteOpenOptions) => TypedSqliteDatabase;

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

/** Cleanup returned by a preload entry; the host calls it when the plugin unloads. */
export type PreloadCleanup = () => unknown;

/** A preload entry may return a cleanup, a promise resolving to one, or nothing. */
export type PreloadSetupResult = void | PreloadCleanup | Promise<void | PreloadCleanup>;

export interface PreloadPluginHooks {
    onLoad: (ctx: CloverPreloadContext) => PreloadSetupResult;

    onUnload?: () => unknown;
}

export type PreloadPluginSetup = (ctx: CloverPreloadContext) => PreloadSetupResult;

export type PreloadPluginDefinition = PreloadPluginHooks | PreloadPluginSetup;

export function definePreloadPlugin(setup: PreloadPluginSetup): PreloadPluginSetup;
export function definePreloadPlugin<T extends PreloadPluginHooks>(hooks: T): T;
export function definePreloadPlugin(plugin: PreloadPluginDefinition): PreloadPluginDefinition {
    return plugin;
}

export interface CloverRendererContext extends RendererCloverApi {
    readonly name: string;
    readonly logger: CloverLogger;
    readonly native?: Readonly<Record<string, unknown>>;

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
