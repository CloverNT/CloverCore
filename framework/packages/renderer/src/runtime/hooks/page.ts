import type { Cleanup, CloverPageApi, CloverPageInfo, RouteMatcher } from "../../../../sdk/src/shared/hooks";
import { Channel } from "../../../../protocol/src/ipc";
import { inferWindowKind, normalizeRoute } from "../../../../protocol/src/window-kind";

interface QqMetaGlobal {
    meta?: {
        windowName?: string;
    };
    waitForWindowTypeEnsure?: () => Promise<{ windowName?: string } | undefined>;
}

interface RouteListenerEntry {
    listener: (info: CloverPageInfo, prev: CloverPageInfo | null) => Cleanup | void;
    activeCleanup: Cleanup | null;
}

export interface PageHookController {
    readonly api: CloverPageApi;
    subscribeInternal: (cb: (info: CloverPageInfo) => void) => Cleanup;
}

export function matchesRoute(matcher: RouteMatcher, route: string): boolean {
    if (typeof matcher === "string") {
        return route === matcher || route.startsWith(matcher.endsWith("/")
            ? matcher
            : `${matcher}/`);
    }
    matcher.lastIndex = 0;
    return matcher.test(route);
}

export function createPageHook(reportInvoke?: (channel: string, ...args: unknown[]) => Promise<unknown>): PageHookController {
    let resolvedWindowName = "";
    let lastInfo: CloverPageInfo | null = null;
    let readyPromise: Promise<CloverPageInfo> | null = null;
    let resolveReady: ((info: CloverPageInfo) => void) | null = null;
    let isReadySettled = false;

    const routeEntries = new Set<RouteListenerEntry>();
    const internalSubscribers = new Set<(info: CloverPageInfo) => void>();

    function readWindowName(): string {
        if (resolvedWindowName) {
            return resolvedWindowName;
        }
        if (typeof globalThis !== "undefined") {
            const metaName = (globalThis as unknown as QqMetaGlobal).meta?.windowName;
            if (typeof metaName === "string" && metaName) {
                resolvedWindowName = metaName;
                return resolvedWindowName;
            }
        }
        if (typeof document !== "undefined" && document.body) {
            const attrName = document.body.getAttribute?.("window-name");
            if (attrName) {
                resolvedWindowName = attrName;
                return resolvedWindowName;
            }
        }
        return "";
    }

    function computeInfo(): CloverPageInfo {
        const url = typeof location !== "undefined" && typeof location.href === "string"
            ? location.href
            : "";
        const rawHash = typeof location !== "undefined" && typeof location.hash === "string"
            ? location.hash
            : "";
        const route = normalizeRoute(rawHash || url);
        const name = readWindowName();
        const kind = inferWindowKind(name, route, url);
        return { kind, name, route, url };
    }

    function isNonBlankReady(info: CloverPageInfo): boolean {
        if (info.route === "/blank") {
            return false;
        }
        return Boolean(info.route || info.name || info.kind !== "other");
    }

    function reportToMain(info: CloverPageInfo): void {
        if (!reportInvoke || typeof location === "undefined") {
            return;
        }
        void reportInvoke(Channel.ReportPageInfo, info).catch(() => {});
    }

    function emitIfChanged(forceReport = false): void {
        const next = computeInfo();
        const prev = lastInfo;
        const changed = !prev
            || prev.route !== next.route
            || prev.kind !== next.kind
            || prev.name !== next.name
            || prev.url !== next.url;

        if (!changed) {
            if (forceReport) {
                reportToMain(next);
            }
            return;
        }

        lastInfo = next;
        reportToMain(next);

        if (!isReadySettled && isNonBlankReady(next) && resolveReady) {
            isReadySettled = true;
            const done = resolveReady;
            resolveReady = null;
            done(next);
        }

        for (const sub of internalSubscribers) {
            try {
                sub(next);
            }
            catch {
                // ignore internal subscriber error
            }
        }

        if (!prev || prev.route !== next.route || prev.kind !== next.kind) {
            for (const entry of [...routeEntries]) {
                if (entry.activeCleanup) {
                    const prevCleanup = entry.activeCleanup;
                    entry.activeCleanup = null;
                    try {
                        prevCleanup();
                    }
                    catch {
                        // ignore route exit cleanup error
                    }
                }
                try {
                    const nextCleanup = entry.listener(next, prev);
                    if (typeof nextCleanup === "function") {
                        entry.activeCleanup = nextCleanup;
                    }
                }
                catch {
                    // ignore route listener error
                }
            }
        }
    }

    function installListeners(): void {
        if (typeof globalThis === "undefined") {
            return;
        }
        const g = globalThis as unknown as {
            addEventListener?: (type: string, listener: () => void) => void;
            history?: History;
        } & QqMetaGlobal;

        if (typeof g.addEventListener === "function" && typeof location !== "undefined") {
            g.addEventListener("hashchange", () => emitIfChanged());
            g.addEventListener("popstate", () => emitIfChanged());
        }

        if (typeof history !== "undefined" && history && typeof history.pushState === "function") {
            const origPush = history.pushState.bind(history);
            const origReplace = typeof history.replaceState === "function"
                ? history.replaceState.bind(history)
                : null;
            history.pushState = (...args) => {
                origPush(...args);
                emitIfChanged();
            };
            if (origReplace) {
                history.replaceState = (...args) => {
                    origReplace(...args);
                    emitIfChanged();
                };
            }
        }

        const waitFn = g.waitForWindowTypeEnsure;
        if (typeof waitFn === "function") {
            void Promise.resolve(waitFn()).then(wt => {
                if (wt && typeof wt.windowName === "string" && wt.windowName) {
                    resolvedWindowName = wt.windowName;
                    emitIfChanged(true);
                }
            }).catch(() => {});
        }

        if (typeof location !== "undefined") {
            emitIfChanged(true);
        }
    }

    installListeners();

    const api: CloverPageApi = {
        info(): CloverPageInfo {
            const current = computeInfo();
            if (!lastInfo) {
                lastInfo = current;
            }
            return current;
        },

        whenReady(): Promise<CloverPageInfo> {
            const current = computeInfo();
            if (isNonBlankReady(current)) {
                isReadySettled = true;
                return Promise.resolve(current);
            }
            if (!readyPromise) {
                readyPromise = new Promise<CloverPageInfo>(resolve => {
                    resolveReady = resolve;
                });
                const g = globalThis as unknown as QqMetaGlobal;
                if (typeof g.waitForWindowTypeEnsure === "function") {
                    void Promise.resolve(g.waitForWindowTypeEnsure()).then(wt => {
                        if (wt && typeof wt.windowName === "string" && wt.windowName) {
                            resolvedWindowName = wt.windowName;
                            emitIfChanged();
                        }
                        const afterEnsure = computeInfo();
                        if (!isReadySettled && afterEnsure.route !== "/blank" && resolveReady) {
                            isReadySettled = true;
                            const done = resolveReady;
                            resolveReady = null;
                            done(afterEnsure);
                        }
                    }).catch(() => {});
                }
            }
            return readyPromise;
        },

        onRouteChange(listener, options): Cleanup {
            if (typeof listener !== "function") {
                throw new TypeError("page.onRouteChange: listener must be a function");
            }
            const entry: RouteListenerEntry = {
                listener,
                activeCleanup: null,
            };
            routeEntries.add(entry);

            if (options?.immediate ?? true) {
                const current = computeInfo();
                if (!lastInfo) {
                    lastInfo = current;
                }
                try {
                    const cleanup = listener(current, null);
                    if (typeof cleanup === "function") {
                        entry.activeCleanup = cleanup;
                    }
                }
                catch {
                    // ignore immediate listener error
                }
            }

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                routeEntries.delete(entry);
                if (entry.activeCleanup) {
                    const exitCleanup = entry.activeCleanup;
                    entry.activeCleanup = null;
                    try {
                        exitCleanup();
                    }
                    catch {
                        // ignore cleanup error
                    }
                }
            };
        },
    };

    return {
        api,
        subscribeInternal(cb) {
            internalSubscribers.add(cb);
            return () => void internalSubscribers.delete(cb);
        },
    };
}
