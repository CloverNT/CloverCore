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
    vnode?: RawVueVNode;
    subTree?: RawVueVNode;
    isUnmounted?: boolean;
    update?: () => void;
    render?: (...args: unknown[]) => unknown;
    __cloverntRenderWrapped?: boolean;
}

interface RawVueApp {
    version?: string;
    _container?: Element | null;
    _instance?: RawVueComponentInstance | null;
    _ceVNode?: RawVueVNode | null;
    _context?: {
        mixins?: Array<Record<string, unknown>>;
    };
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
}

interface DevtoolsHook {
    enabled?: boolean;
    apps?: Set<RawVueApp> | RawVueApp[];
    events?: Map<string, Array<(...args: unknown[]) => void>>;
    on: (event: string, fn: (...args: unknown[]) => void) => void;
    once?: (event: string, fn: (...args: unknown[]) => void) => void;
    off?: (event: string, fn: (...args: unknown[]) => void) => void;
    emit: (event: string, ...args: unknown[]) => void;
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

export function createVueHook(): CloverVueApi {
    const capturedApps = new Set<RawVueApp>();
    const wrappedApps = new WeakMap<RawVueApp, CloverVueApp>();
    const appSubscribers = new Set<AppSubscriber>();

    const liveComponents = new Set<RawVueComponentInstance>();
    const wrappedInstances = new WeakMap<RawVueComponentInstance, CloverVueInstance>();
    const elementToInstance = new WeakMap<Element, RawVueComponentInstance>();
    const lifecycleStageSeen = new WeakMap<RawVueComponentInstance, Set<string>>();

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
        const inst = wrapInstance(raw);
        for (const rule of componentRules) {
            if (rule.hooks.mounted && !rule.mountedCleanups.has(raw) && matchesComponent(inst, rule.match)) {
                try {
                    const cleanup = rule.hooks.mounted(inst);
                    if (typeof cleanup === "function") {
                        rule.mountedCleanups.set(raw, cleanup);
                    }
                }
                catch {
                    // isolate hook error
                }
            }
        }
    }

    function handleUpdated(raw: RawVueComponentInstance): void {
        if (componentRules.length === 0) {
            return;
        }
        indexInstanceElements(raw);
        const inst = wrapInstance(raw);
        for (const rule of componentRules) {
            if (rule.hooks.updated && matchesComponent(inst, rule.match)) {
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
                handleBeforeCreate(raw);
            }
        },
        created(this: unknown) {
            const raw = resolveInternalFromThis(this);
            if (raw) {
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

    function walkVNodeSubtree(vnode: RawVueVNode | null | undefined, visited: WeakSet<object>): void {
        if (!vnode || typeof vnode !== "object" || visited.has(vnode)) {
            return;
        }
        visited.add(vnode);
        if (vnode.component) {
            walkComponentTree(vnode.component, visited);
        }
        if (Array.isArray(vnode.children)) {
            for (const child of vnode.children) {
                if (child && typeof child === "object") {
                    walkVNodeSubtree(child as RawVueVNode, visited);
                }
            }
        }
        if (Array.isArray(vnode.dynamicChildren)) {
            for (const dyn of vnode.dynamicChildren) {
                if (dyn && typeof dyn === "object") {
                    walkVNodeSubtree(dyn, visited);
                }
            }
        }
    }

    function walkComponentTree(comp: RawVueComponentInstance | null | undefined, visited = new WeakSet<object>()): void {
        if (!comp || typeof comp !== "object" || visited.has(comp)) {
            return;
        }
        visited.add(comp);
        if (!comp.isUnmounted) {
            handleMounted(comp);
        }
        if (comp.subTree) {
            walkVNodeSubtree(comp.subTree, visited);
        }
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
        }

        const rootInstance = app._instance ?? app._ceVNode?.component;
        if (rootInstance) {
            walkComponentTree(rootInstance);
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
                // Only fire if mixin isn't attached to this component's app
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

        if (typeof Element !== "undefined" && Element.prototype) {
            const existingDesc = Object.getOwnPropertyDescriptor(Element.prototype, "__vue_app__");
            if (!existingDesc || existingDesc.configurable) {
                const appPerElement = new WeakMap<Element, unknown>();
                try {
                    Object.defineProperty(Element.prototype, "__vue_app__", {
                        configurable: true,
                        enumerable: false,
                        get(this: Element): unknown {
                            return existingDesc?.get
                                ? (existingDesc.get as (this: Element) => unknown).call(this)
                                : appPerElement.get(this);
                        },
                        set(this: Element, val: unknown) {
                            if (existingDesc?.set) {
                                existingDesc.set.call(this, val);
                            }
                            else if (val === undefined) {
                                appPerElement.delete(this);
                            }
                            else {
                                appPerElement.set(this, val);
                            }
                            if (val) {
                                captureVueApp(val);
                            }
                        },
                    });
                }
                catch {
                    // ignore non-extensible Element.prototype
                }
            }
        }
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
            __vue_app__?: RawVueApp;
        };
        if (anyEl.__vnode?.component && !anyEl.__vnode.component.isUnmounted) {
            return anyEl.__vnode.component;
        }
        if (anyEl.__vueParentComponent && !anyEl.__vueParentComponent.isUnmounted) {
            return anyEl.__vueParentComponent;
        }
        if (anyEl.__vue_app__?._instance && !anyEl.__vue_app__._instance.isUnmounted) {
            return anyEl.__vue_app__._instance;
        }
        return null;
    }

    return {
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
            };
            componentRules.push(rule);

            pruneUnmountedComponents();

            if (hooks.beforeRender) {
                for (const comp of liveComponents) {
                    ensureRenderWrapped(comp);
                }
            }

            if (hooks.mounted) {
                for (const comp of [...liveComponents]) {
                    if (comp.isUnmounted) {
                        liveComponents.delete(comp);
                        continue;
                    }
                    const inst = wrapInstance(comp);
                    if (inst.el && matchesComponent(inst, match)) {
                        try {
                            const cleanup = hooks.mounted(inst);
                            if (typeof cleanup === "function") {
                                rule.mountedCleanups.set(comp, cleanup);
                            }
                        }
                        catch {
                            // isolate mounted replay error
                        }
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
}
