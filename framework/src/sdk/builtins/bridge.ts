import type {
    Bridge,
    BridgeExposeOptions,
    BridgeHandleOptions,
    BridgePeer,
    BridgeSharedMemoryOptions,
    BridgeStreamOptions,
} from "../../clovernt.gen";
import { clovernt } from "../runtime";

export type {
    Bridge,
    BridgeExposeOptions,
    BridgeHandleOptions,
    BridgePeer,
    BridgeSharedMemoryOptions,
    BridgeStreamOptions,
};

export const bridge: Bridge = new Proxy({} as Bridge, {
    get(_target, property) {
        const target = clovernt.bridge as unknown as Record<string | symbol, unknown>;
        const value = target[property];
        return typeof value === "function"
            ? (value as (...args: unknown[]) => unknown).bind(target)
            : value;
    },
});

export function expose(name: string, value: unknown, options?: BridgeExposeOptions): void {
    clovernt.bridge.expose(name, value, options);
}

export function unexpose(name: string): boolean {
    return clovernt.bridge.unexpose(name);
}

export function has(name: string): boolean {
    return clovernt.bridge.has(name);
}

export function get(name: string): unknown {
    return clovernt.bridge.get(name);
}

export function handle(name: string, callback: (...args: any[]) => unknown, options?: BridgeHandleOptions): number {
    return clovernt.bridge.handle(name, callback, options);
}

export function unhandle(idOrName: number | string): boolean {
    return clovernt.bridge.unhandle(idOrName);
}

export function call(name: string, ...args: unknown[]): Promise<any> {
    return clovernt.bridge.call(name, ...args);
}

export function callSync(name: string, ...args: unknown[]): unknown {
    return clovernt.bridge.callSync(name, ...args);
}

export function callWire(name: string, frame: ArrayBuffer | SharedArrayBuffer | ArrayBufferView): Promise<Uint8Array> {
    return clovernt.bridge.callWire(name, frame);
}

export function callWireSync(name: string, frame: ArrayBuffer | SharedArrayBuffer | ArrayBufferView): Uint8Array {
    return clovernt.bridge.callWireSync(name, frame);
}

export function createStream(name: string, options?: BridgeStreamOptions): void {
    clovernt.bridge.createStream(name, options);
}

export function pushStream(name: string, item: unknown): void {
    clovernt.bridge.pushStream(name, item);
}

export function closeStream(name: string): boolean {
    return clovernt.bridge.closeStream(name);
}

export function subscribe(name: string, onBatch: (batch: any[]) => void): number {
    return clovernt.bridge.subscribe(name, onBatch);
}

export function unsubscribe(id: number): boolean {
    return clovernt.bridge.unsubscribe(id);
}

export function sharedMemory(name: string, byteLength: number, options?: BridgeSharedMemoryOptions): SharedArrayBuffer {
    return clovernt.bridge.sharedMemory(name, byteLength, options);
}

export function peer(pluginName: string): BridgePeer | null {
    return clovernt.bridge.peer(pluginName);
}

export default bridge;
