import type {
    CloverPreloadContext,
    PreloadCleanup,
    PreloadPluginDefinition,
    PreloadPluginHooks,
    PreloadPluginSetup,
    PreloadSetupResult,
} from "../plugin";
import type { PreloadCloverApi } from "../runtime";
import type { CloverLogger } from "../shared/log";
import type { CloverRendererBridgeApi, CloverRendererPluginBridge } from "../shared/public";
import { lazySubProxy } from "../loader";
import { definePreloadPlugin } from "../plugin";
import { cloverntPreload } from "../runtime";

export type {
    CloverLogger,
    CloverPreloadContext,
    CloverRendererBridgeApi,
    CloverRendererPluginBridge,
    PreloadCleanup,
    PreloadCloverApi,
    PreloadPluginDefinition,
    PreloadPluginHooks,
    PreloadPluginSetup,
    PreloadSetupResult,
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
