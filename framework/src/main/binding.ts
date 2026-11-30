import type { PluginManager } from "../clovernt.gen";
import type { GuardSetResult } from "../shared/guard";
import process from "node:process";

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
}

export function loadBinding(): CloverBinding {
    return (process as unknown as { _linkedBinding: (name: string) => CloverBinding })._linkedBinding("clovernt");
}
