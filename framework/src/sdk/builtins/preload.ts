import type { CloverLogger } from "../../sdk/shared/log";
import type { CloverRendererBridgeApi, CloverRendererPluginBridge } from "../../sdk/shared/public";
import type {
    CloverPreloadContext,
    PreloadPluginDefinition,
    PreloadPluginHooks,
    PreloadPluginSetup,
} from "../plugin";
import type { PreloadCloverApi } from "../runtime";
import { lazySubProxy } from "../loader";
import { definePreloadPlugin } from "../plugin";
import { cloverntPreload } from "../runtime";

export type {
    CloverLogger,
    CloverPreloadContext,
    CloverRendererBridgeApi,
    CloverRendererPluginBridge,
    PreloadCloverApi,
    PreloadPluginDefinition,
    PreloadPluginHooks,
    PreloadPluginSetup,
};

export const bridge: CloverRendererBridgeApi = lazySubProxy(() => cloverntPreload.bridge);

export function log(scope: string): CloverLogger {
    return cloverntPreload.log(scope);
}

export function invoke(channel: string, ...args: unknown[]): Promise<unknown> {
    return cloverntPreload.invoke(channel, ...args);
}

export function send(channel: string, ...args: unknown[]): void {
    cloverntPreload.send(channel, ...args);
}

export function on(channel: string, listener: (...args: unknown[]) => void): () => void {
    return cloverntPreload.on(channel, listener);
}

export { cloverntPreload, definePreloadPlugin };
export default cloverntPreload;
