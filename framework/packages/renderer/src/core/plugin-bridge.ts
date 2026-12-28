import type {
    CloverNativeSharedMemoryHandle,
    CloverRendererBridgeApi,
    CloverRendererPluginBridge,
} from "../../../sdk/src/shared/public";
import { Channel } from "../../../protocol/src/ipc";
import { decodeWire, encodeWireArgs, type WireSchema } from "../../../sdk/src/shared/wire";
import { invoke, subscribe } from "./ipc-client";

interface TransportAdapter {
    invoke: typeof invoke;
    subscribe: typeof subscribe;
}

export interface NativeBridgeBinding {
    isConnected: () => boolean;
    hasForegroundTaskRunner?: () => boolean;
    call: (plugin: string, method: string, ...args: unknown[]) => Promise<unknown>;
    callSync: (plugin: string, method: string, ...args: unknown[]) => unknown;
    callWire: (plugin: string, method: string, frame: Uint8Array) => Promise<Uint8Array>;
    callWireSync: (plugin: string, method: string, frame: Uint8Array) => Uint8Array;
    subscribe: (plugin: string, name: string, onBatch: (batch: unknown[]) => void) => number;
    unsubscribe: (subId: number) => boolean;
    openSharedMemory: (
        plugin: string,
        name: string,
        byteLength?: number,
        create?: boolean,
    ) => CloverNativeSharedMemoryHandle;
    _drainPending?: () => number;
}

function getActiveNativeBridge(override?: NativeBridgeBinding | null): NativeBridgeBinding | null {
    if (override !== undefined) {
        return override && override.isConnected() ? override : null;
    }
    if (typeof window === "undefined") {
        return null;
    }
    const candidate = (window as unknown as { __cloverntNativeBridge__?: NativeBridgeBinding }).__cloverntNativeBridge__;
    if (candidate && typeof candidate.isConnected === "function" && candidate.isConnected()) {
        return candidate;
    }
    return null;
}

export function createPluginBridgeApi(
    transport: TransportAdapter = { invoke, subscribe },
    nativeOverride?: NativeBridgeBinding | null,
): CloverRendererBridgeApi {
    const activeSubscribers = new Map<number, (batch: unknown[]) => void>();
    let detachSharedEvent: (() => void) | undefined;
    let fallbackPumpTimer: ReturnType<typeof setInterval> | undefined;
    let fallbackPumpRefCount = 0;

    const ensureDemuxInstalled = (): void => {
        if (detachSharedEvent) {
            return;
        }
        detachSharedEvent = transport.subscribe(Channel.BridgeStreamBatch, (subId: number, batch: unknown[]) => {
            const cb = activeSubscribers.get(subId);
            if (cb && Array.isArray(batch) && batch.length > 0) {
                cb(batch);
            }
        });
    };

    const maybeDetachDemux = (): void => {
        if (activeSubscribers.size === 0 && detachSharedEvent) {
            const detach = detachSharedEvent;
            detachSharedEvent = undefined;
            detach();
        }
    };

    const needsFallbackPump = (native: NativeBridgeBinding): boolean =>
        !(typeof native.hasForegroundTaskRunner === "function" && native.hasForegroundTaskRunner())
        && typeof native._drainPending === "function";

    const acquireFallbackPump = (native: NativeBridgeBinding): (() => void) => {
        fallbackPumpRefCount++;
        if (!fallbackPumpTimer) {
            fallbackPumpTimer = setInterval(() => {
                native._drainPending?.();
            }, 4);
        }
        let released = false;
        return () => {
            if (released) {
                return;
            }
            released = true;
            fallbackPumpRefCount = Math.max(0, fallbackPumpRefCount - 1);
            if (fallbackPumpRefCount === 0 && fallbackPumpTimer) {
                clearInterval(fallbackPumpTimer);
                fallbackPumpTimer = undefined;
            }
        };
    };

    const pluginCache = new Map<string, CloverRendererPluginBridge>();

    return Object.freeze({
        plugin(pluginName: string): CloverRendererPluginBridge {
            if (typeof pluginName !== "string" || pluginName.length === 0) {
                throw new TypeError("pluginName must be a non-empty string");
            }
            const existing = pluginCache.get(pluginName);
            if (existing) {
                return existing;
            }

            const scoped: CloverRendererPluginBridge = Object.freeze({
                pluginName,

                get transport(): "native" | "ipc" {
                    return getActiveNativeBridge(nativeOverride) ? "native" : "ipc";
                },

                call<R = unknown>(name: string, ...args: unknown[]): Promise<R> {
                    const native = getActiveNativeBridge(nativeOverride);
                    if (native) {
                        const p = native.call(pluginName, name, ...args) as Promise<R>;
                        return needsFallbackPump(native) ? p.finally(acquireFallbackPump(native)) : p;
                    }
                    return transport.invoke(Channel.BridgeInvoke, pluginName, name, args) as Promise<R>;
                },

                callSync<R = unknown>(name: string, ...args: unknown[]): R {
                    const native = getActiveNativeBridge(nativeOverride);
                    if (!native) {
                        throw new Error("callSync requires CloverRenderer native bridge transport");
                    }
                    return native.callSync(pluginName, name, ...args) as R;
                },

                callWire(name: string, frame: Uint8Array): Promise<Uint8Array> {
                    const native = getActiveNativeBridge(nativeOverride);
                    if (native) {
                        const p = native.callWire(pluginName, name, frame);
                        return needsFallbackPump(native) ? p.finally(acquireFallbackPump(native)) : p;
                    }
                    return transport.invoke(Channel.BridgeInvokeWire, pluginName, name, frame);
                },

                callWireSync(name: string, frame: Uint8Array): Uint8Array {
                    const native = getActiveNativeBridge(nativeOverride);
                    if (!native) {
                        throw new Error("callWireSync requires CloverRenderer native bridge transport");
                    }
                    return native.callWireSync(pluginName, name, frame);
                },

                async callTyped<A extends unknown[], R>(
                    name: string,
                    argSchemas: { readonly [K in keyof A]: WireSchema<A[K]> },
                    returnSchema: WireSchema<R>,
                    ...args: A
                ): Promise<R> {
                    const reqFrame = encodeWireArgs(argSchemas, ...args);
                    const native = getActiveNativeBridge(nativeOverride);
                    let respFrame: Uint8Array;
                    if (native) {
                        if (needsFallbackPump(native)) {
                            const releasePump = acquireFallbackPump(native);
                            try {
                                respFrame = await native.callWire(pluginName, name, reqFrame);
                            }
                            finally {
                                releasePump();
                            }
                        }
                        else {
                            respFrame = await native.callWire(pluginName, name, reqFrame);
                        }
                    }
                    else {
                        respFrame = await transport.invoke(Channel.BridgeInvokeWire, pluginName, name, reqFrame);
                    }
                    return decodeWire(returnSchema, respFrame);
                },

                async subscribe<T = unknown>(name: string, onBatch: (batch: T[]) => void): Promise<() => void> {
                    if (typeof onBatch !== "function") {
                        throw new TypeError("onBatch listener must be a function");
                    }
                    const native = getActiveNativeBridge(nativeOverride);
                    if (native) {
                        const releasePump = needsFallbackPump(native) ? acquireFallbackPump(native) : null;
                        let subId: number;
                        try {
                            subId = native.subscribe(pluginName, name, onBatch as (batch: unknown[]) => void);
                        }
                        catch (err) {
                            releasePump?.();
                            throw err;
                        }
                        let disposed = false;
                        return () => {
                            if (disposed) {
                                return;
                            }
                            disposed = true;
                            releasePump?.();
                            try {
                                native.unsubscribe(subId);
                            }
                            catch {}
                        };
                    }

                    ensureDemuxInstalled();
                    let subId: number;
                    try {
                        subId = await transport.invoke(Channel.BridgeSubscribe, pluginName, name);
                    }
                    catch (err) {
                        maybeDetachDemux();
                        throw err;
                    }
                    activeSubscribers.set(subId, onBatch as (batch: unknown[]) => void);
                    let disposed = false;
                    return () => {
                        if (disposed) {
                            return;
                        }
                        disposed = true;
                        activeSubscribers.delete(subId);
                        maybeDetachDemux();
                        void transport.invoke(Channel.BridgeUnsubscribe, subId).catch(() => {
                        });
                    };
                },

                sharedMemory(name: string, byteLength = 0, create = false): CloverNativeSharedMemoryHandle {
                    const native = getActiveNativeBridge(nativeOverride);
                    if (!native) {
                        throw new Error("sharedMemory requires CloverRenderer native bridge transport");
                    }
                    return native.openSharedMemory(pluginName, name, byteLength, create);
                },
            });

            pluginCache.set(pluginName, scoped);
            return scoped;
        },
    });
}
