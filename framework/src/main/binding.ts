import type { PluginManager } from "../clovernt.gen";
import type { GuardSetResult } from "../shared/guard";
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

export interface CloverBinding {
    readonly version: string;
    readonly loaderVersion: string;
    readonly qqVersion: string;
    readonly coreDir: string;
    readonly pluginsDir: string;
    readonly pluginManager: PluginManager;

    getGuardLocked: () => number | null;

    setGuardLocked: (families: number, locked: boolean) => Promise<GuardSetResult>;

    bridgeInvoke: (targetPlugin: string, name: string, callArgs: unknown[]) => Promise<unknown>;

    bridgeInvokeWire: (targetPlugin: string, name: string, frame: Uint8Array) => Promise<Uint8Array>;

    bridgeSubscribe: (targetPlugin: string, name: string) => number;

    bridgeUnsubscribe: (subId: number) => boolean;

    setBridgeStreamSink: (sink: ((subId: number, batch: unknown[]) => void) | null) => void;

    getActiveJsUnits: () => ActiveJsUnit[];

    setLifecycleHook: (hook: ((event: JsUnitLifecycleEvent) => void) | null) => void;

    setContextDecorator?: (
        decorator: ((
            ctx: Record<string, unknown>,
            ownerKey: string,
            registerCleanup: (fn: () => void) => boolean,
        ) => void) | null,
    ) => void;

    resolveCallerOwner?: () => string;
}

export function loadBinding(): CloverBinding {
    return (process as unknown as { _linkedBinding: (name: string) => CloverBinding })._linkedBinding("clovernt");
}
