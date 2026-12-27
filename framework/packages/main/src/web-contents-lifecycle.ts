import type { BrowserWindow, WebContents } from "electron";

interface WebContentsEmitterLike {
    once?: (event: string, listener: (...args: any[]) => void) => void;
    on?: (event: string, listener: (...args: any[]) => void) => void;
    removeListener?: (event: string, listener: (...args: any[]) => void) => void;
}

export interface WebContentsLifecycleHandlers {
    onDestroyed?: () => void;
    onMainFrameNavigate?: () => void;
    onRenderProcessGone?: () => void;
    onDidCreateWindow?: (childWindow: BrowserWindow, details: { url?: string; frameName?: string }) => void;
}

interface NavigationEventLike {
    isSameDocument?: boolean;
    isInPlace?: boolean;
    isMainFrame?: boolean;
}

interface LifecycleHub {
    readonly emitter: WebContentsEmitterLike;
    readonly subscribers: Set<WebContentsLifecycleHandlers>;
    destroyedAttached: boolean;
    navAttached: boolean;
    goneAttached: boolean;
    createWinAttached: boolean;
    readonly handleDestroyed: () => void;
    readonly handleDidStartNavigation: (event: unknown, url?: string, isInPlace?: boolean, isMainFrame?: boolean) => void;
    readonly handleRenderProcessGone: () => void;
    readonly handleDidCreateWindow: (childWindow: BrowserWindow, details?: { url?: string; frameName?: string }) => void;
}

const hubs = new WeakMap<WebContents, LifecycleHub>();

function detachHub(contents: WebContents, hub: LifecycleHub): void {
    if (hub.destroyedAttached) {
        hub.destroyedAttached = false;
        hub.emitter.removeListener?.("destroyed", hub.handleDestroyed);
    }
    if (hub.navAttached) {
        hub.navAttached = false;
        hub.emitter.removeListener?.("did-start-navigation", hub.handleDidStartNavigation);
    }
    if (hub.goneAttached) {
        hub.goneAttached = false;
        hub.emitter.removeListener?.("render-process-gone", hub.handleRenderProcessGone);
    }
    if (hub.createWinAttached) {
        hub.createWinAttached = false;
        hub.emitter.removeListener?.("did-create-window", hub.handleDidCreateWindow);
    }
    hubs.delete(contents);
}

function syncHubListeners(contents: WebContents, hub: LifecycleHub): void {
    if (hub.subscribers.size === 0) {
        detachHub(contents, hub);
        return;
    }

    let needNav = false;
    let needGone = false;
    let needCreateWin = false;
    for (const sub of hub.subscribers) {
        if (sub.onMainFrameNavigate) {
            needNav = true;
        }
        if (sub.onRenderProcessGone) {
            needGone = true;
        }
        if (sub.onDidCreateWindow) {
            needCreateWin = true;
        }
    }

    if (!hub.destroyedAttached) {
        hub.destroyedAttached = true;
        hub.emitter.once?.("destroyed", hub.handleDestroyed);
    }
    if (needNav && !hub.navAttached) {
        hub.navAttached = true;
        hub.emitter.on?.("did-start-navigation", hub.handleDidStartNavigation);
    }
    else if (!needNav && hub.navAttached) {
        hub.navAttached = false;
        hub.emitter.removeListener?.("did-start-navigation", hub.handleDidStartNavigation);
    }

    if (needGone && !hub.goneAttached) {
        hub.goneAttached = true;
        hub.emitter.on?.("render-process-gone", hub.handleRenderProcessGone);
    }
    else if (!needGone && hub.goneAttached) {
        hub.goneAttached = false;
        hub.emitter.removeListener?.("render-process-gone", hub.handleRenderProcessGone);
    }

    if (needCreateWin && !hub.createWinAttached) {
        hub.createWinAttached = true;
        hub.emitter.on?.("did-create-window", hub.handleDidCreateWindow);
    }
    else if (!needCreateWin && hub.createWinAttached) {
        hub.createWinAttached = false;
        hub.emitter.removeListener?.("did-create-window", hub.handleDidCreateWindow);
    }
}

function getOrCreateHub(contents: WebContents): LifecycleHub {
    const existing = hubs.get(contents);
    if (existing) {
        return existing;
    }

    const subscribers = new Set<WebContentsLifecycleHandlers>();
    const hub: LifecycleHub = {
        emitter: contents as unknown as WebContentsEmitterLike,
        subscribers,
        destroyedAttached: false,
        navAttached: false,
        goneAttached: false,
        createWinAttached: false,
        handleDestroyed() {
            const snapshot = [...subscribers];
            subscribers.clear();
            detachHub(contents, hub);
            for (const sub of snapshot) {
                sub.onDestroyed?.();
            }
        },
        handleDidStartNavigation(event, _url, isInPlaceArg, isMainFrameArg) {
            const ev = event && typeof event === "object"
                ? (event as NavigationEventLike)
                : undefined;
            const isInPlace = typeof isInPlaceArg === "boolean"
                ? isInPlaceArg
                : Boolean(ev?.isSameDocument ?? ev?.isInPlace);
            const isMainFrame = typeof isMainFrameArg === "boolean"
                ? isMainFrameArg
                : Boolean(ev?.isMainFrame);
            if (!isMainFrame || isInPlace) {
                return;
            }
            for (const sub of [...subscribers]) {
                sub.onMainFrameNavigate?.();
            }
        },
        handleRenderProcessGone() {
            for (const sub of [...subscribers]) {
                sub.onRenderProcessGone?.();
            }
        },
        handleDidCreateWindow(childWindow, details) {
            const normalized = details ?? {};
            for (const sub of [...subscribers]) {
                sub.onDidCreateWindow?.(childWindow, normalized);
            }
        },
    };
    hubs.set(contents, hub);
    return hub;
}

export function observeWebContentsLifecycle(
    contents: WebContents,
    handlers: WebContentsLifecycleHandlers,
): () => void {
    const hub = getOrCreateHub(contents);
    hub.subscribers.add(handlers);
    syncHubListeners(contents, hub);

    let active = true;
    return () => {
        if (!active) {
            return;
        }
        active = false;
        hub.subscribers.delete(handlers);
        syncHubListeners(contents, hub);
    };
}
