import type {
    Cleanup,
    CloverVueApi,
    CloverVueApp,
    CloverVueInstance,
    VueComponentHooks,
    VueComponentMatcher,
} from "../../../../sdk/src/shared/hooks";

interface RawVueVNode {
    el?: Node | null;
    component?: RawVueComponentInstance | null;
    children?: unknown;
    dynamicChildren?: unknown[] | null;
}

interface RawVueAppContext {
    app?: RawVueApp | null;
    mixins?: Array<Record<string, unknown>>;
    optionsCache?: WeakMap<object, unknown>;
}

interface RawVueComponentType {
    name?: string;
    __name?: string;
    displayName?: string;
    __file?: string;
    __c?: { name?: string };
    __vccOpts?: { name?: string };
}

interface RawVueComponentInstance {
    uid: number;
    type?: RawVueComponentType | string;
    props?: Record<string, unknown>;
    proxy?: Record<string, unknown> | null;
    setupState?: Record<string, unknown>;
    parent?: RawVueComponentInstance | null;
    appContext?: RawVueAppContext | null;
    vnode?: RawVueVNode;
    subTree?: RawVueVNode;
    isUnmounted?: boolean;
    isDeactivated?: boolean;
    u?: Array<() => void> | null;
    um?: Array<() => void> | null;
    update?: () => void;
    render?: (...args: unknown[]) => unknown;
    __cloverntRenderWrapped?: boolean;
}

export interface VueHookController {
    readonly api: CloverVueApi;
    prewarm: () => void;
}

interface RawVueApp {
    version?: string;
    _container?: Element | null;
    _instance?: RawVueComponentInstance | null;
    _ceVNode?: RawVueVNode | null;
    _context?: RawVueAppContext;
    mixin?: (mixin: Record<string, unknown>) => unknown;
    provide?: (key: string | symbol, value: unknown) => unknown;
}

interface AppSubscriber {
    cb: (app: CloverVueApp) => Cleanup | void;
    seen: WeakSet<object>;
    cleanups: Cleanup[];
}

interface ComponentRule {
    id: number;
    match: VueComponentMatcher;
    hooks: VueComponentHooks;
    mountedCleanups: Map<RawVueComponentInstance, Cleanup>;
    mountedNotified: WeakSet<RawVueComponentInstance>;
}

interface DevtoolsHook {
    enabled?: boolean;
    apps?: Set<RawVueApp> | RawVueApp[];
    events?: Map<string, Array<(...args: unknown[]) => void>>;
    on: (event: string, fn: (...args: unknown[]) => void) => void;
    once?: (event: string, fn: (...args: unknown[]) => void) => void;
    off?: (event: string, fn: (...args: unknown[]) => void) => void;
    emit: (event: string, ...args: unknown[]) => void;
    cleanupBuffer?: (matchArg: unknown) => boolean;
}

const VUE_CLASS_NAME_KEY = "qq_container__vue_class_name";

function isElementNode(node: unknown): node is Element {
    if (!node || typeof node !== "object") {
        return false;
    }
    if (typeof Element !== "undefined" && node instanceof Element) {
        return true;
    }
    return (node as { nodeType?: unknown }).nodeType === 1
        && typeof (node as { matches?: unknown }).matches === "function";
}

function resolveElementFromVNode(vnode: RawVueVNode | undefined | null): Element | null {
    if (!vnode) {
        return null;
    }
    if (isElementNode(vnode.el)) {
        return vnode.el;
    }
    const nextSib = (vnode.el as { nextElementSibling?: unknown } | null | undefined)?.nextElementSibling;
    if (isElementNode(nextSib)) {
        return nextSib;
    }
    if (Array.isArray(vnode.children)) {
        for (const child of vnode.children) {
            if (child && typeof child === "object") {
                const found = resolveElementFromVNode(child as RawVueVNode);
                if (found) {
                    return found;
                }
            }
        }
    }
    return null;
}

function resolveComponentName(raw: RawVueComponentInstance): string {
    const setupClassName = raw.setupState?.[VUE_CLASS_NAME_KEY];
    if (typeof setupClassName === "string" && setupClassName) {
        return setupClassName;
    }
    const t = raw.type;
    if (typeof t === "string") {
        return t;
    }
    if (t && typeof t === "object") {
        if (t.__name) {
            return t.__name;
        }
        if (t.name) {
            return t.name;
        }
        if (t.__c?.name) {
            return t.__c.name;
        }
        if (t.__vccOpts?.name) {
            return t.__vccOpts.name;
        }
        if (t.displayName) {
            return t.displayName;
        }
        if (typeof t.__file === "string") {
            const base = t.__file.split(/[\\/]/).pop()?.replace(/\.\w+$/, "");
            if (base) {
                return base;
            }
        }
    }
    return "";
}

function canMatchEmptyElement(matcher: VueComponentMatcher): boolean {
    return matcher.name !== undefined
        || Boolean(matcher.props?.length)
        || Boolean(matcher.where);
}

function collectVNodeComponents(rootVNode: RawVueVNode | null | undefined): RawVueComponentInstance[] {
    const components: RawVueComponentInstance[] = [];
    if (!rootVNode || typeof rootVNode !== "object") {
        return components;
    }
    const seenComponents = new WeakSet<object>();
    const seenVNodes = new WeakSet<object>();
    const compStack: RawVueComponentInstance[] = [];
    const vnodeStack: RawVueVNode[] = [rootVNode];

    const pushVNodeList = (list: unknown): void => {
        if (!Array.isArray(list)) {
            return;
        }
        for (const item of list as unknown[]) {
            if (item && typeof item === "object") {
                vnodeStack.push(item);
            }
        }
    };

    while (compStack.length > 0 || vnodeStack.length > 0) {
        const comp = compStack.pop();
        if (comp) {
            if (seenComponents.has(comp)) {
                continue;
            }
            seenComponents.add(comp);
            components.push(comp);
            if (comp.subTree && typeof comp.subTree === "object") {
                vnodeStack.push(comp.subTree);
            }
            continue;
        }

        const vnode = vnodeStack.pop();
        if (!vnode || seenVNodes.has(vnode)) {
            continue;
        }
        seenVNodes.add(vnode);
        if (vnode.component && typeof vnode.component === "object") {
            compStack.push(vnode.component);
        }
        pushVNodeList(vnode.children);
        pushVNodeList(vnode.dynamicChildren);
    }

    return components;
}

function resetOptionsCache(appContext: RawVueAppContext | null | undefined): void {
    if (appContext?.optionsCache instanceof WeakMap) {
        appContext.optionsCache = new WeakMap();
    }
}

function installElementPropertyHook(
    prop: string,
    onSet: (nextVal: unknown, prevVal: unknown) => void,
): void {
    if (typeof Element === "undefined" || !Element.prototype) {
        return;
    }
    const existingDesc = Object.getOwnPropertyDescriptor(Element.prototype, prop);
    if (existingDesc && !existingDesc.configurable) {
        return;
    }
    const perElement = new WeakMap<Element, unknown>();
    const readValue = (el: Element): unknown => existingDesc?.get
        ? (existingDesc.get as (this: Element) => unknown).call(el)
        : perElement.get(el);
    try {
        Object.defineProperty(Element.prototype, prop, {
            configurable: true,
            enumerable: false,
            get(this: Element): unknown {
                return readValue(this);
            },
            set(this: Element, val: unknown) {
                const prevVal = readValue(this);
                if (existingDesc?.set) {
                    existingDesc.set.call(this, val);
                }
                else if (val === undefined) {
                    perElement.delete(this);
                }
                else {
                    perElement.set(this, val);
                }
                onSet(val, prevVal);
            },
        });
    }
    catch {
        // ignore non-extensible Element.prototype
    }
}

export function createVueHook(): VueHookController {
    const capturedApps = new Set<RawVueApp>();
    const wrappedApps = new WeakMap<RawVueApp, CloverVueApp>();
    const appSubscribers = new Set<AppSubscriber>();

    const liveComponents = new Set<RawVueComponentInstance>();
    const wrappedInstances = new WeakMap<RawVueComponentInstance, CloverVueInstance>();
    const elementToInstance = new WeakMap<Element, RawVueComponentInstance>();
    const lifecycleStageSeen = new WeakMap<RawVueComponentInstance, Set<string>>();
    const capturedStandaloneContexts = new WeakSet<object>();
    const mixinInitialized = new WeakSet<RawVueComponentInstance>();
    const attachedPreMixinHooks = new WeakSet<RawVueComponentInstance>();

    const componentRules: ComponentRule[] = [];
    let nextRuleId = 1;
    let mountsSincePrune = 0;

    function pruneUnmountedComponents(): void {
        mountsSincePrune = 0;
        for (const comp of [...liveComponents]) {
            if (comp.isUnmounted) {
                liveComponents.delete(comp);
            }
        }
        for (const rule of componentRules) {
            if (rule.mountedCleanups.size === 0) {
                continue;
            }
            for (const [comp, cleanup] of [
                ...rule.mountedCleanups.entries(),
            ]) {
                if (!comp.isUnmounted) {
                    continue;
                }
                rule.mountedNotified.delete(comp);
                rule.mountedCleanups.delete(comp);
                try {
                    cleanup();
                }
                catch {
                    // isolate cleanup error
                }
            }
        }
    }

    function wrapInstance(raw: RawVueComponentInstance): CloverVueInstance {
        const cached = wrappedInstances.get(raw);
        if (cached) {
            return cached;
        }
        const inst: CloverVueInstance = {
            get uid() {
                return raw.uid;
            },
            get name() {
                return resolveComponentName(raw);
            },
            get el() {
                return resolveElementFromVNode(raw.vnode) ?? resolveElementFromVNode(raw.subTree);
            },
            get props() {
                return raw.props ?? {};
            },
            get proxy() {
                return raw.proxy ?? null;
            },
            get setupState() {
                return raw.setupState ?? {};
            },
            get parent() {
                return raw.parent
                    ? wrapInstance(raw.parent)
                    : null;
            },
            raw,
            forceUpdate() {
                if (!raw.isUnmounted) {
                    if (typeof raw.update === "function") {
                        raw.update();
                    }
                    else if (typeof (raw.proxy as { $forceUpdate?: unknown } | null)?.$forceUpdate === "function") {
                        (raw.proxy as { $forceUpdate: () => void }).$forceUpdate();
                    }
                }
            },
        };
        wrappedInstances.set(raw, inst);
        return inst;
    }

    function matchesComponent(inst: CloverVueInstance, matcher: VueComponentMatcher, allowEmptyEl = false): boolean {
        if (matcher.name !== undefined) {
            const name = inst.name;
            if (typeof matcher.name === "string") {
                if (name !== matcher.name && name.toLowerCase() !== matcher.name.toLowerCase()) {
                    return false;
                }
            }
            else {
                matcher.name.lastIndex = 0;
                if (!matcher.name.test(name)) {
                    return false;
                }
            }
        }
        if (matcher.props) {
            const propsObj = inst.props;
            for (const key of matcher.props) {
                if (!(key in propsObj)) {
                    return false;
                }
            }
        }
        if (matcher.selector) {
            const el = inst.el;
            if (el) {
                try {
                    if (!el.matches(matcher.selector)) {
                        return false;
                    }
                }
                catch {
                    return false;
                }
            }
            else {
                if (!allowEmptyEl) {
                    return false;
                }
            }
        }
        if (matcher.where) {
            try {
                if (!matcher.where(inst)) {
                    return false;
                }
            }
            catch {
                return false;
            }
        }
        return true;
    }

    function ensureRenderWrapped(raw: RawVueComponentInstance): void {
        if (raw.__cloverntRenderWrapped || typeof raw.render !== "function") {
            return;
        }
        raw.__cloverntRenderWrapped = true;
        const origRender = raw.render;
        raw.render = function(this: unknown, ...args: unknown[]) {
            if (componentRules.length > 0) {
                const inst = wrapInstance(raw);
                for (const rule of componentRules) {
                    if (rule.hooks.beforeRender && matchesComponent(inst, rule.match, true)) {
                        try {
                            rule.hooks.beforeRender(inst);
                        }
                        catch {
                            // isolate beforeRender error
                        }
                    }
                }
            }
            return origRender.apply(this, args);
        };
    }

    function markStageOnce(raw: RawVueComponentInstance, stage: string): boolean {
        let set = lifecycleStageSeen.get(raw);
        if (!set) {
            set = new Set();
            lifecycleStageSeen.set(raw, set);
        }
        if (set.has(stage)) {
            return false;
        }
        set.add(stage);
        return true;
    }

    function indexInstanceElements(raw: RawVueComponentInstance): void {
        const vnodeEl = resolveElementFromVNode(raw.vnode);
        if (vnodeEl && !elementToInstance.has(vnodeEl)) {
            elementToInstance.set(vnodeEl, raw);
        }
        const subEl = resolveElementFromVNode(raw.subTree);
        if (subEl && !elementToInstance.has(subEl)) {
            elementToInstance.set(subEl, raw);
        }
    }

    function handleBeforeCreate(raw: RawVueComponentInstance): void {
        if (componentRules.length === 0) {
            return;
        }
        if (!markStageOnce(raw, "beforeCreate")) {
            return;
        }
        if (!raw.isUnmounted) {
            liveComponents.add(raw);
        }
        const inst = wrapInstance(raw);
        for (const rule of componentRules) {
            if (rule.hooks.beforeCreate && matchesComponent(inst, rule.match, true)) {
                try {
                    rule.hooks.beforeCreate(inst);
                }
                catch {
                    // isolate hook error
                }
            }
        }
    }

    function handleCreated(raw: RawVueComponentInstance): void {
        if (componentRules.length === 0) {
            return;
        }
        if (!markStageOnce(raw, "created")) {
            return;
        }
        if (!raw.isUnmounted) {
            liveComponents.add(raw);
        }
        if (componentRules.some(r => Boolean(r.hooks.beforeRender))) {
            ensureRenderWrapped(raw);
        }
        const inst = wrapInstance(raw);
        for (const rule of componentRules) {
            if (rule.hooks.created && matchesComponent(inst, rule.match, true)) {
                try {
                    rule.hooks.created(inst);
                }
                catch {
                    // isolate hook error
                }
            }
        }
    }

    function invokeRuleMounted(
        rule: ComponentRule,
        raw: RawVueComponentInstance,
        inst: CloverVueInstance,
    ): boolean {
        if (
            !rule.hooks.mounted
            || rule.mountedNotified.has(raw)
            || rule.mountedCleanups.has(raw)
            || !matchesComponent(inst, rule.match)
        ) {
            return false;
        }
        rule.mountedNotified.add(raw);
        try {
            const cleanup = rule.hooks.mounted(inst);
            if (typeof cleanup === "function") {
                rule.mountedCleanups.set(raw, cleanup);
            }
        }
        catch {
            // isolate hook error
        }
        return true;
    }

    function dispatchMountedRules(
        raw: RawVueComponentInstance,
        trackNewlyMounted = false,
    ): Set<ComponentRule> | undefined {
        const inst = wrapInstance(raw);
        let newlyMounted: Set<ComponentRule> | undefined;
        for (const rule of componentRules) {
            if (invokeRuleMounted(rule, raw, inst) && trackNewlyMounted) {
                newlyMounted ??= new Set();
                newlyMounted.add(rule);
            }
        }
        return newlyMounted;
    }

    function handleMounted(raw: RawVueComponentInstance): void {
        if (raw.isUnmounted) {
            liveComponents.delete(raw);
            return;
        }
        liveComponents.add(raw);
        if (++mountsSincePrune >= 256) {
            pruneUnmountedComponents();
        }
        indexInstanceElements(raw);
        if (componentRules.length === 0) {
            return;
        }
        if (componentRules.some(r => Boolean(r.hooks.beforeRender))) {
            ensureRenderWrapped(raw);
        }
        if (!markStageOnce(raw, "mounted")) {
            return;
        }
        dispatchMountedRules(raw);
    }

    function handleUpdated(
        raw: RawVueComponentInstance,
        skipRules?: ReadonlySet<ComponentRule>,
    ): void {
        if (componentRules.length === 0) {
            return;
        }
        indexInstanceElements(raw);
        const inst = wrapInstance(raw);
        for (const rule of componentRules) {
            if (rule.hooks.updated && !skipRules?.has(rule) && matchesComponent(inst, rule.match)) {
                try {
                    rule.hooks.updated(inst);
                }
                catch {
                    // isolate hook error
                }
            }
        }
    }

    function handleUnmounted(raw: RawVueComponentInstance): void {
        liveComponents.delete(raw);
        if (componentRules.length === 0) {
            return;
        }
        if (!markStageOnce(raw, "unmounted")) {
            return;
        }
        const inst = wrapInstance(raw);
        for (const rule of componentRules) {
            rule.mountedNotified.delete(raw);
            const mountedCleanup = rule.mountedCleanups.get(raw);
            if (mountedCleanup) {
                rule.mountedCleanups.delete(raw);
                try {
                    mountedCleanup();
                }
                catch {
                    // isolate cleanup error
                }
            }
            if (rule.hooks.unmounted && matchesComponent(inst, rule.match, true)) {
                try {
                    rule.hooks.unmounted(inst);
                }
                catch {
                    // isolate hook error
                }
            }
        }
    }

    function resolveInternalFromThis(vm: unknown): RawVueComponentInstance | null {
        if (!vm || typeof vm !== "object") {
            return null;
        }
        const internal = (vm as { $?: RawVueComponentInstance }).$;
        if (internal && typeof internal.uid === "number") {
            return internal;
        }
        return null;
    }

    const cloverMixin = {
        beforeCreate(this: unknown) {
            const raw = resolveInternalFromThis(this);
            if (raw) {
                mixinInitialized.add(raw);
                handleBeforeCreate(raw);
            }
        },
        created(this: unknown) {
            const raw = resolveInternalFromThis(this);
            if (raw) {
                mixinInitialized.add(raw);
                handleCreated(raw);
            }
        },
        mounted(this: unknown) {
            const raw = resolveInternalFromThis(this);
            if (raw) {
                handleMounted(raw);
            }
        },
        updated(this: unknown) {
            const raw = resolveInternalFromThis(this);
            if (raw) {
                handleUpdated(raw);
            }
        },
        unmounted(this: unknown) {
            const raw = resolveInternalFromThis(this);
            if (raw) {
                handleUnmounted(raw);
            }
        },
    };

    function attachMixinToAppContext(appContext: RawVueAppContext | null | undefined): void {
        if (!appContext || capturedStandaloneContexts.has(appContext)) {
            return;
        }
        capturedStandaloneContexts.add(appContext);
        if (Array.isArray(appContext.mixins) && !appContext.mixins.includes(cloverMixin)) {
            appContext.mixins.push(cloverMixin);
        }
        resetOptionsCache(appContext);
    }

    function attachPreMixinLifecycle(comp: RawVueComponentInstance): void {
        if (mixinInitialized.has(comp) || attachedPreMixinHooks.has(comp)) {
            return;
        }
        attachedPreMixinHooks.add(comp);
        const onUpdated = (): void => {
            handleUpdated(comp);
        };
        const onUnmounted = (): void => {
            handleUnmounted(comp);
        };
        if (Array.isArray(comp.u)) {
            comp.u.push(onUpdated);
        }
        else {
            comp.u = [onUpdated];
        }
        if (Array.isArray(comp.um)) {
            comp.um.push(onUnmounted);
        }
        else {
            comp.um = [onUnmounted];
        }
    }

    function rescueEmptyComponent(
        comp: RawVueComponentInstance,
        rules: readonly ComponentRule[],
    ): boolean {
        if (
            comp.isUnmounted
            || comp.isDeactivated
            || resolveElementFromVNode(comp.vnode)
            || resolveElementFromVNode(comp.subTree)
        ) {
            return false;
        }
        const inst = wrapInstance(comp);
        if (!rules.some(rule => Boolean(rule.hooks.beforeRender) && canMatchEmptyElement(rule.match) && matchesComponent(inst, rule.match, true))) {
            return false;
        }
        try {
            inst.forceUpdate();
        }
        catch {
            // isolate rescue render error
        }
        return Boolean(resolveElementFromVNode(comp.vnode) || resolveElementFromVNode(comp.subTree));
    }

    function handleUnmountedVNode(
        prevVNode: RawVueVNode,
        keepSet?: ReadonlySet<RawVueComponentInstance>,
    ): void {
        for (const comp of collectVNodeComponents(prevVNode)) {
            if (!keepSet || !keepSet.has(comp) || comp.isUnmounted) {
                handleUnmounted(comp);
            }
        }
    }

    function captureStandaloneVNode(rootVNode: RawVueVNode): RawVueComponentInstance[] {
        const components = collectVNodeComponents(rootVNode);
        for (const comp of components) {
            if (comp.isUnmounted) {
                continue;
            }
            const appContext = comp.appContext;
            if (appContext?.app) {
                captureVueApp(appContext.app);
                continue;
            }
            attachMixinToAppContext(appContext);
            if (mixinInitialized.has(comp)) {
                liveComponents.add(comp);
                indexInstanceElements(comp);
            }
            else {
                liveComponents.add(comp);
                ensureRenderWrapped(comp);
                const wasMounted = lifecycleStageSeen.get(comp)?.has("mounted") ?? false;
                const rescued = componentRules.length > 0 && rescueEmptyComponent(comp, componentRules);
                attachPreMixinLifecycle(comp);
                if (wasMounted) {
                    if (rescued) {
                        indexInstanceElements(comp);
                        handleUpdated(comp, dispatchMountedRules(comp, true));
                    }
                }
                else {
                    handleMounted(comp);
                }
            }
        }
        return components;
    }

    function wrapVueApp(rawApp: RawVueApp): CloverVueApp {
        const cached = wrappedApps.get(rawApp);
        if (cached) {
            return cached;
        }
        const wrapped: CloverVueApp = {
            get version() {
                return rawApp.version ?? "3.x";
            },
            get container() {
                return rawApp._container ?? null;
            },
            raw: rawApp,
            mixin(mixinObj) {
                rawApp.mixin?.(mixinObj);
            },
            provide(key, value) {
                rawApp.provide?.(key, value);
            },
        };
        wrappedApps.set(rawApp, wrapped);
        return wrapped;
    }

    function captureVueApp(rawApp: unknown): void {
        if (!rawApp || typeof rawApp !== "object") {
            return;
        }
        const app = rawApp as RawVueApp;
        if (typeof app.mixin !== "function") {
            return;
        }
        const isNew = !capturedApps.has(app);
        if (isNew) {
            capturedApps.add(app);
            try {
                app.mixin(cloverMixin);
            }
            catch {
                const mixins = app._context?.mixins;
                if (Array.isArray(mixins) && !mixins.includes(cloverMixin)) {
                    mixins.push(cloverMixin);
                }
            }
            resetOptionsCache(app._context);
        }

        const rootInstance = app._instance ?? app._ceVNode?.component;
        if (rootInstance) {
            for (const comp of collectVNodeComponents({ component: rootInstance })) {
                if (!comp.isUnmounted) {
                    handleMounted(comp);
                }
            }
        }

        if (isNew) {
            const wrapped = wrapVueApp(app);
            for (const sub of [...appSubscribers]) {
                if (!sub.seen.has(app)) {
                    sub.seen.add(app);
                    try {
                        const cleanup = sub.cb(wrapped);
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
    }

    function installDevtoolsAndElementHooks(): void {
        if (typeof globalThis === "undefined") {
            return;
        }
        const g = globalThis as Record<string, unknown>;
        g.__VUE_PROD_DEVTOOLS__ = true;

        const preExisting = g.__VUE_DEVTOOLS_GLOBAL_HOOK__ as DevtoolsHook | undefined;
        const listeners = new Map<string, Set<(...args: unknown[]) => void>>();

        const onInternal = (event: string, fn: (...args: unknown[]) => void): void => {
            let set = listeners.get(event);
            if (!set) {
                set = new Set();
                listeners.set(event, set);
            }
            set.add(fn);
        };

        onInternal("app:init", (app: unknown) => {
            captureVueApp(app);
        });
        onInternal("app:unmount", (app: unknown) => {
            if (app && typeof app === "object") {
                capturedApps.delete(app);
                pruneUnmountedComponents();
            }
        });
        onInternal("component:added", (_app: unknown, _uid: unknown, _parentUid: unknown, component: unknown) => {
            if (component && typeof component === "object") {
                handleMounted(component as RawVueComponentInstance);
            }
        });
        onInternal("component:updated", (_app: unknown, _uid: unknown, _parentUid: unknown, component: unknown) => {
            if (component && typeof component === "object") {
                const comp = component as RawVueComponentInstance;
                if (componentRules.length === 0 || mixinInitialized.has(comp)) {
                    return;
                }
                indexInstanceElements(comp);
                if (!lifecycleStageSeen.has(comp)) {
                    handleMounted(comp);
                }
            }
        });
        onInternal("component:removed", (_app: unknown, _uid: unknown, _parentUid: unknown, component: unknown) => {
            if (component && typeof component === "object") {
                handleUnmounted(component as RawVueComponentInstance);
            }
        });

        if (preExisting && typeof preExisting.on === "function" && typeof preExisting.emit === "function") {
            if (typeof preExisting.cleanupBuffer !== "function") {
                try {
                    preExisting.cleanupBuffer = () => false;
                }
                catch {
                    // ignore non-writable third-party hook
                }
            }
            for (const [ev, set] of listeners) {
                for (const fn of set) {
                    preExisting.on(ev, fn);
                }
            }
            if (preExisting.apps) {
                for (const app of preExisting.apps) {
                    captureVueApp(app);
                }
            }
        }
        else {
            const apps = new Set<RawVueApp>();
            const hook: DevtoolsHook = {
                enabled: true,
                apps,
                on(event, fn) {
                    onInternal(event, fn);
                },
                once(event, fn) {
                    const wrapper = (...args: unknown[]): void => {
                        hook.off?.(event, wrapper);
                        fn(...args);
                    };
                    onInternal(event, wrapper);
                },
                off(event, fn) {
                    listeners.get(event)?.delete(fn);
                },
                cleanupBuffer() {
                    return false;
                },
                emit(event, ...args) {
                    if (event === "app:init" && args[0] && typeof args[0] === "object") {
                        apps.add(args[0]);
                    }
                    else if (event === "app:unmount" && args[0] && typeof args[0] === "object") {
                        apps.delete(args[0]);
                    }
                    const set = listeners.get(event);
                    if (set) {
                        for (const fn of [...set]) {
                            try {
                                fn(...args);
                            }
                            catch {
                                // ignore listener failure
                            }
                        }
                    }
                },
            };
            try {
                Object.defineProperty(g, "__VUE_DEVTOOLS_GLOBAL_HOOK__", {
                    configurable: true,
                    enumerable: false,
                    writable: true,
                    value: hook,
                });
            }
            catch {
                g.__VUE_DEVTOOLS_GLOBAL_HOOK__ = hook;
            }
        }

        installElementPropertyHook("__vue_app__", val => {
            if (val) {
                captureVueApp(val);
            }
        });

        installElementPropertyHook("_vnode", (val, prevVal) => {
            const prevVNode = prevVal && typeof prevVal === "object"
                ? (prevVal as RawVueVNode)
                : null;
            const nextVNode = val && typeof val === "object"
                ? (val as RawVueVNode)
                : null;

            if (!nextVNode) {
                if (prevVNode) {
                    handleUnmountedVNode(prevVNode);
                }
                return;
            }

            const nextRoot = nextVNode.component;
            if (
                prevVNode?.component
                && nextRoot
                && prevVNode.component === nextRoot
                && nextRoot.appContext
                && capturedStandaloneContexts.has(nextRoot.appContext)
                && (mixinInitialized.has(nextRoot) || attachedPreMixinHooks.has(nextRoot))
            ) {
                return;
            }

            const nextComps = captureStandaloneVNode(nextVNode);
            if (
                prevVNode
                && (!prevVNode.component || prevVNode.component !== nextRoot || prevVNode.component.isUnmounted)
            ) {
                handleUnmountedVNode(prevVNode, new Set(nextComps));
            }
        });
    }

    let vueHooksInstalled = false;

    function scanExistingVueApps(): void {
        if (typeof document === "undefined" || typeof document.querySelectorAll !== "function") {
            return;
        }
        try {
            for (const el of document.querySelectorAll("*")) {
                const maybeApp = (el as unknown as { __vue_app__?: unknown }).__vue_app__;
                if (maybeApp) {
                    captureVueApp(maybeApp);
                }
                if (Object.hasOwn(el, "_vnode")) {
                    const ownVNode = (el as unknown as { _vnode?: unknown })._vnode;
                    Reflect.deleteProperty(el, "_vnode");
                    (el as unknown as { _vnode?: unknown })._vnode = ownVNode;
                }
                else {
                    const maybeVNode = (el as unknown as { _vnode?: RawVueVNode | null })._vnode;
                    if (maybeVNode && typeof maybeVNode === "object") {
                        captureStandaloneVNode(maybeVNode);
                    }
                }
            }
        }
        catch {
            // ignore DOM scan failures in restricted environments
        }
    }

    function ensureVueHooksInstalled(): void {
        if (vueHooksInstalled) {
            return;
        }
        vueHooksInstalled = true;
        installDevtoolsAndElementHooks();
        scanExistingVueApps();
    }

    function extractRawInstanceFromElement(el: Element): RawVueComponentInstance | null {
        const tracked = elementToInstance.get(el);
        if (tracked && !tracked.isUnmounted) {
            return tracked;
        }
        const anyEl = el as unknown as {
            __vueParentComponent?: RawVueComponentInstance;
            __vnode?: RawVueVNode;
            _vnode?: RawVueVNode;
            __vue_app__?: RawVueApp;
        };
        if (anyEl.__vnode?.component && !anyEl.__vnode.component.isUnmounted) {
            return anyEl.__vnode.component;
        }
        if (anyEl._vnode?.component && !anyEl._vnode.component.isUnmounted) {
            return anyEl._vnode.component;
        }
        if (anyEl.__vueParentComponent && !anyEl.__vueParentComponent.isUnmounted) {
            return anyEl.__vueParentComponent;
        }
        if (anyEl.__vue_app__?._instance && !anyEl.__vue_app__._instance.isUnmounted) {
            return anyEl.__vue_app__._instance;
        }
        return null;
    }

    const api: CloverVueApi = {
        onApp(cb: (app: CloverVueApp) => Cleanup | void): Cleanup {
            if (typeof cb !== "function") {
                throw new TypeError("vue.onApp: callback must be a function");
            }
            ensureVueHooksInstalled();
            const sub: AppSubscriber = {
                cb,
                seen: new WeakSet(),
                cleanups: [],
            };
            appSubscribers.add(sub);

            for (const app of capturedApps) {
                if (!sub.seen.has(app)) {
                    sub.seen.add(app);
                    try {
                        const cleanup = cb(wrapVueApp(app));
                        if (typeof cleanup === "function") {
                            sub.cleanups.push(cleanup);
                        }
                    }
                    catch {
                        // isolate callback error
                    }
                }
            }

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                appSubscribers.delete(sub);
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

        onComponent(match: VueComponentMatcher, hooks: VueComponentHooks): Cleanup {
            if (!match || typeof match !== "object") {
                throw new TypeError("vue.onComponent: match must be an object");
            }
            if (!hooks || typeof hooks !== "object") {
                throw new TypeError("vue.onComponent: hooks must be an object");
            }
            ensureVueHooksInstalled();

            const rule: ComponentRule = {
                id: nextRuleId++,
                match,
                hooks,
                mountedCleanups: new Map(),
                mountedNotified: new WeakSet(),
            };
            componentRules.push(rule);

            pruneUnmountedComponents();

            if (hooks.beforeRender) {
                const singleRule = [rule];
                for (const comp of [...liveComponents]) {
                    if (comp.isUnmounted) {
                        liveComponents.delete(comp);
                        continue;
                    }
                    ensureRenderWrapped(comp);
                    if (rescueEmptyComponent(comp, singleRule)) {
                        indexInstanceElements(comp);
                        handleUpdated(comp, dispatchMountedRules(comp, true));
                    }
                }
            }

            if (hooks.mounted) {
                for (const comp of [...liveComponents]) {
                    if (comp.isUnmounted) {
                        liveComponents.delete(comp);
                        continue;
                    }
                    const inst = wrapInstance(comp);
                    if (inst.el) {
                        invokeRuleMounted(rule, comp, inst);
                    }
                }
            }

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                const idx = componentRules.indexOf(rule);
                if (idx >= 0) {
                    componentRules.splice(idx, 1);
                }
                for (const cleanup of [
                    ...rule.mountedCleanups.values(),
                ].toReversed()) {
                    try {
                        cleanup();
                    }
                    catch {
                        // ignore cleanup error
                    }
                }
                rule.mountedCleanups.clear();
            };
        },

        getInstance(
            el: Element | null,
            options?: { closest?: boolean; match?: VueComponentMatcher },
        ): CloverVueInstance | null {
            if (!el) {
                return null;
            }
            const walkDomUp = options?.closest ?? Boolean(options?.match);
            let curEl: Element | null = el;

            while (curEl) {
                const raw = extractRawInstanceFromElement(curEl);
                if (raw) {
                    let curInst: CloverVueInstance | null = wrapInstance(raw);
                    if (!options?.match) {
                        return curInst;
                    }
                    while (curInst) {
                        if (matchesComponent(curInst, options.match)) {
                            return curInst;
                        }
                        curInst = curInst.parent;
                    }
                }
                if (!walkDomUp) {
                    break;
                }
                curEl = curEl.parentElement;
            }
            return null;
        },

        forceUpdate(match: VueComponentMatcher): number {
            ensureVueHooksInstalled();
            pruneUnmountedComponents();
            let count = 0;
            for (const comp of [...liveComponents]) {
                if (comp.isUnmounted) {
                    liveComponents.delete(comp);
                    continue;
                }
                const inst = wrapInstance(comp);
                if (matchesComponent(inst, match, true)) {
                    inst.forceUpdate();
                    count++;
                }
            }
            return count;
        },
    };

    return {
        api,
        prewarm: ensureVueHooksInstalled,
    };
}
