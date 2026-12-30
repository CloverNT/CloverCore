import type { RendererEntry, RendererPluginUpdateEvent } from "../packages/protocol/src/ipc";
import type { RendererCloverApi } from "../packages/sdk/src/runtime";
import assert from "node:assert/strict";
import fs from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import vm from "node:vm";
import { bundleIife } from "./helpers/build.ts";
import { after, before, test } from "./helpers/node-test.ts";

interface TestEvent {
    type: string;
    target?: unknown;
    [key: string]: unknown;
}

interface TestElement {
    nodeType: number;
    tagName: string;
    id: string;
    className: string;
    textContent: string;
    innerHTML: string;
    media: string;
    dataset: Record<string, unknown>;
    style: Record<string, unknown>;
    attributes: Map<string, string>;
    children: TestElement[];
    parentElement: TestElement | null;
    listeners: Map<string, Set<(ev: TestEvent) => void>>;
    classList: {
        contains: (cls: string) => boolean;
        add: (...tokens: string[]) => void;
        remove: (...tokens: string[]) => void;
        toggle: (cls: string, force?: boolean) => boolean;
    };
    setAttribute: (k: string, v: unknown) => void;
    getAttribute: (k: string) => string | null;
    addEventListener: (type: string, fn: (ev: TestEvent) => void) => void;
    dispatchEvent: (ev: TestEvent) => void;
    append: (...nodes: unknown[]) => void;
    prepend: (...nodes: unknown[]) => void;
    appendChild: (node: TestElement) => TestElement;
    remove: () => void;
    contains: (other: TestElement | null) => boolean;
    matches: (selector: string) => boolean;
    closest: (selector: string) => TestElement | null;
    querySelectorAll: (selector: string) => TestElement[];
    querySelector: (selector: string) => TestElement | null;
}

interface MutationRecordLike {
    addedNodes: TestElement[];
    removedNodes: TestElement[];
}

interface TestIpcBridge {
    log: (scope: string) => { info: () => void; warn: () => void; error: () => void; debug: () => void };
    invoke: (channel: string, ...args: unknown[]) => Promise<unknown>;
    send: (channel: string, ...args: unknown[]) => void;
    on: (channel: string, listener: (...args: unknown[]) => void) => () => void;
}

interface TestLocation {
    origin: string;
    hash: string;
    readonly href: string;
}

interface FakeDocument {
    readyState: string;
    head: TestElement;
    body: TestElement;
    documentElement: TestElement;
    createElement: (tag: string) => TestElement;
    createTextNode: (text: string) => { nodeType: number; textContent: string };
    createElementNS: (ns: string, tag: string) => TestElement;
    querySelectorAll: (sel: string) => TestElement[];
    querySelector: (sel: string) => TestElement | null;
    getElementById: (id: string) => TestElement | null;
    addEventListener: (type: string, fn: (ev: TestEvent) => void) => void;
    removeEventListener: (type: string, fn: (ev: TestEvent) => void) => void;
    dispatchDocEvent: (type: string, ev?: Record<string, unknown>) => void;
}

interface FakeElementCtor {
    new (tagName?: string): TestElement;
}

interface WebpackChunkIds {
    [index: number]: unknown;
}

interface BootResult {
    vue: string;
    banner: string;
    storeReady: boolean;
    vueGetterSource: string;
}

interface ReactionServiceInstance {
    isPositiveSticker: (id: string) => boolean;
    readonly maxCount: number;
}

interface TestModule {
    Xl: () => Record<string, unknown>;
    ReactionService: new () => ReactionServiceInstance;
    [key: string]: unknown;
}

interface VueDevtoolsHook {
    on?: (event: string, fn: (...args: unknown[]) => void) => void;
    emit: (event: string, ...args: unknown[]) => void;
    cleanupBuffer?: (arg: unknown) => boolean;
}

interface VueMixin {
    created: (this: unknown) => void;
    mounted: (this: unknown) => void;
}

interface RawComponent {
    uid: number;
    type: { name: string };
    props: { msgRecord: Record<string, unknown>; limit: number };
    setupState: Record<string, unknown>;
    vnode: { el: unknown };
    subTree: { el: unknown };
    proxy?: { $: RawComponent };
    update: () => void;
    render: () => number;
}

interface SandboxContext {
    clovernt: RendererCloverApi;
    document: FakeDocument;
    location: TestLocation;
    window: SandboxContext;
    self: SandboxContext;
    globalThis: SandboxContext;
    dispatchEvent: (ev: TestEvent) => void;
    addEventListener: (type: string, fn: (ev: TestEvent) => void) => void;
    removeEventListener: (type: string, fn: (ev: TestEvent) => void) => void;
    webpackChunkqq_chat: WebpackChunkIds[];
    __testReq__?: (id: number) => TestModule;
    __bootResult__?: BootResult;
    __VUE_PROD_DEVTOOLS__?: boolean;
    __VUE_DEVTOOLS_GLOBAL_HOOK__?: VueDevtoolsHook;
    __cloverntLoadRendererEntries__?: (entries: RendererEntry[]) => Promise<void>;
    __cloverntApplyRendererUpdate__?: (update: RendererPluginUpdateEvent) => Promise<void>;
    __testEvents: string[];
    __waitErrors: string[];
    __clovernt_ui__?: { host?: unknown };
}

interface DomSandbox {
    ctx: SandboxContext;
    document: FakeDocument;
    location: TestLocation;
    FakeHTMLElement: FakeElementCtor;
    reportedPages: unknown[];
    navigateHash: (nextHash: string) => void;
}

let scratch: string;
let bootstrapSource: string;

before(async () => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-hooks-renderer-"));
    bootstrapSource = await bundleIife({
        entry: join(import.meta.dirname, "..", "packages", "renderer", "src", "runtime", "main-world.ts"),
        target: "chrome128",
    });
});

after(() => fs.rmSync(scratch, { recursive: true, force: true }));

function noopUnsub(): void {
}

function createDomSandbox(
    initialHash = "#/blank",
    windowName = "MainWindow",
    ipcOverrides: Partial<TestIpcBridge> = {},
): DomSandbox {
    const windowListeners = new Map<string, Set<(ev: TestEvent) => void>>();
    const docListeners = new Map<string, Set<(ev: TestEvent) => void>>();
    const mutationCallbacks: Array<(records: MutationRecordLike[]) => void> = [];
    const reportedPages: unknown[] = [];

    class FakeElement {
        nodeType = 1;
        tagName: string;
        id = "";
        className = "";
        textContent = "";
        innerHTML = "";
        media = "";
        dataset: Record<string, unknown> = {};
        style: Record<string, unknown> = {};
        attributes = new Map<string, string>();
        children: FakeElement[] = [];
        parentElement: FakeElement | null = null;
        listeners = new Map<string, Set<(ev: TestEvent) => void>>();
        classList: {
            contains: (cls: string) => boolean;
            add: (...tokens: string[]) => void;
            remove: (...tokens: string[]) => void;
            toggle: (cls: string, force?: boolean) => boolean;
        };

        constructor(tagName = "div") {
            this.tagName = tagName.toUpperCase();
            this.classList = {
                contains: (cls: string) => this.className.split(/\s+/).filter(Boolean).includes(cls),
                add: (...tokens: string[]) => {
                    const set = new Set(this.className.split(/\s+/).filter(Boolean));
                    for (const t of tokens) {
                        set.add(t);
                    }
                    this.className = [...set].join(" ");
                },
                remove: (...tokens: string[]) => {
                    const set = new Set(this.className.split(/\s+/).filter(Boolean));
                    for (const t of tokens) {
                        set.delete(t);
                    }
                    this.className = [...set].join(" ");
                },
                toggle: (cls: string, force?: boolean) => {
                    const has = this.classList.contains(cls);
                    const want = force === undefined
                        ? !has
                        : Boolean(force);
                    if (want) {
                        this.classList.add(cls);
                    }
                    else {
                        this.classList.remove(cls);
                    }
                    return want;
                },
            };
        }

        setAttribute(k: string, v: unknown): void {
            this.attributes.set(k, String(v));
        }

        getAttribute(k: string): string | null {
            return this.attributes.get(k) ?? null;
        }

        addEventListener(type: string, fn: (ev: TestEvent) => void): void {
            if (!this.listeners.has(type)) {
                this.listeners.set(type, new Set());
            }
            this.listeners.get(type)!.add(fn);
        }

        dispatchEvent(ev: TestEvent): void {
            ev.target ??= this;
            for (const fn of this.listeners.get(ev.type) ?? []) {
                fn(ev);
            }
        }

        append(...nodes: unknown[]): void {
            for (const n of nodes) {
                if (n === null || n === undefined || typeof n !== "object") {
                    continue;
                }
                const el = n as FakeElement;
                el.parentElement = this;
                this.children.push(el);
                for (const cb of mutationCallbacks) {
                    cb([
                        {
                            addedNodes: [el],
                            removedNodes: [],
                        },
                    ]);
                }
            }
        }

        prepend(...nodes: unknown[]): void {
            for (const n of nodes) {
                if (n === null || n === undefined || typeof n !== "object") {
                    continue;
                }
                const el = n as FakeElement;
                el.parentElement = this;
                this.children.unshift(el);
            }
        }

        appendChild(node: FakeElement): FakeElement {
            this.append(node);
            return node;
        }

        remove(): void {
            if (this.parentElement === null) {
                return;
            }
            const idx = this.parentElement.children.indexOf(this);
            if (idx >= 0) {
                this.parentElement.children.splice(idx, 1);
            }
            this.parentElement = null;
            for (const cb of mutationCallbacks) {
                cb([
                    {
                        addedNodes: [],
                        removedNodes: [this],
                    },
                ]);
            }
        }

        contains(other: FakeElement | null): boolean {
            let cur = other;
            while (cur !== null) {
                if (cur === this) {
                    return true;
                }
                cur = cur.parentElement;
            }
            return false;
        }

        matches(selector: string): boolean {
            return selector.split(",").some(rawPart => {
                const s = rawPart.trim();
                if (s === "") {
                    return false;
                }
                if (s === "*") {
                    return true;
                }
                if (s.startsWith(".")) {
                    return this.classList.contains(s.slice(1));
                }
                if (s.startsWith("#")) {
                    return this.id === s.slice(1);
                }
                return this.tagName.toLowerCase() === s.toLowerCase();
            });
        }

        closest(selector: string): FakeElement | null {
            if (this.matches(selector)) {
                return this;
            }
            return this.parentElement?.closest(selector) ?? null;
        }

        querySelectorAll(selector: string): FakeElement[] {
            const out: FakeElement[] = [];
            const visit = (node: FakeElement): void => {
                for (const child of node.children) {
                    if (child.matches(selector)) {
                        out.push(child);
                    }
                    visit(child);
                }
            };
            visit(this);
            return out;
        }

        querySelector(selector: string): FakeElement | null {
            return this.querySelectorAll(selector)[0] ?? null;
        }
    }

    class FakeHTMLElement extends FakeElement {}

    class FakeMutationObserver {
        cb: (records: MutationRecordLike[]) => void;

        constructor(cb: (records: MutationRecordLike[]) => void) {
            this.cb = cb;
        }

        observe(): void {
            if (!mutationCallbacks.includes(this.cb)) {
                mutationCallbacks.push(this.cb);
            }
        }

        disconnect(): void {
            const idx = mutationCallbacks.indexOf(this.cb);
            if (idx >= 0) {
                mutationCallbacks.splice(idx, 1);
            }
        }
    }

    const head = new FakeHTMLElement("head");
    const body = new FakeHTMLElement("body");
    const documentElement = new FakeHTMLElement("html");
    documentElement.children.push(head, body);
    head.parentElement = documentElement;
    body.parentElement = documentElement;

    const location: TestLocation = {
        origin: "app://.",
        hash: initialHash,
        get href() {
            return `app://./index.html${this.hash}`;
        },
    };

    const document: FakeDocument = {
        readyState: "complete",
        head,
        body,
        documentElement,
        createElement: (tag: string) => new FakeHTMLElement(tag),
        createTextNode: (text: string) => ({ nodeType: 3, textContent: text }),
        createElementNS: (_ns: string, tag: string) => new FakeElement(tag),
        querySelectorAll: (sel: string) => documentElement.querySelectorAll(sel),
        querySelector: (sel: string) => documentElement.querySelector(sel),
        getElementById: (id: string) => documentElement.querySelectorAll(`#${id}`)[0] ?? null,
        addEventListener(type: string, fn: (ev: TestEvent) => void) {
            if (!docListeners.has(type)) {
                docListeners.set(type, new Set());
            }
            docListeners.get(type)!.add(fn);
        },
        removeEventListener(type: string, fn: (ev: TestEvent) => void) {
            docListeners.get(type)?.delete(fn);
        },
        dispatchDocEvent(type: string, ev: Record<string, unknown> = {}) {
            for (const fn of docListeners.get(type) ?? []) {
                fn({ type, ...ev });
            }
        },
    };

    const ctx = vm.createContext({
        console,
        setTimeout,
        clearTimeout,
        Promise,
        Symbol,
        Map,
        Set,
        WeakMap,
        WeakSet,
        Error,
        TypeError,
        RegExp,
        Object,
        Array,
        Reflect,
        Element: FakeElement,
        HTMLElement: FakeHTMLElement,
        Node: FakeElement,
        MutationObserver: FakeMutationObserver,
        MouseEvent: class MouseEvent {
            type: string;
            bubbles: boolean;

            constructor(type: string, opts: { bubbles?: boolean } = {}) {
                this.type = type;
                this.bubbles = Boolean(opts.bubbles);
            }
        },
        CustomEvent: class CustomEvent {
            type: string;

            constructor(type: string) {
                this.type = type;
            }
        },
        localStorage: {
            getItem: () => null,
            setItem() {},
            removeItem() {},
        },
        meta: windowName === ""
            ? undefined
            : { windowName },
        location,
        history: {
            pushState(_state: unknown, _title: unknown, url: string) {
                const idx = String(url).indexOf("#");
                if (idx >= 0) {
                    location.hash = String(url).slice(idx);
                }
            },
            replaceState(_state: unknown, _title: unknown, url: string) {
                const idx = String(url).indexOf("#");
                if (idx >= 0) {
                    location.hash = String(url).slice(idx);
                }
            },
        },
        document,
        addEventListener(type: string, fn: (ev: TestEvent) => void) {
            if (!windowListeners.has(type)) {
                windowListeners.set(type, new Set());
            }
            windowListeners.get(type)!.add(fn);
        },
        removeEventListener(type: string, fn: (ev: TestEvent) => void) {
            windowListeners.get(type)?.delete(fn);
        },
        dispatchEvent(ev: TestEvent) {
            for (const fn of windowListeners.get(ev.type) ?? []) {
                fn(ev);
            }
        },

        __clovernt_ipc__: {
            log: () => ({
                info() {},
                warn() {},
                error() {},
                debug() {},
            }),
            invoke: async (ch: string, payload: unknown) => {
                if (ch === "clovernt:page:report-info") {
                    reportedPages.push(payload);
                }
            },
            send() {},
            on: () => noopUnsub,
            ...ipcOverrides,
        },
    }) as unknown as SandboxContext;
    ctx.window = ctx;
    ctx.self = ctx;
    ctx.globalThis = ctx;

    vm.runInContext(bootstrapSource, ctx);

    return {
        ctx,
        document,
        location,
        FakeHTMLElement,
        reportedPages,
        navigateHash(nextHash: string) {
            location.hash = nextHash;
            ctx.dispatchEvent({ type: "hashchange" });
        },
    };
}

void test("page.whenReady skips /blank and page.onRouteChange runs effect exit cleanups", async () => {
    const env = createDomSandbox("#/blank", "");
    const { page } = env.ctx.clovernt;

    assert.equal(page.info().route, "/blank");

    let readyResolved = false;
    const readyPromise = page.whenReady().then(info => {
        readyResolved = true;
        return info;
    });

    await Promise.resolve();
    assert.equal(readyResolved, false, "still waiting while on /blank");

    const transitions: string[] = [];
    const offRoute = page.onRouteChange(info => {
        transitions.push(`enter:${info.route}`);
        return () => transitions.push(`exit:${info.route}`);
    });

    env.navigateHash("#/main/message");
    const readyInfo = await readyPromise;
    assert.equal(readyInfo.route, "/main/message");
    assert.equal(readyInfo.kind, "main");

    env.navigateHash("#/setting/common");
    assert.deepEqual(transitions, [
        "enter:/blank",
        "exit:/blank",
        "enter:/main/message",
        "exit:/main/message",
        "enter:/setting/common",
    ]);

    offRoute();
    assert.equal(transitions.at(-1), "exit:/setting/common");
});

void test("dom.observe and dom.injectStyle support lifecycle cleanup and route-scoped styles", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { dom } = env.ctx.clovernt;

    const events: string[] = [];
    const offObserve = dom.observe(".chat-bubble", el => {
        events.push(`mount:${el.id}`);
        return () => events.push(`unmount:${el.id}`);
    });

    const b1 = new env.FakeHTMLElement("div");
    b1.id = "b1";
    b1.className = "chat-bubble";
    env.document.body.append(b1);
    assert.deepEqual(events, ["mount:b1"]);

    b1.remove();
    assert.deepEqual(events, ["mount:b1", "unmount:b1"]);

    const style = dom.injectStyle(".demo { color: red; }", {
        id: "demo",
        routes: "/main",
    });
    assert.equal(style.element!.media, "");

    env.navigateHash("#/setting");
    assert.equal(style.element!.media, "not all", "disabled outside /main");

    env.navigateHash("#/main/contact");
    assert.equal(style.element!.media, "", "re-enabled on /main subroute");

    style.update(".demo { color: blue; }");
    assert.equal(style.element!.textContent, ".demo { color: blue; }");

    style();
    assert.equal(style.element, null);
    offObserve();
});

void test("webpack & stores probe captures modules at Frame 0 and supports out-of-order multi-plugin patchExport & patchProto", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { webpack, stores } = env.ctx.clovernt;

    vm.runInContext(`
        (function () {
            const modules = {};
            const cache = {};
            function req(id) {
                if (cache[id]) return cache[id].exports;
                const mod = cache[id] = { id, loaded: false, exports: {} };
                modules[id].call(mod.exports, mod, mod.exports, req);
                mod.loaded = true;
                return mod.exports;
            }
            req.m = modules;
            req.c = cache;
            req.o = (obj, prop) => Object.prototype.hasOwnProperty.call(obj, prop);
            req.d = (exports, def) => {
                for (const key in def) {
                    if (req.o(def, key) && !req.o(exports, key)) {
                        Object.defineProperty(exports, key, { enumerable: true, get: def[key] });
                    }
                }
            };

            const arr = self.webpackChunkqq_chat = self.webpackChunkqq_chat || [];
            function installChunk(chunk) {
                const [, moreModules, runtime] = chunk;
                for (const id in moreModules) {
                    if (req.o(moreModules, id)) modules[id] = moreModules[id];
                }
                if (runtime) runtime(req);
            }
            arr.forEach(installChunk);
            const origPush = arr.push.bind(arr);
            arr.push = function (...chunks) {
                for (const c of chunks) installChunk(c);
                return origPush(...chunks);
            };

            arr.push([[101], {
                95739: (module, exports, __webpack_require__) => {
                    const EMOJI_MAP = { 1: { emojiId: "1", isHide: true } };
                    function getReactionConfig() {
                        return { faceIdList: ["1", "2"] };
                    }
                    __webpack_require__.d(exports, {
                        EMOJI_MAP: () => EMOJI_MAP,
                        Xl: () => getReactionConfig,
                    });
                },
                72389: (module, exports, __webpack_require__) => {
                    class ReactionService {
                        isPositiveSticker(id) {
                            return id === "1";
                        }
                        get maxCount() {
                            return 20;
                        }
                    }
                    class StickerStore {
                        constructor() {
                            this.stickers = [1, 2, 3];
                        }
                        refreshStickers() {
                            return this.stickers.length;
                        }
                    }
                    const stickerStore = new StickerStore();
                    __webpack_require__.d(exports, {
                        ReactionService: () => ReactionService,
                        stickerStore: () => stickerStore,
                    });
                },
            }]);

            window.__testReq__ = req;
        })();
    `, env.ctx);

    assert.equal(
        env.ctx.webpackChunkqq_chat.some(c => {
            const ids = c[0] as unknown[] | undefined;
            return typeof ids?.[0] === "symbol";
        }),
        false,
        "synthetic probe chunk is spliced back out so QQ freeCode() stays safe",
    );

    const offExpA = webpack.patchExport(
        {
            code: ["faceIdList"],
        },
        val => {
            if (typeof val !== "function") {
                return;
            }
            const read = val as () => Record<string, unknown>;
            return () => ({
                ...read(),
                faceIdList: [],
            });
        },
    );
    const offExpB = webpack.patchExport(
        {
            code: ["faceIdList"],
        },
        val => {
            if (typeof val !== "function") {
                return;
            }
            const read = val as () => Record<string, unknown>;
            return () => ({
                ...read(),
                extraB: true,
            });
        },
    );

    const mod95739 = env.ctx.__testReq__!(95739);
    const mod72389 = env.ctx.__testReq__!(72389);
    const svc = new mod72389.ReactionService();

    assert.deepEqual(structuredClone(mod95739.Xl()), { faceIdList: [], extraB: true });
    offExpA();
    assert.deepEqual(structuredClone(mod95739.Xl()), {
        faceIdList: ["1", "2"],
        extraB: true,
    });
    offExpB();
    assert.deepEqual(structuredClone(mod95739.Xl()), {
        faceIdList: ["1", "2"],
    });

    const offProto1 = webpack.patchProto<unknown, [string], boolean>(
        {
            proto: ["isPositiveSticker"],
        },
        "isPositiveSticker",
        orig => function(this: unknown, id: string) {
            return id === "999" || orig.call(this, id);
        },
    );
    const offProto2 = webpack.patchProto<unknown, [string], boolean>(
        {
            proto: ["isPositiveSticker"],
        },
        "isPositiveSticker",
        orig => function(this: unknown, id: string) {
            return id === "888" || orig.call(this, id);
        },
    );
    const offGetter = webpack.patchProto<unknown, [], number>(
        {
            proto: ["isPositiveSticker"],
        },
        "maxCount",
        {
            get: orig => function(this: unknown) {
                return orig.call(this) + 80;
            },
        },
    );

    assert.equal(svc.isPositiveSticker("999"), true);
    assert.equal(svc.isPositiveSticker("888"), true);
    assert.equal(svc.maxCount, 100);

    offProto1();
    assert.equal(svc.isPositiveSticker("999"), false);
    assert.equal(svc.isPositiveSticker("888"), true);

    offProto2();
    offGetter();
    assert.equal(svc.isPositiveSticker("888"), false);
    assert.equal(svc.isPositiveSticker("1"), true);
    assert.equal(svc.maxCount, 20);

    const store = stores.get<{ refreshStickers: () => number }>("StickerStore");
    assert.ok(store);
    assert.equal(store.refreshStickers(), 3);
});

void test("webpack hook preserves all pre-pushed vendor chunks during QQNT Webpack 5 forEach + deferred entry boot", () => {
    const env = createDomSandbox("", "");
    const { page, webpack, stores } = env.ctx.clovernt;

    assert.equal(page.info().route, "");

    const offPatch = webpack.patchExport(
        {
            label: "preboot-login-patch",
            code: ["LOGIN_BANNER_TEXT"],
        },
        val => {
            if (typeof val !== "function") {
                return;
            }
            const read = val as () => string;
            return () => `${read()}-patched`;
        },
    );

    vm.runInContext(`
        (self.webpackChunkqq_chat = self.webpackChunkqq_chat || []).push([[36411], {
            97695: (module, exports, req) => {
                function createVueApp() { return "vue-ok"; }
                req.d(exports, { createApp: () => createVueApp });
            },
        }]);
        (self.webpackChunkqq_chat = self.webpackChunkqq_chat || []).push([[87553], {
            10200: (module, exports, req) => {
                const LOGIN_BANNER_TEXT = "qq-login";
                req.d(exports, { getBanner: () => () => LOGIN_BANNER_TEXT });
            },
        }]);
    `, env.ctx);

    vm.runInContext(`
        (function () {
            const inlineModules = {
                96762: (module, exports, req) => {
                    class LoginStore {
                        getReady() { return true; }
                    }
                    const loginStore = new LoginStore();
                    req.d(exports, { loginStore: () => loginStore });
                },
                51792: (module, exports, req) => {
                    const vue = req(97695);
                    const banner = req(10200);
                    const st = req(96762);
                    window.__bootResult__ = {
                        vue: vue.createApp(),
                        banner: banner.getBanner(),
                        storeReady: st.loginStore.getReady(),
                        vueGetterSource: Object.getOwnPropertyDescriptor(vue, "createApp").get.toString(),
                    };
                },
            };
            const cache = {};
            function d(id) {
                if (cache[id]) return cache[id].exports;
                const mod = cache[id] = { id, loaded: false, exports: {} };
                inlineModules[id].call(mod.exports, mod, mod.exports, d);
                mod.loaded = true;
                return mod.exports;
            }
            d.m = inlineModules;
            d.o = (obj, prop) => Object.prototype.hasOwnProperty.call(obj, prop);
            d.d = (exports, def) => {
                for (const key in def) {
                    if (d.o(def, key) && !d.o(exports, key)) {
                        Object.defineProperty(exports, key, { enumerable: true, get: def[key] });
                    }
                }
            };
            const deferred = [];
            d.O = (result, chunkIds, fn, priority) => {
                if (!chunkIds) {
                    let minPriority = Infinity;
                    for (let i = 0; i < deferred.length; i++) {
                        let [ids, cb, prio] = deferred[i];
                        let fulfilled = true;
                        for (let j = 0; j < ids.length; j++) {
                            if ((priority & false || minPriority >= prio) && Object.keys(d.O).every(k => d.O[k](ids[j]))) {
                                ids.splice(j--, 1);
                            } else {
                                fulfilled = false;
                                if (prio < minPriority) minPriority = prio;
                            }
                        }
                        if (fulfilled) {
                            deferred.splice(i--, 1);
                            const r = cb();
                            if (r !== undefined) result = r;
                        }
                    }
                    return result;
                }
                priority = priority || 0;
                let i = deferred.length;
                for (; i > 0 && deferred[i - 1][2] > priority; i--) deferred[i] = deferred[i - 1];
                deferred[i] = [chunkIds, fn, priority];
            };

            const installedChunks = { 17526: 0 };
            d.O.j = chunkId => installedChunks[chunkId] === 0;
            const webpackJsonpCallback = (parentChunkLoadingFunction, data) => {
                const [chunkIds, moreModules, runtime] = data;
                let result;
                if (chunkIds.some(id => installedChunks[id] !== 0)) {
                    for (const moduleId in moreModules) {
                        if (d.o(moreModules, moduleId)) d.m[moduleId] = moreModules[moduleId];
                    }
                    if (runtime) result = runtime(d);
                }
                if (parentChunkLoadingFunction) parentChunkLoadingFunction(data);
                for (let i = 0; i < chunkIds.length; i++) {
                    installedChunks[chunkIds[i]] = 0;
                }
                return d.O(result);
            };

            const chunkLoadingGlobal = self.webpackChunkqq_chat = self.webpackChunkqq_chat || [];
            chunkLoadingGlobal.forEach(webpackJsonpCallback.bind(null, 0));
            chunkLoadingGlobal.push = webpackJsonpCallback.bind(null, chunkLoadingGlobal.push.bind(chunkLoadingGlobal));

            let startup = d.O(undefined, [36411, 87553], () => d(51792));
            startup = d.O(startup);
        })();
    `, env.ctx);

    assert.ok(env.ctx.__bootResult__, "deferred entry chunk 51792 must execute without skipping chunk 36411");
    assert.equal(env.ctx.__bootResult__.vue, "vue-ok");
    assert.equal(env.ctx.__bootResult__.banner, "qq-login-patched");
    assert.equal(env.ctx.__bootResult__.storeReady, true);
    assert.ok(
        env.ctx.__bootResult__.vueGetterSource.includes("createVueApp"),
        "unmatched modules keep their raw zero-overhead Webpack getter",
    );
    assert.equal(
        env.ctx.webpackChunkqq_chat.some(c => {
            const ids = c[0] as unknown[] | undefined;
            return String(ids?.[0]).startsWith("__clovernt_probe_");
        }),
        false,
        "probe tuple is removed from webpackChunkqq_chat after capture",
    );
    assert.equal(stores.get<{ getReady: () => boolean }>("LoginStore")?.getReady(), true, "inline entry module 96762 was wrapped before d(51792) ran");

    offPatch();
});

void test("vue probe activates lazily on first subscription and tracks component lifecycle, beforeRender, getInstance, and plugin hot-unload", async () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { vue, chat } = env.ctx.clovernt;
    const readDevtools = (): { enabled?: boolean; hook?: VueDevtoolsHook } => ({
        enabled: env.ctx.__VUE_PROD_DEVTOOLS__,
        hook: env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__,
    });
    assert.equal(readDevtools().enabled, undefined, "vue devtools hook stays unmounted with zero subscribers");
    assert.equal(readDevtools().hook, undefined);
    assert.equal(Object.getOwnPropertyDescriptor(env.ctx, "webpackChunkqq_chat"), undefined, "webpack chunk trap stays unmounted with zero subscribers");

    const hookLog: string[] = [];
    const offVue = vue.onComponent(
        {
            name: "ReactionPanel",
            props: ["msgRecord"],
        },
        {
            beforeRender(inst) {
                inst.props.limit = 99;
                hookLog.push("beforeRender");
            },
            mounted(inst) {
                hookLog.push(`mounted:${inst.uid}`);
                return () => hookLog.push(`cleanup:${inst.uid}`);
            },
            unmounted(inst) {
                hookLog.push(`unmounted:${inst.uid}`);
            },
        },
    );

    const afterSubscribe = readDevtools();
    assert.equal(afterSubscribe.enabled, true);
    assert.equal(typeof afterSubscribe.hook?.emit, "function");

    const mixins: VueMixin[] = [];
    const fakeApp = {
        version: "3.4.21",
        _context: { mixins },
        mixin(m: VueMixin) {
            mixins.push(m);
        },
        provide() {},
    };
    afterSubscribe.hook!.emit("app:init", fakeApp, "3.4.21");
    assert.equal(mixins.length, 1, "CloverCore global mixin installed once");

    const msgEl = new env.FakeHTMLElement("div");
    msgEl.className = "message-container message-container--self";
    const contentEl = new env.FakeHTMLElement("div");
    contentEl.className = "message-content__wrapper";
    msgEl.append(contentEl);

    let updatedCount = 0;
    let renderCalls = 0;
    const rawComp: RawComponent = {
        uid: 42,
        type: { name: "ReactionPanel" },
        props: {
            msgRecord: { msgId: "10086", peerUid: "u_1", elements: [] },
            limit: 5,
        },
        setupState: {

            qq_container__vue_class_name: "ReactionPanel",
        },
        vnode: { el: msgEl },
        subTree: { el: msgEl },
        update() {
            updatedCount++;
            this.render();
        },
        render() {
            renderCalls++;
            return this.props.limit;
        },
    };
    const vmProxy = { $: rawComp };
    rawComp.proxy = vmProxy;

    mixins[0].created.call(vmProxy);
    mixins[0].mounted.call(vmProxy);
    env.document.body.append(msgEl);

    assert.deepEqual(hookLog, ["mounted:42"]);
    assert.equal(vue.getInstance(contentEl as unknown as Element, { closest: true })?.name, "ReactionPanel");
    assert.equal(chat.getMessage(contentEl as unknown as Element)?.msgId, "10086");

    assert.equal(vue.forceUpdate({ name: "ReactionPanel" }), 1);
    assert.equal(updatedCount, 1);
    assert.equal(renderCalls, 1);
    assert.equal(rawComp.props.limit, 99);

    offVue();
    assert.ok(hookLog.includes("cleanup:42"), "rule removal runs mounted cleanup immediately");

    await env.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "TempPlugin",
            mode: "script",
            epoch: 1,
            source: "window.clovernt.dom.injectStyle('.temp { opacity: 0.5; }', { id: 'temp-plug' });",
        },
    ]);
    assert.ok(env.document.getElementById("clovernt-style-temp-plug"), "plugin style mounted");

    await env.ctx.__cloverntApplyRendererUpdate__!({ action: "unload", name: "TempPlugin" });
    assert.equal(
        env.document.getElementById("clovernt-style-temp-plug"),
        null,
        "plugin hot-unload automatically disposed tracked dom.injectStyle handle",
    );
});

void test("hot-unload cleans up bridge/runtime/fonts/ui listeners, aborts waitFor, and serializes reload", async () => {
    const ipcListeners = new Map<string, Set<(...args: unknown[]) => void>>();
    const unsubscribedBridgeIds: number[] = [];
    let nextBridgeSubId = 100;

    const env = createDomSandbox("#/main/message", "MainWindow", {
        invoke: async (channel: string, ...args: unknown[]) => {
            if (channel === "clovernt:bridge:subscribe") {
                return ++nextBridgeSubId;
            }
            if (channel === "clovernt:bridge:unsubscribe") {
                unsubscribedBridgeIds.push(args[0] as number);
                return true;
            }
        },
        on: (channel: string, listener: (...args: unknown[]) => void) => {
            if (!ipcListeners.has(channel)) {
                ipcListeners.set(channel, new Set());
            }
            ipcListeners.get(channel)!.add(listener);
            return () => {
                ipcListeners.get(channel)?.delete(listener);
            };
        },
    });

    const events: string[] = [];
    env.ctx.__testEvents = events;
    env.ctx.__waitErrors = [];

    await env.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "HotPlugin",
            mode: "script",
            epoch: 1,
            source: `
                const unsubPlugins = clovernt.runtime.onPluginsChange(() => window.__testEvents.push("plugins"));
                const unsubFonts = clovernt.fonts.onChange(() => window.__testEvents.push("fonts"));
                const unsubPages = clovernt.ui.onSettingsPagesChange(() => window.__testEvents.push("pages"));
                clovernt.ui.setHost({ open: target => window.__testEvents.push("host:" + target) });
                void clovernt.bridge.plugin("HotPlugin").subscribe("ticks", () => window.__testEvents.push("bridge"));
                void clovernt.webpack.waitFor({ props: ["__never_loaded_export__"] }).catch(err => {
                    window.__waitErrors.push("webpack:" + err.message);
                });
                void clovernt.stores.waitFor("__NeverLoadedStore__").catch(err => {
                    window.__waitErrors.push("stores:" + err.message);
                });
                return async () => {
                    await new Promise(resolve => setTimeout(resolve, 15));
                    window.__testEvents.push("cleanup:v1");
                    void unsubPlugins;
                    void unsubFonts;
                    void unsubPages;
                };
            `,
        },
    ]);

    await new Promise<void>(resolve => {
        setTimeout(resolve, 5);
    });

    const unloadPromise = env.ctx.__cloverntApplyRendererUpdate__!({ action: "unload", name: "HotPlugin" });
    const reloadPromise = env.ctx.__cloverntApplyRendererUpdate__!({
        action: "load",
        entry: {
            name: "HotPlugin",
            mode: "script",
            epoch: 2,
            source: `window.__testEvents.push("load:v2");`,
        },
    });
    await Promise.all([unloadPromise, reloadPromise]);

    assert.deepEqual(events, ["cleanup:v1", "load:v2"], "async unload completes before next load starts");
    assert.deepEqual(unsubscribedBridgeIds, [101], "bridge subscription is automatically unsubscribed on unload");
    assert.equal(ipcListeners.get("clovernt:ui:plugins-changed")?.size ?? 0, 0, "runtime.onPluginsChange detached");
    assert.equal(ipcListeners.get("clovernt:ui:fonts-changed")?.size ?? 0, 0, "fonts.onChange detached");
    assert.equal(env.ctx.__clovernt_ui__?.host, undefined, "ui.setHost restored when owning plugin unloads");
    assert.ok(env.ctx.__waitErrors.some(msg => msg.startsWith("webpack:")), "webpack.waitFor aborted on unload");
    assert.ok(env.ctx.__waitErrors.some(msg => msg.startsWith("stores:")), "stores.waitFor aborted on unload");

    const prevCount = events.length;
    const unregister = env.ctx.clovernt.ui.registerSettingsPage({
        id: "probe",
        title: "Probe",
        render: () => new env.FakeHTMLElement("div") as unknown as HTMLElement,
    });
    unregister();
    assert.equal(events.length, prevCount, "ui.onSettingsPagesChange listener detached on unload");
});

void test("chat.registerMenu consumes context target one-shot and does not leak into subsequent left-click popup menus or avatar menus", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { chat } = env.ctx.clovernt;

    const msgEl = new env.FakeHTMLElement("div");
    msgEl.className = "message-container";
    const avatarEl = new env.FakeHTMLElement("span");
    avatarEl.className = "avatar-span";
    const bubbleEl = new env.FakeHTMLElement("div");
    bubbleEl.className = "msg-content-container";
    msgEl.append(avatarEl);
    msgEl.append(bubbleEl);
    env.document.body.append(msgEl);

    const hamburgerBtn = new env.FakeHTMLElement("button");
    hamburgerBtn.className = "sidebar-more-btn";
    env.document.body.append(hamburgerBtn);

    const offMsgMenu = chat.registerMenu("message", () => ({
        id: "test:copy-recall",
        label: "复制撤回信息",
        onClick() {},
    }));
    const offAvatarMenu = chat.registerMenu("avatar", () => ({
        id: "test:avatar-action",
        label: "查看头像",
        onClick() {},
    }));

    env.document.dispatchDocEvent("contextmenu", { target: bubbleEl, button: 2 });
    const msgMenuEl = new env.FakeHTMLElement("div");
    msgMenuEl.className = "q-context-menu aio-right-click-menu";
    env.document.body.append(msgMenuEl);
    assert.equal(msgMenuEl.children.length, 1, "message right-click menu receives message item");
    assert.equal(msgMenuEl.children[0].dataset.cloverntMenuItem, "test:copy-recall");
    msgMenuEl.remove();

    env.document.dispatchDocEvent("mousedown", { target: hamburgerBtn, button: 0 });
    const hamburgerMenuEl = new env.FakeHTMLElement("div");
    hamburgerMenuEl.className = "q-context-menu";
    env.document.body.append(hamburgerMenuEl);
    assert.equal(hamburgerMenuEl.children.length, 0, "left-click hamburger menu must not inherit stale message menu items");
    hamburgerMenuEl.remove();

    env.document.dispatchDocEvent("contextmenu", { target: bubbleEl, button: 2 });
    env.document.dispatchDocEvent("pointerdown", { target: hamburgerBtn, button: 0 });
    const hamburgerMenuEl2 = new env.FakeHTMLElement("div");
    hamburgerMenuEl2.className = "q-context-menu";
    env.document.body.append(hamburgerMenuEl2);
    assert.equal(hamburgerMenuEl2.children.length, 0, "unconsumed context target cleared on left-click before popup opens");
    hamburgerMenuEl2.remove();

    env.document.dispatchDocEvent("contextmenu", { target: avatarEl, button: 2 });
    const avatarMenuEl = new env.FakeHTMLElement("div");
    avatarMenuEl.className = "q-context-menu buddy-avatar-context-menu";
    env.document.body.append(avatarMenuEl);
    assert.equal(avatarMenuEl.children.length, 1, "avatar right-click triggers avatar scope only, not parent message scope");
    assert.equal(avatarMenuEl.children[0].dataset.cloverntMenuItem, "test:avatar-action");
    avatarMenuEl.remove();

    offMsgMenu();
    offAvatarMenu();
});

void test("manually disposed tracked cleanups do not accumulate or re-run on unload, while preserving style handles", async () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const events: string[] = [];
    env.ctx.__testEvents = events;

    await env.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "ChurnPlugin",
            mode: "script",
            epoch: 1,
            source: `
                const style = clovernt.dom.injectStyle(".a { color: red; }", { id: "churn-style" });
                window.__testEvents.push("mounted:" + Boolean(style.element));
                style.update(".a { color: blue; }");
                window.__testEvents.push("updated:" + (style.element ? style.element.textContent : ""));
                style();
                style.update(".a { color: green; }");
                window.__testEvents.push("after-dispose:" + Boolean(style.element));

                const offObs = clovernt.dom.observe(".churn-item", () => {
                    return () => window.__testEvents.push("obs-leave");
                });
                offObs();

                let rawCleanupCalls = 0;
                const offRaw = clovernt.on("custom:tick", () => {});
                offRaw();
                const cancelUnload = clovernt.onUnload(() => {
                    rawCleanupCalls++;
                    window.__testEvents.push("manual-unload:" + rawCleanupCalls);
                });
                cancelUnload();
                window.__testEvents.push("done-init");
            `,
        },
    ]);

    assert.equal(env.document.getElementById("clovernt-style-churn-style"), null, "style removed on manual dispose");
    assert.deepEqual(events, [
        "mounted:true",
        "updated:.a { color: blue; }",
        "after-dispose:false",
        "done-init",
    ]);

    await env.ctx.__cloverntApplyRendererUpdate__!({ action: "unload", name: "ChurnPlugin" });
    assert.deepEqual(events, [
        "mounted:true",
        "updated:.a { color: blue; }",
        "after-dispose:false",
        "done-init",
    ], "already-disposed handles and cancelled onUnload callbacks do not re-run on unload");
});

void test("dom.observe leaves elements moved outside a custom root and vue prunes unmounted components on app:unmount", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { dom, vue } = env.ctx.clovernt;

    const customRoot = new env.FakeHTMLElement("section");
    const otherHost = new env.FakeHTMLElement("section");
    env.document.body.append(customRoot);
    env.document.body.append(otherHost);

    const log: string[] = [];
    const offObs = dom.observe(
        ".scoped-node",
        el => {
            log.push(`enter:${el.id}`);
            return () => log.push(`leave:${el.id}`);
        },
        { root: customRoot as unknown as ParentNode },
    );

    const node = new env.FakeHTMLElement("div");
    node.id = "n1";
    node.className = "scoped-node";
    customRoot.append(node);
    assert.deepEqual(log, ["enter:n1"]);

    node.remove();
    otherHost.append(node);
    assert.deepEqual(log, ["enter:n1", "leave:n1"], "moving node outside custom root invokes cleanup");
    offObs();

    const vueEvents: string[] = [];
    const offApp = vue.onApp(() => () => {
        vueEvents.push("app-cleanup");
    });
    const offVue = vue.onComponent(
        { name: "OrphanComp" },
        {
            mounted(inst) {
                vueEvents.push(`mounted:${inst.uid}`);
                return () => vueEvents.push(`cleanup:${inst.uid}`);
            },
        },
    );

    const fakeCompEl = new env.FakeHTMLElement("div");
    env.document.body.append(fakeCompEl);
    const orphanComp = {
        uid: 99,
        type: { name: "OrphanComp" },
        props: {},
        setupState: {},
        vnode: { el: fakeCompEl },
        subTree: { el: fakeCompEl },
        isUnmounted: false,
    };
    const fakeApp = {
        version: "3.4.21",
        _instance: orphanComp,
        mixin() {},
        provide() {},
    };
    env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__!.emit("app:init", fakeApp, "3.4.21");
    assert.deepEqual(vueEvents, ["mounted:99"]);

    // Simulate unmount where mixin unmounted hook did not fire (pre-existing walked component).
    orphanComp.isUnmounted = true;
    env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__!.emit("app:unmount", fakeApp);
    assert.deepEqual(
        vueEvents,
        ["mounted:99", "app-cleanup", "cleanup:99"],
        "app:unmount runs app cleanups, prunes unmounted components, and runs mounted cleanups",
    );
    assert.equal(vue.forceUpdate({ name: "OrphanComp" }), 0);

    offVue();
    offApp();
});

void test("vue hook captures standalone Vue.render (_vnode) trees even when devtools component:added fires first, resets optionsCache, wires u/um hooks, and handles root swap / own _vnode / deactivated guards", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { vue } = env.ctx.clovernt;

    const events: string[] = [];
    let selectorForceUpdates = 0;
    const offDisplay = vue.onComponent(
        {
            props: ["reactionData"],
        },
        {
            beforeRender(inst) {
                const proxy = inst.proxy as { qqfaceData?: { path: string } | null } | null;
                if (proxy && !proxy.qqfaceData) {
                    proxy.qqfaceData = { path: "㊗️" };
                }
                events.push(`beforeRender:${inst.uid}`);
            },
        },
    );
    const offAvatar = vue.onComponent(
        {
            props: ["reactionData", "msgRecord"],
        },
        {
            mounted(inst) {
                events.push(`mounted:${inst.uid}:${inst.el?.className ?? "none"}`);
                return () => events.push(`cleanup:${inst.uid}`);
            },
            updated(inst) {
                events.push(`updated:${inst.uid}:${inst.el?.className ?? "none"}:${String((inst.props.reactionData as { likesCnt: string }).likesCnt)}`);
            },
            unmounted(inst) {
                events.push(`unmounted:${inst.uid}`);
            },
        },
    );
    const selectorEvents: string[] = [];
    const offSelectorMounted = vue.onComponent(
        { selector: ".reaction-item" },
        {
            mounted(inst) {
                selectorEvents.push(`sel-mounted:${inst.uid}:${inst.el?.className ?? "none"}`);
                return () => {
                    selectorEvents.push(`sel-cleanup:${inst.uid}`);
                };
            },
            updated(inst) {
                selectorEvents.push(`sel-updated:${inst.uid}`);
            },
        },
    );

    const hook = env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__!;
    assert.equal(hook.cleanupBuffer?.({}), false, "synthetic devtools hook exposes cleanupBuffer so Vue emits component:removed");

    const reactionItemType = { name: "ReactionItem" };
    const reactionPanelType = {
        name: "ReactionPanel",
        components: {
            ReactionItem: reactionItemType,
        },
    };
    const origOptionsCache = new WeakMap<object, unknown>([
        [
            reactionPanelType,
            { cached: true },
        ],
        [
            reactionItemType,
            { cached: true },
        ],
    ]);
    const emptyAppContext: {
        app: null;
        mixins: VueMixin[];
        optionsCache: WeakMap<object, unknown>;
    } = {
        app: null,
        mixins: [],
        optionsCache: origOptionsCache,
    };

    const hostEl = new env.FakeHTMLElement("div");
    const chipEl = new env.FakeHTMLElement("div");
    chipEl.className = "reaction-item";

    const itemProxy: { $: unknown; qqfaceData: { path: string } | null } = {
        $: null,
        qqfaceData: null,
    };
    const itemComp: {
        uid: number;
        type: object;
        appContext: typeof emptyAppContext;
        props: {
            reactionData: { emojiId: string; emojiType: string; likesCnt: string };
            msgRecord: { msgSeq: string };
        };
        setupState: Record<string, unknown>;
        vnode: { el: unknown };
        subTree: { el: unknown };
        proxy: typeof itemProxy;
        u: Array<() => void> | null;
        um: Array<() => void> | null;
        render: () => unknown;
        update: () => void;
    } = {
        uid: 202,
        type: reactionItemType,
        appContext: emptyAppContext,
        props: {
            reactionData: { emojiId: "12951", emojiType: "2", likesCnt: "3" },
            msgRecord: { msgSeq: "19210" },
        },
        setupState: {},
        vnode: {
            el: { nodeType: 8 },
        },
        subTree: {
            el: { nodeType: 8 },
        },
        proxy: itemProxy,
        u: null,
        um: null,
        render() {
            if (!itemProxy.qqfaceData) {
                throw new Error("missing qqfaceData");
            }
            itemComp.vnode.el = chipEl;
            itemComp.subTree.el = chipEl;
            return chipEl;
        },
        update() {
            this.render();
            for (const fn of this.u ?? []) {
                fn();
            }
        },
    };
    itemProxy.$ = itemComp;

    const panelEl = new env.FakeHTMLElement("div");
    panelEl.className = "reaction-content";
    let panelSubTreeReads = 0;
    const panelSubTree = {
        el: panelEl,
        children: [
            {
                children: [
                    { component: itemComp },
                ],
            },
        ],
    };
    const panelComp = {
        uid: 201,
        type: reactionPanelType,
        appContext: emptyAppContext,
        props: {
            msgRecord: { msgSeq: "19210" },
        },
        setupState: {},
        vnode: { el: panelEl },
        get subTree() {
            panelSubTreeReads++;
            return panelSubTree;
        },
        proxy: { $: null as unknown },
        u: null as Array<() => void> | null,
        um: null as Array<() => void> | null,
    };
    panelComp.proxy.$ = panelComp;

    // Real Vue 3 order: mountComponent emits component:added BEFORE render() assigns hostEl._vnode
    hook.emit("component:added", null, 201, 0, panelComp);
    hook.emit("component:added", null, 202, 201, itemComp);
    (hostEl as unknown as { _vnode: unknown })._vnode = { component: panelComp };

    assert.equal(emptyAppContext.mixins.length, 1, "cloverMixin attached to standalone emptyAppContext");
    assert.notEqual(emptyAppContext.optionsCache, origOptionsCache, "optionsCache reset in O(1) even after component:added");
    assert.equal(emptyAppContext.optionsCache.has(reactionItemType), false);
    assert.deepEqual(
        events,
        [
            "mounted:202:none",
            "beforeRender:202",
            "updated:202:reaction-item:3",
        ],
        "crashed standalone ReactionItem rescued after component:added and notifies updated once",
    );
    assert.equal(itemProxy.qqfaceData?.path, "㊗️");
    assert.equal(vue.getInstance(hostEl as unknown as Element)?.uid, 201);
    assert.deepEqual(
        selectorEvents,
        ["sel-mounted:202:reaction-item"],
        "selector-only mounted rule fires once after rescue without duplicate same-tick updated",
    );

    // Re-assigning same pre-mixin root VNode (Qute K.update()) must take O(1) fast path
    const readsBeforeFastPath = panelSubTreeReads;
    (hostEl as unknown as { _vnode: unknown })._vnode = { component: panelComp };
    assert.equal(panelSubTreeReads, readsBeforeFastPath, "pre-mixin root same-component _vnode update skips subtree walk");

    // Subsequent update fires comp.u exactly once
    itemComp.props.reactionData.likesCnt = "4";
    assert.equal(
        vue.forceUpdate({
            props: ["reactionData"],
        }),
        1,
    );
    assert.deepEqual(
        events,
        [
            "mounted:202:none",
            "beforeRender:202",
            "updated:202:reaction-item:3",
            "beforeRender:202",
            "updated:202:reaction-item:4",
        ],
    );
    assert.deepEqual(
        selectorEvents,
        [
            "sel-mounted:202:reaction-item",
            "sel-updated:202",
        ],
    );

    // Single-child unmount via comp.um cleans up even while parent panel stays mounted
    for (const fn of itemComp.um ?? []) {
        fn();
    }
    assert.deepEqual(
        events.slice(-2),
        [
            "cleanup:202",
            "unmounted:202",
        ],
    );
    assert.equal(selectorEvents.at(-1), "sel-cleanup:202");

    // Element-root VNode wrapping a child component + container root replacement
    const childEl = new env.FakeHTMLElement("div");
    childEl.className = "reaction-item";
    const childComp = {
        uid: 203,
        type: reactionItemType,
        appContext: emptyAppContext,
        props: {
            reactionData: { emojiId: "1", emojiType: "1", likesCnt: "1" },
            msgRecord: { msgSeq: "19211" },
        },
        setupState: {},
        vnode: { el: childEl },
        subTree: { el: childEl },
        proxy: { $: null as unknown },
        u: null as Array<() => void> | null,
        um: null as Array<() => void> | null,
    };
    childComp.proxy.$ = childComp;

    const host2 = new env.FakeHTMLElement("div");
    (host2 as unknown as { _vnode: unknown })._vnode = {
        children: [
            { component: childComp },
        ],
    };
    assert.ok(events.includes("mounted:203:reaction-item"), "non-component root VNode subtree captured");

    // Replacing container root VNode unmounts previous tree
    (host2 as unknown as { _vnode: unknown })._vnode = {
        children: [],
    };
    assert.ok(events.includes("cleanup:203"), "container root replacement runs unmount cleanup");
    assert.ok(events.includes("unmounted:203"));

    // KeepAlive deactivated and selector-only rules must not forceUpdate empty components
    const deactivatedComp = {
        uid: 204,
        type: { name: "HiddenComp" },
        appContext: emptyAppContext,
        props: {
            reactionData: { emojiId: "2", emojiType: "1", likesCnt: "1" },
        },
        setupState: {},
        vnode: {
            el: { nodeType: 8 },
        },
        subTree: {
            el: { nodeType: 8 },
        },
        isDeactivated: true,
        update() {
            selectorForceUpdates++;
        },
        render() {
            return null;
        },
    };
    const host3 = new env.FakeHTMLElement("div");
    (host3 as unknown as { _vnode: unknown })._vnode = { component: deactivatedComp };
    const offSelectorOnly = vue.onComponent(
        { selector: ".never-present" },
        {
            beforeRender() {},
        },
    );
    assert.equal(selectorForceUpdates, 0, "deactivated and selector-only empty components are not force-updated");

    offSelectorOnly();
    offSelectorMounted();
    offAvatar();
    offDisplay();
});

void test("scanExistingVueApps migrates pre-existing own _vnode properties to prototype setter for unmount tracking", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { vue } = env.ctx.clovernt;

    const existingHost = new env.FakeHTMLElement("div");
    const chipEl = new env.FakeHTMLElement("div");
    chipEl.className = "reaction-item";
    const existingComp = {
        uid: 301,
        type: { name: "ReactionItem" },
        appContext: {
            app: null,
            mixins: [],
            optionsCache: new WeakMap(),
        },
        props: {
            reactionData: { emojiId: "1", emojiType: "1", likesCnt: "1" },
            msgRecord: { msgSeq: "19212" },
        },
        setupState: {},
        vnode: { el: chipEl },
        subTree: { el: chipEl },
        proxy: { $: null as unknown },
        u: null as Array<() => void> | null,
        um: null as Array<() => void> | null,
    };
    existingComp.proxy.$ = existingComp;

    // Assign own _vnode BEFORE vue hooks are installed
    (existingHost as unknown as { _vnode: unknown })._vnode = { component: existingComp };
    env.document.body.append(existingHost);
    assert.equal(Object.hasOwn(existingHost, "_vnode"), true);

    const events: string[] = [];
    const off = vue.onComponent(
        {
            props: ["reactionData", "msgRecord"],
        },
        {
            mounted(inst) {
                events.push(`mounted:${inst.uid}`);
            },
            unmounted(inst) {
                events.push(`unmounted:${inst.uid}`);
            },
        },
    );
    assert.equal(Object.hasOwn(existingHost, "_vnode"), false, "own _vnode migrated to prototype accessor");
    assert.deepEqual(events, ["mounted:301"]);

    (existingHost as unknown as { _vnode: unknown })._vnode = null;
    assert.deepEqual(events, ["mounted:301", "unmounted:301"]);
    off();
});

void test("ESM prewarm activates on chat windows, skips login/setting windows, and webpack.patchExport({ where }) only slots matching modules", async () => {
    // 1. Login window must stay lazy even with ESM plugin
    const loginEnv = createDomSandbox("#/login", "LoginWindow");
    const loginLoad = loginEnv.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "DemoEsmPlugin",
            mode: "esm",
            epoch: 1,
            moduleUrl: "clover://plugin/DemoEsmPlugin/renderer.js",
        },
    ]);
    assert.equal(Object.getOwnPropertyDescriptor(loginEnv.ctx, "webpackChunkqq_chat"), undefined, "login window stays lazy");
    assert.equal(loginEnv.ctx.__VUE_PROD_DEVTOOLS__, undefined, "login window keeps vue devtools disabled");
    await loginLoad;

    // 1b. AV plugin call window must also stay lazy
    const avEnv = createDomSandbox("#/av-plugin/call", "");
    const avLoad = avEnv.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "DemoEsmPlugin",
            mode: "esm",
            epoch: 1,
            moduleUrl: "clover://plugin/DemoEsmPlugin/renderer.js",
        },
    ]);
    assert.equal(Object.getOwnPropertyDescriptor(avEnv.ctx, "webpackChunkqq_chat"), undefined, "av-plugin window stays lazy");
    assert.equal(avEnv.ctx.__VUE_PROD_DEVTOOLS__, undefined, "av-plugin window keeps vue devtools disabled");
    await avLoad;

    // 1c. Pre-existing third-party devtools hook missing cleanupBuffer gets fallback
    const thirdPartyHook: VueDevtoolsHook = {
        on() {},
        emit() {},
    };
    const thirdPartyEnv = createDomSandbox("#/main/message", "MainWindow");
    thirdPartyEnv.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__ = thirdPartyHook;
    const offThirdParty = thirdPartyEnv.ctx.clovernt.vue.onComponent({ name: "Any" }, {});
    assert.equal(thirdPartyHook.cleanupBuffer?.({}), false, "pre-existing devtools hook receives cleanupBuffer fallback");
    offThirdParty();

    // 2. Main chat window prewarms synchronously for ESM plugin
    const mainEnv = createDomSandbox("#/main/message", "MainWindow");
    const uiOnly = mainEnv.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "clovernt-ui",
            mode: "script",
            epoch: 1,
            source: "",
        },
    ]);
    assert.equal(Object.getOwnPropertyDescriptor(mainEnv.ctx, "webpackChunkqq_chat"), undefined, "ui-only stays lazy");
    await uiOnly;

    const esmLoad = mainEnv.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "DemoEsmPlugin",
            mode: "esm",
            epoch: 1,
            moduleUrl: "clover://plugin/DemoEsmPlugin/renderer.js",
        },
    ]);
    assert.notEqual(
        Object.getOwnPropertyDescriptor(mainEnv.ctx, "webpackChunkqq_chat"),
        undefined,
        "main chat window prewarms webpack trap synchronously",
    );
    assert.equal(mainEnv.ctx.__VUE_PROD_DEVTOOLS__, true, "main chat window prewarms vue trap synchronously");
    await esmLoad;

    // 3. patchExport({ where }) must not wrap unrelated modules
    const { webpack } = mainEnv.ctx.clovernt;
    const offPatch = webpack.patchExport(
        {
            where: exportsObj => "getReactionById" in exportsObj,
        },
        (val, { key }) => {
            if (key !== "getReactionById" || typeof val !== "function") {
                return;
            }
            return () => "patched";
        },
    );

    vm.runInContext(`
        (function () {
            const modules = {};
            const cache = {};
            function req(id) {
                if (cache[id]) return cache[id].exports;
                const mod = cache[id] = { id, loaded: false, exports: {} };
                modules[id].call(mod.exports, mod, mod.exports, req);
                mod.loaded = true;
                return mod.exports;
            }
            req.m = modules;
            req.o = (obj, prop) => Object.prototype.hasOwnProperty.call(obj, prop);
            req.d = (exports, def) => {
                for (const key in def) {
                    if (req.o(def, key) && !req.o(exports, key)) {
                        Object.defineProperty(exports, key, { enumerable: true, get: def[key] });
                    }
                }
            };
            const arr = self.webpackChunkqq_chat = self.webpackChunkqq_chat || [];
            function install(c) {
                for (const id in c[1]) modules[id] = c[1][id];
                if (c[2]) c[2](req);
            }
            arr.forEach(install);
            const origPush = arr.push.bind(arr);
            arr.push = (...chunks) => { chunks.forEach(install); return origPush(...chunks); };
            arr.push([[500], {
                501: (_m, exports, r) => {
                    function untouchedRaw() { return "raw"; }
                    r.d(exports, { untouched: () => untouchedRaw });
                },
                502: (_m, exports, r) => {
                    function origReaction() { return "orig"; }
                    r.d(exports, { getReactionById: () => origReaction });
                },
            }]);
            window.__testReq__ = req;
        })();
    `, mainEnv.ctx);

    const mod501 = mainEnv.ctx.__testReq__!(501);
    const mod502 = mainEnv.ctx.__testReq__!(502);
    const getter501 = Object.getOwnPropertyDescriptor(mod501, "untouched")?.get?.toString() ?? "";
    assert.ok(getter501.includes("untouchedRaw"), "unrelated module keeps raw webpack getter without ExportSlotState wrapping");
    assert.equal((mod502.getReactionById as () => string)(), "patched");
    offPatch();
    assert.equal((mod502.getReactionById as () => string)(), "orig");
});

void test("stores.ts preserves qq-container consumer arg, prefers cached inner bindings, and passes false on lazy resolve", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { stores, vue } = env.ctx.clovernt;

    const cachedServiceId = Symbol("CachedChatStore");
    const lazyServiceId = Symbol("LazyProfileStore");
    const trackedServiceId = Symbol("TrackedStickerStore");
    const cachedInstance = { name: "cached", ready: true };
    const lazyInstance = { name: "lazy", ready: true };
    const trackedInstance = { name: "tracked", ready: true };
    const consumerObj = { id: "vue-consumer-1" };

    const serviceInfos = new Map<symbol, { untracked: boolean; consumers: Set<unknown> }>([
        [
            cachedServiceId,
            {
                untracked: false,
                consumers: new Set(),
            },
        ],
        [
            lazyServiceId,
            {
                untracked: false,
                consumers: new Set(),
            },
        ],
        [
            trackedServiceId,
            {
                untracked: false,
                consumers: new Set(),
            },
        ],
    ]);
    let cachedGetCalls = 0;
    const bindingMap = new Map<unknown, Array<{ cache?: unknown }>>([
        [
            cachedServiceId,
            [
                { cache: cachedInstance },
            ],
        ],
        [
            lazyServiceId,
            [{}],
        ],
        [
            trackedServiceId,
            [{}],
        ],
    ]);

    const qqContainer = {
        serviceInfos,
        container: {
            _bindingDictionary: {
                _map: bindingMap,
            },
        },
        isBound: (id: unknown) => bindingMap.has(id),
        get(id: unknown, consumer?: unknown): unknown {
            const info = serviceInfos.get(id as symbol);
            if (info && consumer !== false) {
                if (consumer) {
                    info.consumers.add(consumer);
                }
                else {
                    info.untracked = true;
                }
            }
            if (id === cachedServiceId) {
                cachedGetCalls++;
                return cachedInstance;
            }
            if (id === lazyServiceId) {
                return lazyInstance;
            }
            if (id === trackedServiceId) {
                return trackedInstance;
            }
            return undefined;
        },
    };

    // Activate stores hook and supply qq-container via Vue app provides (matching QQNT runtime).
    assert.equal(stores.get("NonExistentStore"), undefined);
    const fakeApp = {
        version: "3.4.21",
        _context: {
            mixins: [],
            provides: {
                qq_container__vue: qqContainer,
            },
        },
        mixin() {},
        provide() {},
    };
    const offApp = vue.onApp(() => {});
    env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__!.emit("app:init", fakeApp, "3.4.21");

    // 1. QQNT calling container.get(id, consumer) must keep consumer tracking intact (no untracked: true poisoning).
    assert.equal(qqContainer.get(trackedServiceId, consumerObj), trackedInstance);
    assert.equal(serviceInfos.get(trackedServiceId)!.untracked, false);
    assert.equal(serviceInfos.get(trackedServiceId)!.consumers.has(consumerObj), true);
    assert.equal(stores.get("TrackedStickerStore"), trackedInstance);

    // 2. Cached singleton in inner container._bindingDictionary._map is discovered without calling get().
    assert.equal(stores.get("CachedChatStore"), cachedInstance);
    assert.equal(cachedGetCalls, 0);

    // 3. Lazy uncached binding resolves with consumer=false so qq-container does not mark it untracked.
    assert.equal(stores.get("LazyProfileStore"), lazyInstance);
    assert.equal(serviceInfos.get(lazyServiceId)!.untracked, false);

    offApp();
});

void test("vue prototype wrapper avoids per-instance closures, skips render wrapping without beforeRender, tray-notification skips prewarm, and chat.registerMenu detaches listeners", async () => {
    // 1. Tray notification window stays lazy on ESM prewarm
    const trayEnv = createDomSandbox("#/tray-notification", "");
    await trayEnv.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "DemoEsmPlugin",
            mode: "esm",
            epoch: 1,
            moduleUrl: "clover://plugin/DemoEsmPlugin/renderer.js",
        },
    ]);
    assert.equal(Object.getOwnPropertyDescriptor(trayEnv.ctx, "webpackChunkqq_chat"), undefined, "tray-notification stays lazy");
    assert.equal(trayEnv.ctx.__VUE_PROD_DEVTOOLS__, undefined, "tray-notification keeps vue devtools disabled");

    // 2. Standalone Vue mount without beforeRender rule does not wrap render() and shares wrapper prototype
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { vue, chat } = env.ctx.clovernt;

    const mountedIds: number[] = [];
    const offMounted = vue.onComponent(
        { name: "PlainBadge" },
        {
            mounted(inst) {
                mountedIds.push(inst.uid);
            },
        },
    );

    const elA = new env.FakeHTMLElement("div");
    const elB = new env.FakeHTMLElement("div");
    const origRenderA = (): number => 1;
    const origRenderB = (): number => 2;
    const compA = {
        uid: 501,
        type: { name: "PlainBadge" },
        appContext: {
            app: null,
            mixins: [],
            optionsCache: new WeakMap(),
        },
        props: {},
        setupState: {},
        vnode: { el: elA },
        subTree: { el: elA },
        render: origRenderA,
        u: null,
        um: null,
    };
    const compB = {
        uid: 502,
        type: { name: "PlainBadge" },
        appContext: compA.appContext,
        props: {},
        setupState: {},
        vnode: { el: elB },
        subTree: { el: elB },
        render: origRenderB,
        u: null,
        um: null,
    };
    const hostA = new env.FakeHTMLElement("div");
    const hostB = new env.FakeHTMLElement("div");
    (hostA as unknown as { _vnode: unknown })._vnode = { component: compA };
    (hostB as unknown as { _vnode: unknown })._vnode = { component: compB };

    assert.deepEqual(mountedIds, [501, 502]);
    assert.equal(compA.render, origRenderA, "render() stays unwrapped when no beforeRender rule is active");
    assert.equal(compB.render, origRenderB);

    const instA = vue.getInstance(elA as unknown as Element)!;
    const instB = vue.getInstance(elB as unknown as Element)!;
    assert.equal(instA.forceUpdate, instB.forceUpdate, "wrapped Vue instances share prototype methods");
    assert.equal(Object.getPrototypeOf(instA), Object.getPrototypeOf(instB));
    offMounted();

    // 3. chat.registerMenu removes document listeners when last registration unregisters
    let addedDocListeners = 0;
    let removedDocListeners = 0;
    const origAdd = env.document.addEventListener;
    const origRemove = env.document.removeEventListener;
    env.document.addEventListener = (type, fn) => {
        addedDocListeners++;
        origAdd.call(env.document, type, fn);
    };
    env.document.removeEventListener = (type, fn) => {
        removedDocListeners++;
        origRemove.call(env.document, type, fn);
    };

    const offMenu = chat.registerMenu("message", () => null);
    assert.equal(addedDocListeners, 4);
    offMenu();
    assert.equal(removedDocListeners, 4, "all document listeners detached when last menu provider unregisters");
});

void test("vue hook avoids poisoning Vue's devtools replay buffer after init, replays pending hook callbacks, preserves delete el.__vue_app__, skips /tray-menu prewarm, and stores fast-paths repeated lazyInject reads", async () => {
    // 1. /tray-menu skips ESM prewarm
    const trayMenuEnv = createDomSandbox("#/tray-menu", "");
    await trayMenuEnv.ctx.__cloverntLoadRendererEntries__!([
        {
            name: "DemoEsmPlugin",
            mode: "esm",
            epoch: 1,
            moduleUrl: "clover://plugin/DemoEsmPlugin/renderer.js",
        },
    ]);
    assert.equal(Object.getOwnPropertyDescriptor(trayMenuEnv.ctx, "webpackChunkqq_chat"), undefined, "tray-menu stays lazy");
    assert.equal(trayMenuEnv.ctx.__VUE_PROD_DEVTOOLS__, undefined, "tray-menu keeps vue devtools disabled");

    // 2. When Vue already initialized with devtools disabled (__VUE__=true, __VUE_PROD_DEVTOOLS__=false),
    // activating vue hooks must NOT flip __VUE_PROD_DEVTOOLS__ to true (which leaks Vue's internal R buffer),
    // while Element.prototype.__vue_app__ still captures mounts and allows delete container.__vue_app__.
    const lateEnv = createDomSandbox("#/setting/common", "SettingWindow");
    const lateGlobal = lateEnv.ctx as unknown as Record<string, unknown>;
    lateGlobal.__VUE__ = true;
    lateGlobal.__VUE_PROD_DEVTOOLS__ = false;

    const capturedApps: unknown[] = [];
    const offLateApp = lateEnv.ctx.clovernt.vue.onApp(app => {
        capturedApps.push(app.raw);
    });
    assert.equal(lateGlobal.__VUE_PROD_DEVTOOLS__, false, "must not enable __VUE_PROD_DEVTOOLS__ after Vue initialized without devtools");

    const hostEl = new lateEnv.FakeHTMLElement("div") as unknown as Record<string, unknown>;
    const app1 = {
        version: "3.4.21",
        mixin() {},
        provide() {},
    };
    const app2 = {
        version: "3.4.21",
        mixin() {},
        provide() {},
    };
    hostEl.__vue_app__ = app1;
    assert.deepEqual(capturedApps, [app1]);
    assert.equal(Object.hasOwn(hostEl, "__vue_app__"), true);

    delete hostEl.__vue_app__;
    assert.equal(hostEl.__vue_app__, undefined, "delete container.__vue_app__ clears app reference cleanly");
    assert.equal(Object.hasOwn(hostEl, "__vue_app__"), false);

    hostEl.__vue_app__ = app2;
    assert.deepEqual(capturedApps, [app1, app2], "subsequent mount on same container re-triggers prototype setter");
    offLateApp();

    // 3. When __VUE_PROD_DEVTOOLS__ was already true before hook install, __VUE_DEVTOOLS_HOOK_REPLAY__ is drained.
    const replayEnv = createDomSandbox("#/main/message", "MainWindow");
    const replayGlobal = replayEnv.ctx as unknown as Record<string, unknown>;
    const replayedHooks: unknown[] = [];
    replayGlobal.__VUE__ = true;
    replayGlobal.__VUE_PROD_DEVTOOLS__ = true;
    replayGlobal.__VUE_DEVTOOLS_HOOK_REPLAY__ = [
        (hook: unknown) => {
            replayedHooks.push(hook);
        },
    ];
    const offReplay = replayEnv.ctx.clovernt.vue.onApp(() => {});
    assert.equal(replayedHooks.length, 1);
    assert.equal(replayedHooks[0], replayEnv.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__);
    assert.equal((replayGlobal.__VUE_DEVTOOLS_HOOK_REPLAY__ as unknown[]).length, 0);
    offReplay();

    // 4. stores.ts fast-paths repeated container.get() hits without re-scanning subscribers,
    // and onReady notifies all matching previously-discovered stores.
    const storeEnv = createDomSandbox("#/main/message", "MainWindow");
    const { stores, vue } = storeEnv.ctx.clovernt;
    const id1 = Symbol("MultiStoreA");
    const id2 = Symbol("MultiStoreB");
    const s1 = { tag: "multi", n: 1 };
    const s2 = { tag: "multi", n: 2 };
    const qqContainer = {
        serviceInfos: new Map(),
        isBound: () => true,
        get(id: unknown) {
            return id === id1
                ? s1
                : s2;
        },
    };
    assert.equal(stores.get("__prime__"), undefined);
    const offStoreApp = vue.onApp(() => {});
    storeEnv.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__!.emit("app:init", {
        version: "3.4.21",
        _context: {
            mixins: [],
            provides: {
                qq_container__vue: qqContainer,
            },
        },
        mixin() {},
        provide() {},
    });

    assert.equal(qqContainer.get(id1), s1);
    assert.equal(qqContainer.get(id2), s2);

    let whereCalls = 0;
    const readyHits: number[] = [];
    const offReady = stores.onReady(
        {
            where: (cand): cand is { tag: string; n: number } => {
                whereCalls++;
                return (cand as { tag?: unknown }).tag === "multi";
            },
        },
        st => {
            readyHits.push(st.n);
        },
    );
    assert.deepEqual(readyHits, [1, 2], "onReady replays all previously-discovered matching stores");

    const whereBeforeHotReads = whereCalls;
    for (let i = 0; i < 50; i++) {
        qqContainer.get(id1);
    }
    assert.equal(whereCalls, whereBeforeHotReads, "repeated lazyInject container.get() calls take O(1) no-op fast path");

    offReady();
    offStoreApp();
});

void test("late-activated vue hook with __VUE_PROD_DEVTOOLS__=false walks app._container._vnode once (O(N)), hooks u/um, and cleans up on _vnode=null unmount", () => {
    const env = createDomSandbox("#/setting/common", "SettingWindow");
    const g = env.ctx as unknown as Record<string, unknown>;
    g.__VUE__ = true;
    g.__VUE_PROD_DEVTOOLS__ = false;

    const appContainer = new env.FakeHTMLElement("div");
    const rootEl = new env.FakeHTMLElement("div");
    const childEl = new env.FakeHTMLElement("span");
    rootEl.append(childEl);
    appContainer.append(rootEl);
    env.document.body.append(appContainer);

    let treeWalkCount = 0;
    const appContext: {
        app: Record<string, unknown> | null;
        mixins: unknown[];
        optionsCache: WeakMap<object, unknown>;
    } = {
        app: null,
        mixins: [],
        optionsCache: new WeakMap(),
    };
    const childComp = {
        uid: 702,
        type: { name: "SettingRow" },
        appContext,
        props: {},
        setupState: {},
        vnode: { el: childEl },
        subTree: { el: childEl },
        isUnmounted: false,
        u: null as Array<() => void> | null,
        um: null as Array<() => void> | null,
    };
    const rootSubTree = {
        el: rootEl,
        get children() {
            treeWalkCount++;
            return [
                { component: childComp },
            ];
        },
    };
    const rootComp = {
        uid: 701,
        type: { name: "SettingRoot" },
        appContext,
        props: {},
        setupState: {},
        vnode: { el: rootEl },
        subTree: rootSubTree,
        isUnmounted: false,
        u: null as Array<() => void> | null,
        um: null as Array<() => void> | null,
    };
    // Real Vue 3 with __VUE_PROD_DEVTOOLS__=false: app._instance is null, while _container._vnode holds the tree.
    const rawApp = {
        version: "3.4.21",
        _instance: null,
        _container: appContainer,
        _context: appContext,
        mixin(m: unknown) {
            appContext.mixins.push(m);
        },
        provide() {},
    };
    appContext.app = rawApp;
    const rootVNode = {
        component: rootComp,
        appContext,
    };
    (appContainer as unknown as { __vue_app__: unknown }).__vue_app__ = rawApp;
    (appContainer as unknown as { _vnode: unknown })._vnode = rootVNode;

    // Pre-existing dynamic modal rendered with shared app._context on a separate container must also be discovered.
    const modalContainer = new env.FakeHTMLElement("div");
    const modalEl = new env.FakeHTMLElement("div");
    modalContainer.append(modalEl);
    env.document.body.append(modalContainer);
    const modalComp = {
        uid: 703,
        type: { name: "SettingRow" },
        appContext,
        props: {},
        setupState: {},
        vnode: { el: modalEl },
        subTree: { el: modalEl },
        isUnmounted: false,
        u: null as Array<() => void> | null,
        um: null as Array<() => void> | null,
    };
    (modalContainer as unknown as { _vnode: unknown })._vnode = {
        component: modalComp,
        appContext,
    };

    const events: string[] = [];
    const offApp = env.ctx.clovernt.vue.onApp(() => () => {
        events.push("app-cleanup");
    });
    const offComp = env.ctx.clovernt.vue.onComponent(
        { name: "SettingRow" },
        {
            mounted(inst) {
                events.push(`mounted:${inst.uid}`);
                return () => events.push(`cleanup:${inst.uid}`);
            },
            updated(inst) {
                events.push(`updated:${inst.uid}`);
            },
            unmounted(inst) {
                events.push(`unmounted:${inst.uid}`);
            },
        },
    );

    assert.equal(g.__VUE_PROD_DEVTOOLS__, false);
    assert.equal(treeWalkCount, 1, "existing app tree is walked exactly once (O(N), not O(N^2))");
    assert.deepEqual(events, ["mounted:702", "mounted:703"]);
    assert.equal(env.ctx.clovernt.vue.getInstance(childEl as unknown as Element)?.uid, 702);
    assert.equal(env.ctx.clovernt.vue.getInstance(modalEl as unknown as Element)?.uid, 703);

    // Pre-mixin u hook fires updated cleanly.
    for (const fn of childComp.u ?? []) {
        fn();
    }
    assert.deepEqual(events, ["mounted:702", "mounted:703", "updated:702"]);

    // Closing the child modal (_vnode = null with shared appContext) unmounts modalComp but preserves root app.
    modalComp.isUnmounted = true;
    (modalContainer as unknown as { _vnode: unknown })._vnode = null;
    assert.equal(events.includes("app-cleanup"), false, "unmounting non-container element preserves root app");
    assert.deepEqual(
        events,
        [
            "mounted:702",
            "mounted:703",
            "updated:702",
            "cleanup:703",
            "unmounted:703",
        ],
    );

    // Real Vue 3 app.unmount() without devtools sets container._vnode = null and deletes container.__vue_app__.
    childComp.isUnmounted = true;
    rootComp.isUnmounted = true;
    (appContainer as unknown as { _vnode: unknown })._vnode = null;
    delete (appContainer as unknown as { __vue_app__?: unknown }).__vue_app__;
    assert.deepEqual(
        events,
        [
            "mounted:702",
            "mounted:703",
            "updated:702",
            "cleanup:703",
            "unmounted:703",
            "cleanup:702",
            "unmounted:702",
            "app-cleanup",
        ],
        "container._vnode = null runs component unmount and app cleanups even without devtools app:unmount",
    );

    offComp();
    offApp();
});

void test("dom.observe deduplicates shared selectors and skips querySelectorAll on leaf and template nodes", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { dom } = env.ctx.clovernt;
    const doc = env.document;

    const container = doc.createElement("div");
    const msg = doc.createElement("div");
    msg.className = "message-container";
    container.appendChild(msg);

    const leaf = doc.createElement("div");
    const tpl = doc.createElement("template");
    tpl.appendChild(doc.createElement("div"));

    let hitsA = 0;
    let hitsB = 0;
    let hitsC = 0;
    const offA = dom.observe(".message-container", () => {
        hitsA++;
    }, { immediate: false });
    const offB = dom.observe(".message-container", () => {
        hitsB++;
    }, { immediate: false });
    const offC = dom.observe(".chat-func-bar", () => {
        hitsC++;
    }, { immediate: false });

    let qsaCount = 0;
    for (const el of [container, leaf, tpl]) {
        const orig = el.querySelectorAll.bind(el);
        Object.defineProperty(el, "firstElementChild", {
            value: el === leaf
                ? null
                : el.children[0] ?? null,
            configurable: true,
        });
        el.querySelectorAll = (sel: string) => {
            qsaCount++;
            return orig(sel);
        };
    }

    doc.body.appendChild(container);
    doc.body.appendChild(leaf);
    doc.body.appendChild(tpl);

    // 2 rules share `.message-container` + 1 rule watches `.chat-func-bar` -> combined into ONE querySelectorAll!
    // container queries ONCE (NOT 3, NOT 2), while leaf and <template> query 0!
    assert.equal(qsaCount, 1, "combines distinct selectors per root and skips leaf + template nodes");
    assert.equal(hitsA, 1);
    assert.equal(hitsB, 1);
    assert.equal(hitsC, 0);

    offA();
    offB();
    offC();
});

void test("dom.observe falls back per-selector when an invalid selector is registered alongside a valid one", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { dom } = env.ctx.clovernt;
    const doc = env.document;

    const wrap = doc.createElement("div");
    const good = doc.createElement("div");
    good.className = "good-node";
    wrap.appendChild(good);

    let validHits = 0;
    const offBad = dom.observe(":::invalid", () => {}, { immediate: false });
    const offGood = dom.observe(".good-node", () => {
        validHits++;
    }, { immediate: false });

    const origMatches = wrap.matches.bind(wrap);
    wrap.matches = (sel: string) => {
        if (sel.includes(":::invalid")) {
            throw new Error("SyntaxError: invalid selector");
        }
        return origMatches(sel);
    };
    const origQsa = wrap.querySelectorAll.bind(wrap);
    wrap.querySelectorAll = (sel: string) => {
        if (sel.includes(":::invalid")) {
            throw new Error("SyntaxError: invalid selector");
        }
        return origQsa(sel);
    };

    doc.body.appendChild(wrap);
    assert.equal(validHits, 1, "valid selector still matches even when combined selector throws");

    offBad();
    offGood();
});

void test("chat.onMessage shares one observer across subscribers, skips redundant detectIsSelf querySelector, and isolates cleanups", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { chat } = env.ctx.clovernt;
    const doc = env.document;

    const events: string[] = [];
    const seenA: Array<{ msgId: unknown; isSelf: boolean; hasContent: boolean }> = [];
    const seenB: Array<{ msgId: unknown; isSelf: boolean; hasContent: boolean }> = [];

    const offA = chat.onMessage(ctx => {
        seenA.push({ msgId: ctx.message?.msgId, isSelf: ctx.isSelf, hasContent: ctx.contentEl !== null });
        return () => events.push(`leaveA:${String(ctx.message?.msgId)}`);
    });
    const offB = chat.onMessage(ctx => {
        seenB.push({ msgId: ctx.message?.msgId, isSelf: ctx.isSelf, hasContent: ctx.contentEl !== null });
        return () => events.push(`leaveB:${String(ctx.message?.msgId)}`);
    });

    const msgEl = doc.createElement("div");
    msgEl.className = "message-container";
    (msgEl as unknown as { __cloverntMsgRecord: Record<string, unknown> }).__cloverntMsgRecord = {
        msgId: "1001",
        elements: [],
        sendType: 0,
    };
    const content = doc.createElement("div");
    content.className = "msg-content-container";
    msgEl.appendChild(content);

    let qsCalls = 0;
    const origQs = msgEl.querySelector.bind(msgEl);
    msgEl.querySelector = (sel: string) => {
        qsCalls++;
        return origQs(sel);
    };

    doc.body.appendChild(msgEl);

    // 2 subscribers share 1 observer + detectIsSelf trusts sendType=0 -> ONLY 1 querySelector (for contentEl)!
    assert.equal(qsCalls, 1, "shared onMessage runs contentEl querySelector ONCE and skips self-class querySelector when sendType is known");
    assert.deepEqual(seenA, [
        { msgId: "1001", isSelf: false, hasContent: true },
    ]);
    assert.deepEqual(seenB, [
        { msgId: "1001", isSelf: false, hasContent: true },
    ]);

    // Late 3rd subscriber replays cached context with 0 extra querySelector calls!
    const seenC: unknown[] = [];
    const offC = chat.onMessage(ctx => {
        seenC.push(ctx.message?.msgId);
        return () => events.push(`leaveC:${String(ctx.message?.msgId)}`);
    });
    assert.equal(qsCalls, 1, "late onMessage subscriber reuses tracked message context without re-querying DOM");
    assert.deepEqual(seenC, ["1001"]);

    // Unsubscribing B runs only B's cleanup; A and C stay active until DOM removal.
    offB();
    assert.deepEqual(events, ["leaveB:1001"]);

    msgEl.remove();
    assert.deepEqual(events, ["leaveB:1001", "leaveA:1001", "leaveC:1001"]);

    offA();
    offC();
});

void test("vue devtools hook emit supports fixed-arity & >4-arg dispatch, once/off snapshot updates, and per-hook counters", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { vue } = env.ctx.clovernt;

    const offApp = vue.onApp(() => {});
    const hook = env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__!;
    assert.ok(hook && typeof hook.emit === "function");

    const received: unknown[][] = [];
    const listener = (...args: unknown[]) => {
        received.push(args);
    };
    hook.on!("custom:ev", listener);
    hook.emit("custom:ev");
    hook.emit("custom:ev", 1);
    hook.emit("custom:ev", 1, 2);
    hook.emit("custom:ev", 1, 2, 3);
    hook.emit("custom:ev", 1, 2, 3, 4);
    hook.emit("custom:ev", 1, 2, 3, 4, 5, 6);
    assert.deepEqual(received, [
        [],
        [1],
        [1, 2],
        [1, 2, 3],
        [1, 2, 3, 4],
        [1, 2, 3, 4, 5, 6],
    ]);

    let onceHits = 0;
    (hook as unknown as { once: (ev: string, fn: () => void) => void }).once("custom:once", () => {
        onceHits++;
    });
    hook.emit("custom:once");
    hook.emit("custom:once");
    assert.equal(onceHits, 1);

    (hook as unknown as { off: (ev: string, fn: (...args: unknown[]) => void) => void }).off("custom:ev", listener);
    hook.emit("custom:ev", "after-off");
    assert.equal(received.length, 6, "off() updates listener snapshot immediately");

    offApp();
});
