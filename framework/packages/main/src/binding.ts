import type { NativeCommands, PluginManager } from "../../protocol/src/clovernt.gen";
import type { GuardSetResult } from "../../protocol/src/guard";
import process from "node:process";

export interface ActiveJsUnit {
    readonly key: string;
    readonly name: string;
    readonly directory: string;
    readonly format?: "esm" | "cjs";
    readonly epoch: number;
    readonly preloadPath?: string;
    readonly rendererPath?: string;
}

export interface JsUnitLifecycleEvent {
    readonly type: "load" | "unload";
    readonly key: string;
    readonly name: string;
    readonly epoch: number;
    readonly hasPreload: boolean;
    readonly hasRenderer: boolean;
}

export interface DebugLogRecord {
    readonly seq: number;
    readonly timestampMs: number;
    readonly time: string;
    readonly level: number;
    readonly levelName: string;
    readonly title: string;
    readonly text: string;
}

export interface DebugLoggerInfo {
    readonly title: string;
    readonly minLevel: number;
    readonly minLevelName: string;
}

export interface DebugEventTopicInfo {
    readonly topic: string;
    readonly listenerCount: number;
}

export interface DebugBridgeNamespaceInfo {
    readonly plugin: string;
    readonly exposed: ReadonlyArray<{
        readonly name: string;
        readonly ownerKey: string;
        readonly visibility: "public" | "private";
    }>;
    readonly rpcs: ReadonlyArray<{
        readonly name: string;
        readonly ownerKey: string;
        readonly visibility: "public" | "private";
        readonly exposure: "main" | "renderer";
        readonly execution: "inline" | "jsThread" | "workerPool";
        readonly supportsWire: boolean;
    }>;
    readonly streams: ReadonlyArray<{
        readonly name: string;
        readonly ownerKey: string;
        readonly visibility: "public" | "private";
        readonly exposure: "main" | "renderer";
        readonly capacity: number;
        readonly maxBatchSize: number;
        readonly overflow: "dropOldest" | "dropNewest" | "coalesceLatest" | "block";
        readonly subscriberCount: number;
    }>;
    readonly sharedMemories: ReadonlyArray<{
        readonly name: string;
        readonly ownerKey: string;
        readonly visibility: "public" | "private";
        readonly byteLength: number;
    }>;
}

export interface CloverBinding {
    readonly version: string;
    readonly loaderVersion: string;
    readonly qqVersion: string;
    readonly coreDir: string;
    readonly pluginsDir: string;
    readonly configDir: string;
    readonly dataDir: string;
    readonly coreConfigDir: string;
    readonly coreDataDir: string;
    readonly pluginManager: PluginManager;

    getGuardLocked: () => number | null;
    setGuardLocked: (families: number, locked: boolean) => Promise<GuardSetResult>;

    bridgeInvoke: (targetPlugin: string, name: string, callArgs: unknown[]) => Promise<unknown>;
    bridgeInvokeWire: (targetPlugin: string, name: string, frame: Uint8Array) => Promise<Uint8Array>;
    bridgeSubscribe: (targetPlugin: string, name: string) => number;
    bridgeUnsubscribe: (subId: number) => boolean;
    setBridgeStreamSink: (sink: ((subId: number, batch: unknown[]) => void) | null) => void;
    bridgeGet: (targetPlugin: string, name: string) => unknown;

    inspectBridge: () => DebugBridgeNamespaceInfo[];
    inspectEvents: () => DebugEventTopicInfo[];

    setLogSink: (sink: ((entry: DebugLogRecord) => void) | null) => void;
    getRecentLogs: (limit?: number) => DebugLogRecord[];
    listLoggers: () => DebugLoggerInfo[];
    setLoggerLevel: (title: string, level: number) => boolean;

    getActiveJsUnits: () => ActiveJsUnit[];
    setLifecycleHook: (hook: ((event: JsUnitLifecycleEvent) => void) | null) => void;
    setContextDecorator: (
        decorator: ((
            ctx: Record<string, unknown>,
            ownerKey: string,
            registerCleanup: (fn: () => void) => boolean,
        ) => void) | null,
    ) => void;
    resolveCallerOwner: () => string;
    commandsForOwner: (ownerKey?: string) => NativeCommands;
}

export function loadBinding(): CloverBinding {
    return (process as unknown as { _linkedBinding: (name: string) => CloverBinding })._linkedBinding("clovernt");
}
