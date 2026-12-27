import type {
    Cleanup,
    CloverWebpackApi,
    CloverWebpackModule,
    ProtoAccessorPatch,
    ProtoMethodWrapper,
    ProtoPatch,
    WaitOptions,
    WebpackExportFilter,
    WebpackExportPatchContext,
    WebpackExportPatcher,
    WebpackModuleFilter,
    WebpackTarget,
} from "../../../../sdk/src/shared/hooks";

interface RawWebpackModule {
    id: string | number;
    loaded?: boolean;
    exports: Record<string, unknown>;
}

type WebpackFactory = (
    this: unknown,
    module: RawWebpackModule,
    exports: Record<string, unknown>,
    require: WebpackRequire,
) => void;

interface WebpackRequire {
    (moduleId: string | number): Record<string, unknown>;
    m: Record<string | number, WebpackFactory>;
    c?: Record<string | number, RawWebpackModule>;
    d?: (exports: Record<string, unknown>, definition: Record<string, () => unknown>) => void;
    o?: (obj: object, prop: string) => boolean;
}

type WebpackChunkTuple = [
    chunkIds: Array<string | number | symbol>,
    moreModules: Record<string | number, WebpackFactory>,
    runtime?: (req: WebpackRequire) => unknown,
];

interface OnLoadSubscriber {
    filter: WebpackModuleFilter;
    cb: (mod: CloverWebpackModule) => Cleanup | void;
    seen: Set<string | number>;
    cleanups: Map<string | number, Cleanup>;
}

interface PendingWaiter {
    filter: WebpackExportFilter<unknown>;
    resolve: (val: unknown) => void;
    cleanup: Cleanup;
}

interface ExportPatchRule {
    id: number;
    filter: WebpackModuleFilter;
    patcher: WebpackExportPatcher;
}

interface ExportSlotState {
    moduleId: string | number;
    exportsObj: Record<string, unknown>;
    key: string;
    baseGetter: () => unknown;
    baseSetter?: (val: unknown) => void;
    cacheRaw?: unknown;
    cachePatched?: unknown;
    cacheRuleStamp?: number;
}

interface MethodDispatchState {
    proto: Record<string, unknown>;
    prop: string;
    originalDescriptor: PropertyDescriptor | undefined;
    originalFn: (...args: unknown[]) => unknown;
    wrappers: Array<{ id: number; wrap: ProtoMethodWrapper<any, any[], any> }>;
    dispatcher: (...args: unknown[]) => unknown;
    compiledChain: ((...args: unknown[]) => unknown) | null;
}

interface AccessorDispatchState {
    proto: Record<string, unknown>;
    prop: string;
    originalDescriptor: PropertyDescriptor;
    patches: Array<{ id: number; patch: ProtoAccessorPatch<any, any> }>;
    compiledGet: ((this: unknown) => unknown) | undefined;
    compiledSet: ((this: unknown, val: unknown) => void) | undefined;
}

export interface WebpackHookController {
    readonly api: CloverWebpackApi;
    prewarm: () => void;
}

const DIAGNOSTIC_TIMEOUT_MS = 15_000;
const MAX_FACTORY_SOURCE_CACHE = 512;

function findPropertyDescriptorInChain(
    obj: object,
    prop: string,
): { owner: Record<string, unknown>; descriptor: PropertyDescriptor } | null {
    let cur: object | null = obj;
    while (cur && cur !== Object.prototype) {
        const desc = Object.getOwnPropertyDescriptor(cur, prop);
        if (desc) {
            return { owner: cur as Record<string, unknown>, descriptor: desc };
        }
        cur = Object.getPrototypeOf(cur) as object | null;
    }
    return null;
}

function rebuildCompiledAccessor(targetState: AccessorDispatchState): void {
    let curGet = (targetState.originalDescriptor as { get?: (this: unknown) => unknown }).get;
    let curSet = (targetState.originalDescriptor as { set?: (this: unknown, val: unknown) => void }).set;
    for (const item of targetState.patches) {
        if (item.patch.get && curGet) {
            curGet = item.patch.get(curGet);
        }
        if (item.patch.set) {
            curSet = item.patch.set(curSet);
        }
    }
    targetState.compiledGet = curGet;
    targetState.compiledSet = curSet;
}

function isRecordObject(val: unknown): val is Record<string, unknown> {
    return typeof val === "object" && val !== null || typeof val === "function";
}

function hasAllProps(target: unknown, props: readonly string[]): boolean {
    if (!isRecordObject(target)) {
        return false;
    }
    for (const prop of props) {
        if (!(prop in target)) {
            return false;
        }
    }
    return true;
}

function hasProtoProps(candidate: unknown, protoProps: readonly string[]): candidate is { prototype: Record<string, unknown> } {
    if (typeof candidate !== "function") {
        return false;
    }
    const proto = (candidate as { prototype?: unknown }).prototype;
    return hasAllProps(proto, protoProps);
}

function isExportFilter<T = unknown>(target: WebpackTarget): target is WebpackExportFilter<T> {
    if (typeof target === "function") {
        return true;
    }
    const asMod = target as WebpackModuleFilter;
    if (asMod.code || asMod.pattern || asMod.where) {
        return false;
    }
    return Boolean(asMod.props || asMod.proto);
}

export function createWebpackHook(onDiagnostic?: (message: string) => void): WebpackHookController {
    let webpackReq: WebpackRequire | null = null;
    const rawFactories = new Map<string, WebpackFactory>();
    const wrappedFactories = new WeakSet<WebpackFactory>();
    const factorySourceCache = new Map<string, string>();
    const loadedModules = new Map<string, RawWebpackModule>();

    const onLoadSubscribers = new Set<OnLoadSubscriber>();
    const pendingWaiters = new Set<PendingWaiter>();
    const exportPatchRules: ExportPatchRule[] = [];
    const matchedPatchRuleIds = new Set<number>();
    const exportSlotsByExports = new WeakMap<object, Map<string, ExportSlotState>>();
    const trackedExportSlots = new Set<ExportSlotState>();
    const evaluatingExports = new WeakSet<object>();

    const methodStates = new WeakMap<object, Map<string, MethodDispatchState>>();
    const accessorStates = new WeakMap<object, Map<string, AccessorDispatchState>>();

    let exportPatchEpoch = 1;
    let nextPatchId = 1;

    function getFactorySource(moduleId: string | number): string {
        const key = String(moduleId);
        const cached = factorySourceCache.get(key);
        if (cached !== undefined) {
            factorySourceCache.delete(key);
            factorySourceCache.set(key, cached);
            return cached;
        }
        const raw = rawFactories.get(key) ?? webpackReq?.m?.[moduleId];
        if (typeof raw !== "function") {
            return "";
        }
        const src = Function.prototype.toString.call(raw);
        factorySourceCache.set(key, src);
        while (factorySourceCache.size > MAX_FACTORY_SOURCE_CACHE) {
            const oldestKey = factorySourceCache.keys().next().value;
            if (oldestKey === undefined) {
                break;
            }
            factorySourceCache.delete(oldestKey);
        }
        return src;
    }

    function matchesModuleCode(moduleId: string | number, filter: WebpackModuleFilter): boolean {
        if (!filter.code && !filter.pattern) {
            return true;
        }
        const src = getFactorySource(moduleId);
        if (!src) {
            return false;
        }
        if (filter.code) {
            for (const needle of filter.code) {
                if (!src.includes(needle)) {
                    return false;
                }
            }
        }
        if (filter.pattern) {
            filter.pattern.lastIndex = 0;
            if (!filter.pattern.test(src)) {
                return false;
            }
        }
        return true;
    }

    function safeExportEntries(exportsObj: Record<string, unknown>): Array<[string, unknown]> {
        if (!isRecordObject(exportsObj)) {
            return [];
        }
        const out: Array<[string, unknown]> = [];
        const keys = new Set<string>([
            ...Object.keys(exportsObj),
        ]);
        if ("default" in exportsObj) {
            keys.add("default");
        }
        for (const key of keys) {
            try {
                out.push([key, exportsObj[key]]);
            }
            catch {
                // ignore TDZ getter during circular dependency evaluation
            }
        }
        return out;
    }

    function matchesModuleFilter(
        moduleId: string | number,
        exportsObj: Record<string, unknown>,
        filter: WebpackModuleFilter,
    ): boolean {
        if (!isRecordObject(exportsObj)) {
            return false;
        }
        if (!matchesModuleCode(moduleId, filter)) {
            return false;
        }
        if (filter.props || filter.proto) {
            let entries: Array<[string, unknown]> | null = null;
            const getEntries = (): Array<[string, unknown]> => {
                entries ??= safeExportEntries(exportsObj);
                return entries;
            };
            if (filter.props) {
                const ok = hasAllProps(exportsObj, filter.props)
                    || getEntries().some(([, val]) => hasAllProps(val, filter.props!));
                if (!ok) {
                    return false;
                }
            }
            if (filter.proto) {
                const ok = hasProtoProps(exportsObj, filter.proto)
                    || getEntries().some(([, val]) => hasProtoProps(val, filter.proto!));
                if (!ok) {
                    return false;
                }
            }
        }
        if (filter.where) {
            try {
                if (!filter.where(exportsObj)) {
                    return false;
                }
            }
            catch {
                return false;
            }
        }
        return true;
    }

    function matchExportInModule<T = unknown>(
        exportsObj: Record<string, unknown>,
        filter: WebpackExportFilter<T>,
    ): T | undefined {
        if (!isRecordObject(exportsObj)) {
            return undefined;
        }
        if (typeof filter === "function") {
            const pred = filter;
            try {
                if (pred(exportsObj, "module.exports", exportsObj)) {
                    return exportsObj as unknown as T;
                }
            }
            catch {
                // ignore
            }
            for (const [key, val] of safeExportEntries(exportsObj)) {
                try {
                    if (pred(val, key, exportsObj)) {
                        return val as T;
                    }
                }
                catch {
                    // ignore
                }
            }
            return undefined;
        }

        if ("props" in filter) {
            if (hasAllProps(exportsObj, filter.props)) {
                return exportsObj as unknown as T;
            }
            for (const [, val] of safeExportEntries(exportsObj)) {
                if (hasAllProps(val, filter.props)) {
                    return val as T;
                }
            }
            return undefined;
        }

        if ("proto" in filter) {
            if (hasProtoProps(exportsObj, filter.proto)) {
                return exportsObj as unknown as T;
            }
            for (const [, val] of safeExportEntries(exportsObj)) {
                if (hasProtoProps(val, filter.proto)) {
                    return val as T;
                }
            }
        }

        return undefined;
    }

    function evaluatePatchedExportValue(slot: ExportSlotState, rawVal: unknown): unknown {
        if (exportPatchRules.length === 0 || evaluatingExports.has(slot.exportsObj)) {
            return rawVal;
        }
        if (slot.cacheRuleStamp === exportPatchEpoch && Object.is(slot.cacheRaw, rawVal)) {
            return slot.cachePatched;
        }
        evaluatingExports.add(slot.exportsObj);
        try {
            let current = rawVal;
            const ctx: WebpackExportPatchContext = {
                moduleId: slot.moduleId,
                key: slot.key,
                exports: slot.exportsObj,
            };
            for (const rule of exportPatchRules) {
                if (!matchesModuleFilter(slot.moduleId, slot.exportsObj, rule.filter)) {
                    continue;
                }
                matchedPatchRuleIds.add(rule.id);
                try {
                    const next = rule.patcher(current, ctx);
                    if (next !== undefined) {
                        current = next;
                    }
                }
                catch {
                    // isolate broken export patcher
                }
            }
            slot.cacheRaw = rawVal;
            slot.cachePatched = current;
            slot.cacheRuleStamp = exportPatchEpoch;
            return current;
        }
        finally {
            evaluatingExports.delete(slot.exportsObj);
        }
    }

    function installConfigurableExportSlot(
        moduleId: string | number,
        exportsObj: Record<string, unknown>,
        key: string,
        getter: () => unknown,
        setter?: (val: unknown) => void,
    ): void {
        let map = exportSlotsByExports.get(exportsObj);
        if (!map) {
            map = new Map();
            exportSlotsByExports.set(exportsObj, map);
        }
        if (map.has(key)) {
            return;
        }
        const slot: ExportSlotState = {
            moduleId,
            exportsObj,
            key,
            baseGetter: getter,
            baseSetter: setter,
        };
        map.set(key, slot);
        trackedExportSlots.add(slot);
        try {
            Object.defineProperty(exportsObj, key, {
                configurable: true,
                enumerable: true,
                get: () => evaluatePatchedExportValue(slot, slot.baseGetter()),
                set: setter
                    ? (val: unknown) => {
                            slot.cacheRuleStamp = 0;
                            setter(val);
                        }
                    : undefined,
            });
        }
        catch {
            map.delete(key);
            trackedExportSlots.delete(slot);
        }
    }

    function ensureModuleExportSlots(moduleId: string | number, exportsObj: Record<string, unknown>): void {
        if (!isRecordObject(exportsObj)) {
            return;
        }
        const existingMap = exportSlotsByExports.get(exportsObj);
        for (const key of Object.keys(exportsObj)) {
            if (key === "__esModule" || existingMap?.has(key)) {
                continue;
            }
            const desc = Object.getOwnPropertyDescriptor(exportsObj, key);
            if (!desc || !desc.configurable) {
                continue;
            }
            if (typeof desc.get === "function") {
                const descGetter = (desc as { get: () => unknown }).get;
                const descSetter = (desc as { set?: (val: unknown) => void }).set;
                installConfigurableExportSlot(moduleId, exportsObj, key, descGetter, descSetter);
            }
            else if ("value" in desc && desc.writable) {
                let currentVal: unknown = desc.value;
                installConfigurableExportSlot(
                    moduleId,
                    exportsObj,
                    key,
                    () => currentVal,
                    next => {
                        currentVal = next;
                    },
                );
            }
        }
    }

    function notifyModuleLoaded(moduleId: string | number, exportsObj: Record<string, unknown>): void {
        if (!isRecordObject(exportsObj)) {
            return;
        }

        if (exportPatchRules.length > 0) {
            let matchedAnyRule = false;
            for (const rule of exportPatchRules) {
                if (matchesModuleFilter(moduleId, exportsObj, rule.filter)) {
                    matchedPatchRuleIds.add(rule.id);
                    matchedAnyRule = true;
                }
            }
            if (matchedAnyRule) {
                ensureModuleExportSlots(moduleId, exportsObj);
            }
        }

        if (onLoadSubscribers.size > 0) {
            for (const sub of [...onLoadSubscribers]) {
                if (sub.seen.has(moduleId)) {
                    continue;
                }
                if (matchesModuleFilter(moduleId, exportsObj, sub.filter)) {
                    sub.seen.add(moduleId);
                    try {
                        const cleanup = sub.cb({ id: moduleId, exports: exportsObj });
                        if (typeof cleanup === "function") {
                            sub.cleanups.set(moduleId, cleanup);
                        }
                    }
                    catch {
                        // isolate subscriber failure
                    }
                }
            }
        }

        if (pendingWaiters.size > 0) {
            for (const waiter of [...pendingWaiters]) {
                const found = matchExportInModule(exportsObj, waiter.filter);
                if (found !== undefined) {
                    waiter.cleanup();
                    waiter.resolve(found);
                }
            }
        }
    }

    function wrapModuleFactory(moduleId: string | number, factory: WebpackFactory): WebpackFactory {
        if (typeof factory !== "function" || wrappedFactories.has(factory)) {
            return factory;
        }
        rawFactories.set(String(moduleId), factory);
        const wrapped: WebpackFactory = function(this: unknown, mod, exports, req) {
            if (!webpackReq && typeof req === "function") {
                captureRequire(req);
            }
            const effectiveId = mod.id ?? moduleId;
            factory.call(this, mod, exports, req);
            loadedModules.set(String(effectiveId), mod);
            notifyModuleLoaded(effectiveId, mod.exports);
        };
        wrappedFactories.add(wrapped);
        return wrapped;
    }

    function wrapFactoriesTable(table: Record<string | number, WebpackFactory>): void {
        for (const id of Object.keys(table)) {
            const fn = table[id];
            if (typeof fn === "function" && !wrappedFactories.has(fn)) {
                table[id] = wrapModuleFactory(id, fn);
            }
        }
    }

    function patchRequireDefine(req: WebpackRequire): void {
        if (typeof req.d !== "function" || (req.d as { __cloverntPatched?: boolean }).__cloverntPatched) {
            return;
        }
        const origO = typeof req.o === "function"
            ? req.o.bind(req)
            : (obj: object, prop: string) => Object.hasOwn(obj, prop);

        const patchedD = (exportsObj: Record<string, unknown>, definition: Record<string, () => unknown>): void => {
            for (const key in definition) {
                if (origO(definition, key) && !origO(exportsObj, key)) {
                    Object.defineProperty(exportsObj, key, {
                        enumerable: true,
                        configurable: true,
                        get: definition[key],
                    });
                }
            }
        };
        (patchedD as { __cloverntPatched?: boolean }).__cloverntPatched = true;
        req.d = patchedD;
    }

    function captureRequire(req: WebpackRequire): void {
        if (webpackReq === req) {
            return;
        }
        webpackReq = req;
        patchRequireDefine(req);
        if (req.m && typeof req.m === "object") {
            wrapFactoriesTable(req.m);
        }
        if (req.c && typeof req.c === "object") {
            for (const [id, mod] of Object.entries(req.c)) {
                const key = String(mod?.id ?? id);
                if (mod && isRecordObject(mod.exports) && !loadedModules.has(key)) {
                    loadedModules.set(key, mod);
                    notifyModuleLoaded(mod.id ?? id, mod.exports);
                }
            }
        }
    }

    function allLoadedModules(): Iterable<RawWebpackModule> {
        if (webpackReq?.c) {
            for (const [id, mod] of Object.entries(webpackReq.c)) {
                const key = String(mod?.id ?? id);
                if (mod && !loadedModules.has(key)) {
                    loadedModules.set(key, mod);
                }
            }
        }
        return loadedModules.values();
    }

    function processChunkTuple(chunk: unknown): void {
        if (!Array.isArray(chunk) || chunk.length < 2) {
            return;
        }
        const moreModules = chunk[1] as Record<string | number, WebpackFactory> | undefined;
        if (moreModules && typeof moreModules === "object") {
            wrapFactoriesTable(moreModules);
        }
    }

    let probingRequire = false;
    let probeCounter = 0;

    function probeWebpackRequire(arr: WebpackChunkTuple[], pushFn: unknown): void {
        if (
            webpackReq
            || probingRequire
            || typeof pushFn !== "function"
            || pushFn === Array.prototype.push
            || (pushFn as { __cloverntIsNativePush?: boolean }).__cloverntIsNativePush
        ) {
            return;
        }
        probingRequire = true;
        const probeId = `__clovernt_probe_${++probeCounter}__`;
        const probeChunk: WebpackChunkTuple = [
            [probeId],
            {},
            req => {
                if (typeof req === "function") {
                    captureRequire(req);
                }
            },
        ];
        try {
            (pushFn as (...args: WebpackChunkTuple[]) => unknown).call(arr, probeChunk);
        }
        catch {
            // ignore non-webpack push implementation
        }
        finally {
            const idx = arr.indexOf(probeChunk);
            if (idx >= 0) {
                arr.splice(idx, 1);
            }
            probingRequire = false;
        }
    }

    function attachChunkArray(arr: WebpackChunkTuple[]): void {
        if (!Array.isArray(arr) || (arr as { __cloverntTapped?: boolean }).__cloverntTapped) {
            return;
        }
        (arr as { __cloverntTapped?: boolean }).__cloverntTapped = true;

        for (const existingChunk of arr) {
            processChunkTuple(existingChunk);
        }

        const initialPush = arr.push;
        const initialIsNative = initialPush === Array.prototype.push;
        let currentPush: typeof arr.push;

        const wrapPush = (fn: typeof arr.push, isNative: boolean): typeof arr.push => {
            if ((fn as { __cloverntPush?: boolean }).__cloverntPush) {
                return fn;
            }
            const wrappedPush = function(this: WebpackChunkTuple[], ...chunks: WebpackChunkTuple[]): number {
                for (const chunk of chunks) {
                    processChunkTuple(chunk);
                }
                return fn.apply(this, chunks);
            };
            (wrappedPush as { __cloverntPush?: boolean }).__cloverntPush = true;
            if (isNative) {
                (wrappedPush as { __cloverntIsNativePush?: boolean }).__cloverntIsNativePush = true;
            }
            return wrappedPush;
        };

        currentPush = wrapPush(initialPush, initialIsNative);
        Object.defineProperty(arr, "push", {
            configurable: true,
            enumerable: false,
            get: () => currentPush,
            set: (nextFn: unknown) => {
                if (typeof nextFn === "function") {
                    const isNative = nextFn === Array.prototype.push
                        || Boolean((nextFn as { __cloverntIsNativePush?: boolean }).__cloverntIsNativePush);
                    currentPush = wrapPush(nextFn as typeof arr.push, isNative);
                    if (!isNative) {
                        probeWebpackRequire(arr, nextFn);
                    }
                }
                else {
                    currentPush = nextFn as typeof arr.push;
                }
            },
        });

        if (!initialIsNative) {
            probeWebpackRequire(arr, initialPush);
        }
    }

    function installGlobalChunkTrap(): void {
        if (typeof globalThis === "undefined") {
            return;
        }
        const g = globalThis as Record<string, unknown>;
        const existing = g.webpackChunkqq_chat as WebpackChunkTuple[] | undefined;
        if (Array.isArray(existing)) {
            attachChunkArray(existing);
            return;
        }

        let chunkHolder: WebpackChunkTuple[] | undefined;
        try {
            const desc = Object.getOwnPropertyDescriptor(g, "webpackChunkqq_chat");
            if (desc && !desc.configurable) {
                return;
            }
            Object.defineProperty(g, "webpackChunkqq_chat", {
                configurable: true,
                enumerable: true,
                get: () => chunkHolder,
                set: val => {
                    chunkHolder = val as WebpackChunkTuple[] | undefined;
                    if (Array.isArray(chunkHolder)) {
                        attachChunkArray(chunkHolder);
                    }
                },
            });
        }
        catch {
            // ignore non-configurable global environment
        }
    }

    let chunkTrapInstalled = false;

    function ensureWebpackHookInstalled(): void {
        if (chunkTrapInstalled) {
            return;
        }
        chunkTrapInstalled = true;
        installGlobalChunkTrap();
    }

    function scheduleDiagnosticWarning(label: string | undefined, isMatched: () => boolean): Cleanup | undefined {
        if (!label || !onDiagnostic || typeof setTimeout !== "function") {
            return undefined;
        }
        const timer = setTimeout(() => {
            if (!isMatched()) {
                onDiagnostic(`webpack hook '${label}' has not matched any loaded module after 15s`);
            }
        }, DIAGNOSTIC_TIMEOUT_MS);
        (timer as unknown as { unref?: () => void }).unref?.();
        return () => {
            clearTimeout(timer);
        };
    }

    function patchMethodOnPrototype(
        proto: Record<string, unknown>,
        prop: string,
        wrapper: ProtoMethodWrapper<any, any[], any>,
    ): Cleanup {
        let propMap = methodStates.get(proto);
        if (!propMap) {
            propMap = new Map();
            methodStates.set(proto, propMap);
        }

        let state = propMap.get(prop);
        if (!state) {
            const origDesc = Object.getOwnPropertyDescriptor(proto, prop);
            const origVal = proto[prop];
            if (typeof origVal !== "function") {
                return () => {};
            }
            const newState: MethodDispatchState = {
                proto,
                prop,
                originalDescriptor: origDesc,
                originalFn: origVal as (...args: unknown[]) => unknown,
                wrappers: [],
                compiledChain: null,
                dispatcher(this: unknown, ...args: unknown[]) {
                    if (!newState.compiledChain) {
                        let fn = newState.originalFn;
                        for (const entry of newState.wrappers) {
                            fn = entry.wrap(fn);
                        }
                        newState.compiledChain = fn;
                    }
                    return newState.compiledChain.apply(this, args);
                },
            };
            Object.defineProperty(proto, prop, {
                configurable: true,
                enumerable: origDesc?.enumerable ?? false,
                writable: true,
                value: newState.dispatcher,
            });
            state = newState;
            propMap.set(prop, state);
        }

        const entry = { id: nextPatchId++, wrap: wrapper };
        state.wrappers.push(entry);
        state.compiledChain = null;

        let active = true;
        return () => {
            if (!active || !state) {
                return;
            }
            active = false;
            const idx = state.wrappers.indexOf(entry);
            if (idx >= 0) {
                state.wrappers.splice(idx, 1);
                state.compiledChain = null;
            }
            if (state.wrappers.length === 0 && proto[prop] === state.dispatcher) {
                if (state.originalDescriptor) {
                    Object.defineProperty(proto, prop, state.originalDescriptor);
                }
                else {
                    delete proto[prop];
                }
                propMap?.delete(prop);
            }
        };
    }

    function patchAccessorOnPrototype(
        proto: Record<string, unknown>,
        prop: string,
        patch: ProtoAccessorPatch<any, any>,
    ): Cleanup {
        const located = findPropertyDescriptorInChain(proto, prop);
        const owner = located?.owner ?? proto;
        const origDesc = located?.descriptor ?? {
            configurable: true,
            enumerable: true,
            get: undefined,
            set: undefined,
        };
        if (origDesc.configurable === false) {
            return () => {};
        }

        let propMap = accessorStates.get(owner);
        if (!propMap) {
            propMap = new Map();
            accessorStates.set(owner, propMap);
        }

        let state = propMap.get(prop);

        if (!state) {
            const origGet = (origDesc as { get?: (this: unknown) => unknown }).get;
            const origSet = (origDesc as { set?: (this: unknown, val: unknown) => void }).set;
            const newState: AccessorDispatchState = {
                proto: owner,
                prop,
                originalDescriptor: origDesc,
                patches: [],
                compiledGet: origGet,
                compiledSet: origSet,
            };
            Object.defineProperty(owner, prop, {
                configurable: true,
                enumerable: origDesc.enumerable ?? false,
                get: origGet || patch.get
                    ? function(this: unknown) {
                        return newState.compiledGet?.call(this);
                    }
                    : undefined,
                set: origSet || patch.set
                    ? function(this: unknown, val: unknown) {
                        newState.compiledSet?.call(this, val);
                    }
                    : undefined,
            });
            state = newState;
            propMap.set(prop, state);
        }

        const entry = { id: nextPatchId++, patch };
        state.patches.push(entry);
        rebuildCompiledAccessor(state);

        let active = true;
        return () => {
            if (!active || !state) {
                return;
            }
            active = false;
            const idx = state.patches.indexOf(entry);
            if (idx >= 0) {
                state.patches.splice(idx, 1);
                rebuildCompiledAccessor(state);
            }
            if (state.patches.length === 0) {
                Object.defineProperty(owner, prop, state.originalDescriptor);
                propMap?.delete(prop);
            }
        };
    }

    function applyProtoPatchToObject(
        candidate: unknown,
        prop: string,
        patch: ProtoPatch<any, any[], any>,
    ): Cleanup | null {
        let targetObj: Record<string, unknown> | null = null;
        if (typeof candidate === "function") {
            const proto = (candidate as { prototype?: unknown }).prototype;
            if (isRecordObject(proto) && prop in proto) {
                targetObj = proto;
            }
            else if (prop in (candidate as unknown as Record<string, unknown>)) {
                targetObj = candidate as unknown as Record<string, unknown>;
            }
        }
        else if (isRecordObject(candidate) && prop in candidate) {
            targetObj = candidate;
        }
        if (!targetObj) {
            return null;
        }
        if (typeof patch === "function") {
            return typeof targetObj[prop] === "function"
                ? patchMethodOnPrototype(targetObj, prop, patch)
                : null;
        }
        return patchAccessorOnPrototype(targetObj, prop, patch);
    }

    const api: CloverWebpackApi = {
        find<T = unknown>(filter: WebpackExportFilter<T>): T | undefined {
            ensureWebpackHookInstalled();
            for (const mod of allLoadedModules()) {
                const found = matchExportInModule(mod.exports, filter);
                if (found !== undefined) {
                    return found;
                }
            }
            return undefined;
        },

        waitFor<T = unknown>(filter: WebpackExportFilter<T>, options?: WaitOptions): Promise<T> {
            const immediate = api.find(filter);
            if (immediate !== undefined) {
                return Promise.resolve(immediate);
            }
            if (options?.signal?.aborted) {
                return Promise.reject(options.signal.reason ?? new Error("webpack.waitFor aborted"));
            }

            return new Promise<T>((resolve, reject) => {
                let timer: ReturnType<typeof setTimeout> | undefined;
                let waiter: PendingWaiter;

                const onAbort = (): void => {
                    waiter.cleanup();
                    reject(options?.signal?.reason ?? new Error("webpack.waitFor aborted"));
                };

                const cleanup: Cleanup = () => {
                    pendingWaiters.delete(waiter);
                    if (timer !== undefined) {
                        clearTimeout(timer);
                    }
                    options?.signal?.removeEventListener("abort", onAbort);
                };

                waiter = {
                    filter,
                    resolve: resolve as (val: unknown) => void,
                    cleanup,
                };
                pendingWaiters.add(waiter);

                if (options?.signal) {
                    options.signal.addEventListener("abort", onAbort, { once: true });
                }
                if (options?.timeoutMs !== undefined && options.timeoutMs > 0) {
                    timer = setTimeout(() => {
                        cleanup();
                        reject(new Error(`webpack.waitFor timed out after ${options.timeoutMs}ms`));
                    }, options.timeoutMs);
                }
            });
        },

        onLoad(filter: WebpackModuleFilter, cb: (mod: CloverWebpackModule) => Cleanup | void): Cleanup {
            if (!filter || typeof filter !== "object") {
                throw new TypeError("webpack.onLoad: filter must be an object");
            }
            if (typeof cb !== "function") {
                throw new TypeError("webpack.onLoad: callback must be a function");
            }
            ensureWebpackHookInstalled();

            const sub: OnLoadSubscriber = {
                filter,
                cb,
                seen: new Set(),
                cleanups: new Map(),
            };
            onLoadSubscribers.add(sub);

            for (const mod of allLoadedModules()) {
                if (!sub.seen.has(mod.id) && matchesModuleFilter(mod.id, mod.exports, filter)) {
                    sub.seen.add(mod.id);
                    try {
                        const cleanup = cb({ id: mod.id, exports: mod.exports });
                        if (typeof cleanup === "function") {
                            sub.cleanups.set(mod.id, cleanup);
                        }
                    }
                    catch {
                        // isolate callback error
                    }
                }
            }

            const cancelDiag = scheduleDiagnosticWarning(filter.label, () => sub.seen.size > 0 || !onLoadSubscribers.has(sub));

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                cancelDiag?.();
                onLoadSubscribers.delete(sub);
                for (const cleanup of [
                    ...sub.cleanups.values(),
                ].toReversed()) {
                    try {
                        cleanup();
                    }
                    catch {
                        // ignore cleanup error
                    }
                }
                sub.cleanups.clear();
            };
        },

        patchExport(filter: WebpackModuleFilter, patcher: WebpackExportPatcher): Cleanup {
            if (!filter || typeof filter !== "object") {
                throw new TypeError("webpack.patchExport: filter must be an object");
            }
            if (typeof patcher !== "function") {
                throw new TypeError("webpack.patchExport: patcher must be a function");
            }
            ensureWebpackHookInstalled();

            const rule: ExportPatchRule = {
                id: nextPatchId++,
                filter,
                patcher,
            };
            exportPatchRules.push(rule);
            exportPatchEpoch++;

            for (const mod of allLoadedModules()) {
                if (matchesModuleFilter(mod.id, mod.exports, filter)) {
                    matchedPatchRuleIds.add(rule.id);
                    ensureModuleExportSlots(mod.id, mod.exports);
                }
            }

            const cancelDiag = scheduleDiagnosticWarning(
                filter.label,
                () => matchedPatchRuleIds.has(rule.id) || !exportPatchRules.includes(rule),
            );

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                cancelDiag?.();
                matchedPatchRuleIds.delete(rule.id);
                const idx = exportPatchRules.indexOf(rule);
                if (idx >= 0) {
                    exportPatchRules.splice(idx, 1);
                    exportPatchEpoch++;
                }
                for (const slot of trackedExportSlots) {
                    slot.cacheRaw = undefined;
                    slot.cachePatched = undefined;
                    slot.cacheRuleStamp = 0;
                }
            };
        },

        patchProto<TThis = any, TArgs extends unknown[] = any[], TReturn = any>(
            target: WebpackTarget,
            prop: string,
            patch: ProtoPatch<TThis, TArgs, TReturn>,
        ): Cleanup {
            if (typeof prop !== "string" || !prop) {
                throw new TypeError("webpack.patchProto: prop must be a non-empty string");
            }
            const patchedObjects = new WeakSet<object>();
            const cleanups: Cleanup[] = [];

            const tryPatchInExports = (exportsObj: Record<string, unknown>): void => {
                if (isExportFilter(target)) {
                    const matched = matchExportInModule(exportsObj, target);
                    if (isRecordObject(matched) && !patchedObjects.has(matched)) {
                        const off = applyProtoPatchToObject(matched, prop, patch);
                        if (off) {
                            patchedObjects.add(matched);
                            cleanups.push(off);
                        }
                    }
                    return;
                }

                for (const candidate of [
                    exportsObj,
                    ...safeExportEntries(exportsObj).map(([, v]) => v),
                ]) {
                    if (isRecordObject(candidate) && !patchedObjects.has(candidate)) {
                        const off = applyProtoPatchToObject(candidate, prop, patch);
                        if (off) {
                            patchedObjects.add(candidate);
                            cleanups.push(off);
                        }
                    }
                }
            };

            const moduleFilter: WebpackModuleFilter = isExportFilter(target)
                ? {
                        label: typeof target === "object"
                            ? target.label
                            : undefined,
                        where: exportsObj => matchExportInModule(exportsObj, target) !== undefined,
                    }
                : target;

            const offLoad = api.onLoad(moduleFilter, mod => {
                tryPatchInExports(mod.exports);
            });

            return () => {
                offLoad();
                for (const off of cleanups.toReversed()) {
                    off();
                }
                cleanups.length = 0;
            };
        },
    };

    return {
        api,
        prewarm: ensureWebpackHookInstalled,
    };
}
