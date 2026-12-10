import type { PreloadCloverApi } from "./runtime";

export type { PreloadCloverApi };

/** Cleanup returned by a preload entry; the host calls it when the plugin unloads. */
export type PreloadCleanup = () => unknown;

/** A preload entry may return a cleanup, a promise resolving to one, or nothing. */
export type PreloadSetupResult = void | PreloadCleanup | Promise<void | PreloadCleanup>;

export type PreloadSetup = (ctx: PreloadCloverApi) => PreloadSetupResult;

export interface PreloadHooks {
    onLoad: (ctx: PreloadCloverApi) => PreloadSetupResult;

    onUnload?: () => unknown;
}

export type PreloadDefinition = PreloadSetup | PreloadHooks;

/**
 * Narrows the type of a preload entry. The host dispatches a default-exported function with the preload context, or
 * an object's `onLoad`; returning a cleanup (or a promise of one) registers it for unload.
 */
export function definePreload(setup: PreloadSetup): PreloadSetup;
export function definePreload<T extends PreloadHooks>(hooks: T): T;
export function definePreload(entry: PreloadDefinition): PreloadDefinition {
    return entry;
}
