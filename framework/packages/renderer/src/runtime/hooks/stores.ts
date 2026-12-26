import type {
    Cleanup,
    CloverStoresApi,
    CloverVueApi,
    CloverWebpackApi,
    StoreMatcher,
    WaitOptions,
} from "../../../../sdk/src/shared/hooks";

interface DiBinding {
    cache?: unknown;
    activated?: boolean;
    implementationType?: { name?: string };
}

interface DiContainer {
    get?: (id: unknown) => unknown;
    isBound?: (id: unknown) => boolean;
    bind?: (...args: unknown[]) => unknown;
    _bindingDictionary?: {
        _map?: Map<unknown, DiBinding[]>;
    };
}

interface ReadySubscriber {
    query: string | StoreMatcher<any>;
    cb: (store: any) => Cleanup | void;
    notified: WeakSet<object>;
    cleanups: Cleanup[];
}

interface StoreWaiter {
    query: string | StoreMatcher<any>;
    resolve: (store: any) => void;
    cleanup: Cleanup;
}

const GLOBAL_CONTAINER_META_KEY = "qq-di_global_service_container";
const VUE_CONTAINER_INJECT_KEY = "qq_container__vue";
const VUE_CLASS_NAME_KEY = "qq_container__vue_class_name";

function isObject(val: unknown): val is Record<string, unknown> {
    return typeof val === "object" && val !== null;
}

function getStoreCandidateName(candidate: Record<string, unknown>, idHint?: unknown): string {
    if (typeof candidate[VUE_CLASS_NAME_KEY] === "string" && candidate[VUE_CLASS_NAME_KEY]) {
        return candidate[VUE_CLASS_NAME_KEY];
    }
    if (typeof idHint === "string" && idHint) {
        return idHint;
    }
    if (typeof idHint === "symbol" && idHint.description) {
        return idHint.description;
    }
    if (typeof idHint === "function" && idHint.name) {
        return idHint.name;
    }
    const ctorName = candidate.constructor?.name;
    if (typeof ctorName === "string" && ctorName && ctorName !== "Object") {
        return ctorName;
    }
    return "";
}

function matchesStoreQuery<T = unknown>(
    candidate: unknown,
    query: string | StoreMatcher<T>,
    idHint?: unknown,
): candidate is T {
    if (!isObject(candidate)) {
        return false;
    }
    if (typeof query === "string") {
        const name = getStoreCandidateName(candidate, idHint);
        return name === query || name.toLowerCase() === query.toLowerCase();
    }
    if (query.name) {
        const name = getStoreCandidateName(candidate, idHint);
        if (name !== query.name && name.toLowerCase() !== query.name.toLowerCase()) {
            return false;
        }
    }
    if (query.props) {
        for (const prop of query.props) {
            if (!(prop in candidate)) {
                return false;
            }
        }
    }
    if (query.where) {
        try {
            if (!query.where(candidate)) {
                return false;
            }
        }
        catch {
            return false;
        }
    }
    return Boolean(query.name || query.props || query.where);
}

export function createStoresHook(webpack: CloverWebpackApi, vue: CloverVueApi): CloverStoresApi {
    const containers = new Set<DiContainer>();
    const discoveredStoreHints = new WeakMap<object, unknown>();
    const discoveredStoreRefs = new Set<WeakRef<object>>();
    const storeFinalizer = typeof FinalizationRegistry === "function"
        ? new FinalizationRegistry<WeakRef<object>>(ref => {
                discoveredStoreRefs.delete(ref);
            })
        : null;
    const readySubscribers = new Set<ReadySubscriber>();
    const waiters = new Set<StoreWaiter>();
    let containerGetterFn: (() => DiContainer | undefined) | null = null;

    function rememberDiscoveredStore(store: object, idHint?: unknown): void {
        if (!discoveredStoreHints.has(store)) {
            discoveredStoreHints.set(store, idHint);
            const ref = new WeakRef(store);
            discoveredStoreRefs.add(ref);
            storeFinalizer?.register(store, ref);
        }
        else if (idHint !== undefined && discoveredStoreHints.get(store) === undefined) {
            discoveredStoreHints.set(store, idHint);
        }
    }

    function notifyCandidate(store: object, idHint?: unknown): void {
        rememberDiscoveredStore(store, idHint);
        for (const waiter of [...waiters]) {
            if (matchesStoreQuery(store, waiter.query, idHint)) {
                waiter.cleanup();
                waiter.resolve(store);
            }
        }
        for (const sub of [...readySubscribers]) {
            if (!sub.notified.has(store) && matchesStoreQuery(store, sub.query, idHint)) {
                sub.notified.add(store);
                try {
                    const cleanup = sub.cb(store);
                    if (typeof cleanup === "function") {
                        sub.cleanups.push(cleanup);
                    }
                }
                catch {
                    // isolate subscriber error
                }
            }
        }
    }

    function registerContainer(container: unknown): void {
        if (!isObject(container)) {
            return;
        }
        const c = container as unknown as DiContainer;
        if (typeof c.get !== "function" || containers.has(c)) {
            return;
        }
        containers.add(c);

        if (typeof c.get === "function" && !(c.get as { __cloverntTapped?: boolean }).__cloverntTapped) {
            const origGet = c.get;
            const wrappedGet = function(this: DiContainer, serviceId: unknown): unknown {
                const instance = origGet.call(this, serviceId);
                if (isObject(instance)) {
                    notifyCandidate(instance, serviceId);
                }
                return instance;
            };
            (wrappedGet as { __cloverntTapped?: boolean }).__cloverntTapped = true;
            c.get = wrappedGet;
        }

        const bindingMap = c._bindingDictionary?._map;
        if (bindingMap instanceof Map) {
            for (const [serviceId, bindings] of bindingMap.entries()) {
                if (!Array.isArray(bindings)) {
                    continue;
                }
                for (const b of bindings) {
                    if (isObject(b?.cache)) {
                        notifyCandidate(b.cache, serviceId);
                    }
                }
            }
        }
    }

    function pollKnownContainers(): void {
        const reflectWithMeta = Reflect as unknown as {
            getMetadata?: (key: string, target: object) => unknown;
        };
        if (typeof reflectWithMeta.getMetadata === "function") {
            try {
                const metaContainer = reflectWithMeta.getMetadata(GLOBAL_CONTAINER_META_KEY, Reflect);
                if (metaContainer) {
                    registerContainer(metaContainer);
                }
            }
            catch {
                // ignore
            }
        }
        if (containerGetterFn) {
            try {
                const c = containerGetterFn();
                if (c) {
                    registerContainer(c);
                }
            }
            catch {
                // ignore
            }
        }
    }

    function findInContainers<T = unknown>(query: string | StoreMatcher<T>): T | undefined {
        pollKnownContainers();
        for (const c of containers) {
            const bindingMap = c._bindingDictionary?._map;
            if (!(bindingMap instanceof Map)) {
                continue;
            }
            for (const [serviceId, bindings] of bindingMap.entries()) {
                if (!Array.isArray(bindings)) {
                    continue;
                }
                for (const b of bindings) {
                    if (isObject(b?.cache) && matchesStoreQuery(b.cache, query, serviceId)) {
                        return b.cache;
                    }
                }
                const targetName = typeof query === "string"
                    ? query
                    : query.name;
                if (targetName) {
                    let idDesc: string | undefined;
                    if (typeof serviceId === "symbol") {
                        idDesc = serviceId.description;
                    }
                    else if (typeof serviceId === "function") {
                        idDesc = serviceId.name;
                    }
                    else if (typeof serviceId === "string") {
                        idDesc = serviceId;
                    }
                    else {
                        idDesc = bindings[0]?.implementationType?.name;
                    }
                    if (
                        idDesc
                        && (idDesc === targetName || idDesc.toLowerCase() === targetName.toLowerCase())
                        && typeof c.get === "function"
                    ) {
                        try {
                            const resolved = c.get(serviceId);
                            if (isObject(resolved) && matchesStoreQuery(resolved, query, serviceId)) {
                                return resolved;
                            }
                        }
                        catch {
                            // ignore unresolvable binding
                        }
                    }
                }
            }
        }
        return undefined;
    }

    let activated = false;

    function ensureActivated(): void {
        if (activated) {
            return;
        }
        activated = true;

        webpack.onLoad(
            {
                where: exportsObj => {
                    if ("getGlobalServiceContainerContext" in exportsObj) {
                        return true;
                    }
                    for (const key of Object.keys(exportsObj)) {
                        let val: unknown;
                        try {
                            val = exportsObj[key];
                        }
                        catch {
                            continue;
                        }
                        if (isObject(val) && typeof (val as DiContainer).get === "function" && typeof (val as DiContainer).isBound === "function") {
                            return true;
                        }
                        if (isObject(val) && val.constructor && val.constructor.name.endsWith("Store")) {
                            return true;
                        }
                    }
                    return false;
                },
            },
            mod => {
                const fn = mod.exports.getGlobalServiceContainerContext;
                if (typeof fn === "function") {
                    containerGetterFn = fn as () => DiContainer | undefined;
                    pollKnownContainers();
                }
                for (const key of Object.keys(mod.exports)) {
                    let val: unknown;
                    try {
                        val = mod.exports[key];
                    }
                    catch {
                        continue;
                    }
                    if (!isObject(val)) {
                        continue;
                    }
                    if (typeof (val as DiContainer).get === "function" && typeof (val as DiContainer).isBound === "function") {
                        registerContainer(val);
                    }
                    else {
                        notifyCandidate(val, key);
                    }
                }
            },
        );

        vue.onApp(app => {
            const rawApp = app.raw as {
                _context?: {
                    provides?: Record<string | symbol, unknown>;
                };
                config?: {
                    globalProperties?: {
                        $store?: {
                            state?: Record<string, unknown>;
                        };
                    };
                };
            };
            const providedContainer = rawApp?._context?.provides?.[VUE_CONTAINER_INJECT_KEY];
            if (providedContainer) {
                registerContainer(providedContainer);
            }
            const vuexState = rawApp?.config?.globalProperties?.$store?.state;
            if (isObject(vuexState)) {
                for (const [key, subState] of Object.entries(vuexState)) {
                    if (isObject(subState)) {
                        notifyCandidate(subState, key);
                    }
                }
            }
        });
    }

    const api: CloverStoresApi = {
        get<T = unknown>(query: string | StoreMatcher<T>): T | undefined {
            ensureActivated();
            for (const ref of [...discoveredStoreRefs]) {
                const store = ref.deref();
                if (!store) {
                    discoveredStoreRefs.delete(ref);
                    continue;
                }
                const idHint = discoveredStoreHints.get(store);
                if (matchesStoreQuery(store, query, idHint)) {
                    return store;
                }
            }
            const fromContainer = findInContainers(query);
            if (fromContainer !== undefined) {
                return fromContainer;
            }
            const foundViaWebpack = webpack.find<T>((val, key) => isObject(val) && matchesStoreQuery(val, query, key));
            if (foundViaWebpack !== undefined && isObject(foundViaWebpack)) {
                notifyCandidate(foundViaWebpack);
                return foundViaWebpack;
            }
            return undefined;
        },

        waitFor<T = unknown>(query: string | StoreMatcher<T>, options?: WaitOptions): Promise<T> {
            const existing = api.get(query);
            if (existing !== undefined) {
                return Promise.resolve(existing);
            }
            if (options?.signal?.aborted) {
                return Promise.reject(options.signal.reason ?? new Error("stores.waitFor aborted"));
            }

            return new Promise<T>((resolve, reject) => {
                let timer: ReturnType<typeof setTimeout> | undefined;
                let waiter: StoreWaiter;

                const onAbort = (): void => {
                    waiter.cleanup();
                    reject(options?.signal?.reason ?? new Error("stores.waitFor aborted"));
                };

                const cleanup: Cleanup = () => {
                    waiters.delete(waiter);
                    if (timer !== undefined) {
                        clearTimeout(timer);
                    }
                    options?.signal?.removeEventListener("abort", onAbort);
                };

                waiter = { query, resolve, cleanup };
                waiters.add(waiter);

                if (options?.signal) {
                    options.signal.addEventListener("abort", onAbort, { once: true });
                }
                if (options?.timeoutMs !== undefined && options.timeoutMs > 0) {
                    timer = setTimeout(() => {
                        cleanup();
                        reject(new Error(`stores.waitFor timed out after ${options.timeoutMs}ms`));
                    }, options.timeoutMs);
                }
            });
        },

        onReady<T = unknown>(query: string | StoreMatcher<T>, cb: (store: T) => Cleanup | void): Cleanup {
            if (typeof cb !== "function") {
                throw new TypeError("stores.onReady: callback must be a function");
            }
            ensureActivated();
            const sub: ReadySubscriber = {
                query,
                cb,
                notified: new WeakSet(),
                cleanups: [],
            };
            readySubscribers.add(sub);

            const immediate = api.get(query);
            if (isObject(immediate) && !sub.notified.has(immediate)) {
                sub.notified.add(immediate);
                try {
                    const cleanup = cb(immediate);
                    if (typeof cleanup === "function") {
                        sub.cleanups.push(cleanup);
                    }
                }
                catch {
                    // isolate subscriber error
                }
            }

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                readySubscribers.delete(sub);
                for (const off of sub.cleanups.toReversed()) {
                    try {
                        off();
                    }
                    catch {
                        // ignore cleanup error
                    }
                }
                sub.cleanups.length = 0;
            };
        },
    };

    return api;
}
