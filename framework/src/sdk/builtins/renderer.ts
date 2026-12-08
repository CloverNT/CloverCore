import type { CloverLogger } from "../../sdk/shared/log";
import type { CloverFontsApi, CloverRendererBridgeApi, CloverRuntimeApi } from "../../sdk/shared/public";
import type { CloverUiApi } from "../../sdk/shared/settings";
import type { RendererCloverApi } from "../runtime";
import { cloverntRenderer } from "../runtime";
import { openCloverSettings, registerSettingsPage, unregisterSettingsPage } from "../settings";

export type { CloverFontsApi, CloverLogger, CloverRendererBridgeApi, CloverRuntimeApi, CloverUiApi, RendererCloverApi };

function subProxy<T extends object>(select: () => T | undefined): T {
    return new Proxy({} as T, {
        get(_target, property) {
            const obj = select() as Record<string | symbol, unknown> | undefined;
            if (!obj) {
                return;
            }
            const value = obj[property];
            return typeof value === "function"
                ? (value as (...args: unknown[]) => unknown).bind(obj)
                : value;
        },
    });
}

export const ui: CloverUiApi = subProxy(() => cloverntRenderer.ui);
export const runtime: CloverRuntimeApi = subProxy(() => cloverntRenderer.runtime);
export const fonts: CloverFontsApi = subProxy(() => cloverntRenderer.fonts);
export const bridge: CloverRendererBridgeApi = subProxy(() => cloverntRenderer.bridge);

export function log(scope: string): CloverLogger {
    return cloverntRenderer.log(scope);
}

export function invoke(channel: string, ...args: unknown[]): Promise<unknown> {
    return cloverntRenderer.invoke(channel, ...args);
}

export function send(channel: string, ...args: unknown[]): void {
    cloverntRenderer.send(channel, ...args);
}

export function on(channel: string, listener: (...args: unknown[]) => void): () => void {
    return cloverntRenderer.on(channel, listener);
}

export { cloverntRenderer, openCloverSettings, registerSettingsPage, unregisterSettingsPage };
export default cloverntRenderer;
