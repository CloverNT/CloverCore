import type { CloverRendererBridgeApi, CloverRendererPluginBridge } from "../../../sdk/src/shared/public";
import { Channel } from "../../../protocol/src/ipc";
import { decodeWire, encodeWireArgs, type WireSchema } from "../../../sdk/src/shared/wire";
import { invoke, subscribe } from "./ipc-client";

interface TransportAdapter {
    invoke: typeof invoke;
    subscribe: typeof subscribe;
}

export function createPluginBridgeApi(transport: TransportAdapter = { invoke, subscribe }): CloverRendererBridgeApi {
    const activeSubscribers = new Map<number, (batch: unknown[]) => void>();
    let detachSharedEvent: (() => void) | undefined;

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

                call<R = unknown>(name: string, ...args: unknown[]): Promise<R> {
                    return transport.invoke(Channel.BridgeInvoke, pluginName, name, args) as Promise<R>;
                },

                callWire(name: string, frame: Uint8Array): Promise<Uint8Array> {
                    return transport.invoke(Channel.BridgeInvokeWire, pluginName, name, frame);
                },

                async callTyped<A extends unknown[], R>(
                    name: string,
                    argSchemas: { readonly [K in keyof A]: WireSchema<A[K]> },
                    returnSchema: WireSchema<R>,
                    ...args: A
                ): Promise<R> {
                    const reqFrame = encodeWireArgs(argSchemas, ...args);
                    const respFrame = await transport.invoke(Channel.BridgeInvokeWire, pluginName, name, reqFrame);
                    return decodeWire(returnSchema, respFrame);
                },

                async subscribe<T = unknown>(name: string, onBatch: (batch: T[]) => void): Promise<() => void> {
                    if (typeof onBatch !== "function") {
                        throw new TypeError("onBatch listener must be a function");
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
            });

            pluginCache.set(pluginName, scoped);
            return scoped;
        },
    });
}
