const assert = require("node:assert/strict");
const fs = require("node:fs");
const { tmpdir } = require("node:os");
const { join, resolve } = require("node:path");
const { after, before, test } = require("node:test");
const vm = require("node:vm");
const { buildSync } = require("esbuild");

let scratch;
let bootstrapSource;

before(() => {
    scratch = fs.mkdtempSync(join(tmpdir(), "clover-hooks-renderer-"));
    const out = buildSync({
        entryPoints: [
            resolve(__dirname, "../src/renderer/runtime/main-world.ts"),
        ],
        platform: "browser",
        target: "chrome128",
        bundle: true,
        format: "iife",
        write: false,
    });
    bootstrapSource = out.outputFiles[0].text;
});

after(() => fs.rmSync(scratch, { recursive: true, force: true }));

function noopUnsub() {}

function createDomSandbox(initialHash = "#/blank", windowName = "MainWindow", ipcOverrides = {}) {
    const windowListeners = new Map();
    const docListeners = new Map();
    const mutationCallbacks = [];
    const reportedPages = [];

    class FakeElement {
        constructor(tagName = "div") {
            this.nodeType = 1;
            this.tagName = tagName.toUpperCase();
            this.id = "";
            this.className = "";
            this.textContent = "";
            this.innerHTML = "";
            this.media = "";
            this.dataset = {};
            this.style = {};
            this.attributes = new Map();
            this.children = [];
            this.parentElement = null;
            this.listeners = new Map();
            this.classList = {
                contains: cls => this.className.split(/\s+/).filter(Boolean).includes(cls),
                add: (...tokens) => {
                    const set = new Set(this.className.split(/\s+/).filter(Boolean));
                    for (const t of tokens)
                        set.add(t);
                    this.className = [...set].join(" ");
                },
                remove: (...tokens) => {
                    const set = new Set(this.className.split(/\s+/).filter(Boolean));
                    for (const t of tokens)
                        set.delete(t);
                    this.className = [...set].join(" ");
                },
                toggle: (cls, force) => {
                    const has = this.classList.contains(cls);
                    const want = force === undefined
                        ? !has
                        : Boolean(force);
                    if (want)
                        this.classList.add(cls);
                    else
                        this.classList.remove(cls);
                    return want;
                },
            };
        }

        setAttribute(k, v) {
            this.attributes.set(k, String(v));
        }

        getAttribute(k) {
            return this.attributes.get(k) ?? null;
        }

        addEventListener(type, fn) {
            if (!this.listeners.has(type))
                this.listeners.set(type, new Set());
            this.listeners.get(type).add(fn);
        }

        dispatchEvent(ev) {
            ev.target ??= this;
            for (const fn of this.listeners.get(ev.type) ?? []) {
                fn(ev);
            }
        }

        append(...nodes) {
            for (const n of nodes) {
                if (!n || typeof n !== "object")
                    continue;
                n.parentElement = this;
                this.children.push(n);
                for (const cb of mutationCallbacks) {
                    cb([
                        {
                            addedNodes: [n],
                            removedNodes: [],
                        },
                    ]);
                }
            }
        }

        prepend(...nodes) {
            for (const n of nodes) {
                if (!n || typeof n !== "object")
                    continue;
                n.parentElement = this;
                this.children.unshift(n);
            }
        }

        appendChild(node) {
            this.append(node);
            return node;
        }

        remove() {
            if (!this.parentElement)
                return;
            const idx = this.parentElement.children.indexOf(this);
            if (idx >= 0)
                this.parentElement.children.splice(idx, 1);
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

        contains(other) {
            let cur = other;
            while (cur) {
                if (cur === this)
                    return true;
                cur = cur.parentElement;
            }
            return false;
        }

        matches(selector) {
            return selector.split(",").some(rawPart => {
                const s = rawPart.trim();
                if (!s)
                    return false;
                if (s === "*")
                    return true;
                if (s.startsWith("."))
                    return this.classList.contains(s.slice(1));
                if (s.startsWith("#"))
                    return this.id === s.slice(1);
                return this.tagName.toLowerCase() === s.toLowerCase();
            });
        }

        closest(selector) {
            let cur = this;
            while (cur) {
                if (cur.matches(selector))
                    return cur;
                cur = cur.parentElement;
            }
            return null;
        }

        querySelectorAll(selector) {
            const out = [];
            const visit = node => {
                for (const child of node.children) {
                    if (child.matches(selector))
                        out.push(child);
                    visit(child);
                }
            };
            visit(this);
            return out;
        }

        querySelector(selector) {
            return this.querySelectorAll(selector)[0] ?? null;
        }
    }

    class FakeHTMLElement extends FakeElement {}

    class FakeMutationObserver {
        constructor(cb) {
            this.cb = cb;
        }

        observe() {
            if (!mutationCallbacks.includes(this.cb))
                mutationCallbacks.push(this.cb);
        }

        disconnect() {
            const idx = mutationCallbacks.indexOf(this.cb);
            if (idx >= 0)
                mutationCallbacks.splice(idx, 1);
        }
    }

    const head = new FakeHTMLElement("head");
    const body = new FakeHTMLElement("body");
    const documentElement = new FakeHTMLElement("html");
    documentElement.children.push(head, body);
    head.parentElement = documentElement;
    body.parentElement = documentElement;

    const location = {
        origin: "app://.",
        hash: initialHash,
        get href() {
            return `app://./index.html${this.hash}`;
        },
    };

    const document = {
        readyState: "complete",
        head,
        body,
        documentElement,
        createElement: tag => new FakeHTMLElement(tag),
        createTextNode: text => ({ nodeType: 3, textContent: text }),
        createElementNS: (_ns, tag) => new FakeElement(tag),
        querySelectorAll: sel => documentElement.querySelectorAll(sel),
        querySelector: sel => documentElement.querySelector(sel),
        getElementById: id => documentElement.querySelectorAll(`#${id}`)[0] ?? null,
        addEventListener(type, fn) {
            if (!docListeners.has(type))
                docListeners.set(type, new Set());
            docListeners.get(type).add(fn);
        },
        removeEventListener(type, fn) {
            docListeners.get(type)?.delete(fn);
        },
        dispatchDocEvent(type, ev = {}) {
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
            constructor(type, opts = {}) {
                this.type = type;
                this.bubbles = Boolean(opts.bubbles);
            }
        },
        CustomEvent: class CustomEvent {
            constructor(type) {
                this.type = type;
            }
        },
        localStorage: {
            getItem: () => null,
            setItem() {},
            removeItem() {},
        },
        meta: windowName
            ? { windowName }
            : undefined,
        location,
        history: {
            pushState(_state, _title, url) {
                const idx = String(url).indexOf("#");
                if (idx >= 0)
                    location.hash = String(url).slice(idx);
            },
            replaceState(_state, _title, url) {
                const idx = String(url).indexOf("#");
                if (idx >= 0)
                    location.hash = String(url).slice(idx);
            },
        },
        document,
        addEventListener(type, fn) {
            if (!windowListeners.has(type))
                windowListeners.set(type, new Set());
            windowListeners.get(type).add(fn);
        },
        removeEventListener(type, fn) {
            windowListeners.get(type)?.delete(fn);
        },
        dispatchEvent(ev) {
            for (const fn of windowListeners.get(ev.type) ?? []) {
                fn(ev);
            }
        },
        // eslint-disable-next-line camelcase -- matches preload bridge global name
        __clovernt_ipc__: {
            log: () => ({
                info() {},
                warn() {},
                error() {},
                debug() {},
            }),
            invoke: (ch, payload) => {
                if (ch === "clovernt:page:report-info")
                    reportedPages.push(payload);
                return Promise.resolve();
            },
            send() {},
            on: () => noopUnsub,
            ...ipcOverrides,
        },
    });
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
        navigateHash(nextHash) {
            location.hash = nextHash;
            ctx.dispatchEvent({ type: "hashchange" });
        },
    };
}

test("page.whenReady skips /blank and page.onRouteChange runs effect exit cleanups", async () => {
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

    const transitions = [];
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

test("dom.observe and dom.injectStyle support lifecycle cleanup and route-scoped styles", () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    const { dom } = env.ctx.clovernt;

    const events = [];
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
    assert.equal(style.element.media, "");

    env.navigateHash("#/setting");
    assert.equal(style.element.media, "not all", "disabled outside /main");

    env.navigateHash("#/main/contact");
    assert.equal(style.element.media, "", "re-enabled on /main subroute");

    style.update(".demo { color: blue; }");
    assert.equal(style.element.textContent, ".demo { color: blue; }");

    style();
    assert.equal(style.element, null);
    offObserve();
});

test("webpack & stores probe captures modules at Frame 0 and supports out-of-order multi-plugin patchExport & patchProto", () => {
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
        env.ctx.webpackChunkqq_chat.some(c => typeof c[0]?.[0] === "symbol"),
        false,
        "synthetic probe chunk is spliced back out so QQ freeCode() stays safe",
    );

    const mod95739 = env.ctx.__testReq__(95739);
    const mod72389 = env.ctx.__testReq__(72389);
    const svc = new mod72389.ReactionService();

    const offExpA = webpack.patchExport(
        {
            code: ["faceIdList"],
        },
        val => typeof val === "function"
            ? () => ({
                    ...val(),
                    faceIdList: [],
                })
            : undefined,
    );
    const offExpB = webpack.patchExport(
        {
            code: ["faceIdList"],
        },
        val => typeof val === "function"
            ? () => ({
                    ...val(),
                    extraB: true,
                })
            : undefined,
    );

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

    const offProto1 = webpack.patchProto(
        {
            proto: ["isPositiveSticker"],
        },
        "isPositiveSticker",
        orig => function(id) {
            return id === "999" || orig.call(this, id);
        },
    );
    const offProto2 = webpack.patchProto(
        {
            proto: ["isPositiveSticker"],
        },
        "isPositiveSticker",
        orig => function(id) {
            return id === "888" || orig.call(this, id);
        },
    );
    const offGetter = webpack.patchProto(
        {
            proto: ["isPositiveSticker"],
        },
        "maxCount",
        {
            get: orig => function() { return orig.call(this) + 80; },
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

    const store = stores.get("StickerStore");
    assert.ok(store);
    assert.equal(store.refreshStickers(), 3);
});

test("webpack hook preserves all pre-pushed vendor chunks during QQNT Webpack 5 forEach + deferred entry boot", () => {
    const env = createDomSandbox("", "");
    const { page, webpack, stores } = env.ctx.clovernt;

    assert.equal(page.info().route, "");

    const offPatch = webpack.patchExport(
        {
            label: "preboot-login-patch",
            code: ["LOGIN_BANNER_TEXT"],
        },
        val => typeof val === "function"
            ? () => `${val()}-patched`
            : undefined,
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
        env.ctx.webpackChunkqq_chat.some(c => String(c[0]?.[0]).startsWith("__clovernt_probe_")),
        false,
        "probe tuple is removed from webpackChunkqq_chat after capture",
    );
    assert.equal(stores.get("LoginStore")?.getReady(), true, "inline entry module 96762 was wrapped before d(51792) ran");

    offPatch();
});

test("vue probe sets __VUE_PROD_DEVTOOLS__ and tracks component lifecycle, beforeRender, getInstance, and plugin hot-unload", async () => {
    const env = createDomSandbox("#/main/message", "MainWindow");
    assert.equal(env.ctx.__VUE_PROD_DEVTOOLS__, true);
    assert.equal(typeof env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__?.emit, "function");

    const { vue, chat } = env.ctx.clovernt;

    const mixins = [];
    const fakeApp = {
        version: "3.4.21",
        _context: { mixins },
        mixin(m) {
            mixins.push(m);
        },
        provide() {},
    };
    env.ctx.__VUE_DEVTOOLS_GLOBAL_HOOK__.emit("app:init", fakeApp, "3.4.21");
    assert.equal(mixins.length, 1, "CloverCore global mixin installed once");

    const msgEl = new env.FakeHTMLElement("div");
    msgEl.className = "message-container message-container--self";
    const contentEl = new env.FakeHTMLElement("div");
    contentEl.className = "message-content__wrapper";
    msgEl.append(contentEl);

    let updatedCount = 0;
    let renderCalls = 0;
    const rawComp = {
        uid: 42,
        type: { name: "ReactionPanel" },
        props: {
            msgRecord: { msgId: "10086", peerUid: "u_1", elements: [] },
            limit: 5,
        },
        setupState: {
            // eslint-disable-next-line camelcase -- matches QQNT container class metadata key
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

    const hookLog = [];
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

    mixins[0].created.call(vmProxy);
    mixins[0].mounted.call(vmProxy);
    env.document.body.append(msgEl);

    assert.deepEqual(hookLog, ["mounted:42"]);
    assert.equal(vue.getInstance(contentEl, { closest: true })?.name, "ReactionPanel");
    assert.equal(chat.getMessage(contentEl)?.msgId, "10086");

    assert.equal(vue.forceUpdate({ name: "ReactionPanel" }), 1);
    assert.equal(updatedCount, 1);
    assert.equal(renderCalls, 1);
    assert.equal(rawComp.props.limit, 99);

    offVue();
    assert.ok(hookLog.includes("cleanup:42"), "rule removal runs mounted cleanup immediately");

    await env.ctx.__cloverntLoadRendererEntries__([
        {
            name: "TempPlugin",
            mode: "script",
            epoch: 1,
            source: "window.clovernt.dom.injectStyle('.temp { opacity: 0.5; }', { id: 'temp-plug' });",
        },
    ]);
    assert.ok(env.document.getElementById("clovernt-style-temp-plug"), "plugin style mounted");

    await env.ctx.__cloverntApplyRendererUpdate__({ action: "unload", name: "TempPlugin" });
    assert.equal(
        env.document.getElementById("clovernt-style-temp-plug"),
        null,
        "plugin hot-unload automatically disposed tracked dom.injectStyle handle",
    );
});

test("hot-unload cleans up bridge/runtime/fonts/ui listeners, aborts waitFor, and serializes reload", async () => {
    const ipcListeners = new Map();
    const unsubscribedBridgeIds = [];
    let nextBridgeSubId = 100;

    const env = createDomSandbox("#/main/message", "MainWindow", {
        invoke: (channel, ...args) => {
            if (channel === "clovernt:bridge:subscribe") {
                return Promise.resolve(++nextBridgeSubId);
            }
            if (channel === "clovernt:bridge:unsubscribe") {
                unsubscribedBridgeIds.push(args[0]);
                return Promise.resolve(true);
            }
            return Promise.resolve();
        },
        on: (channel, listener) => {
            if (!ipcListeners.has(channel)) {
                ipcListeners.set(channel, new Set());
            }
            ipcListeners.get(channel).add(listener);
            return () => {
                ipcListeners.get(channel)?.delete(listener);
            };
        },
    });

    const events = [];
    env.ctx.__testEvents = events;
    env.ctx.__waitErrors = [];

    await env.ctx.__cloverntLoadRendererEntries__([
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

    await new Promise(done => {
        setTimeout(done, 5);
    });

    const unloadPromise = env.ctx.__cloverntApplyRendererUpdate__({ action: "unload", name: "HotPlugin" });
    const reloadPromise = env.ctx.__cloverntApplyRendererUpdate__({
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
    assert.equal(env.ctx.__clovernt_ui__.host, undefined, "ui.setHost restored when owning plugin unloads");
    assert.ok(env.ctx.__waitErrors.some(msg => msg.startsWith("webpack:")), "webpack.waitFor aborted on unload");
    assert.ok(env.ctx.__waitErrors.some(msg => msg.startsWith("stores:")), "stores.waitFor aborted on unload");

    const prevCount = events.length;
    const unregister = env.ctx.clovernt.ui.registerSettingsPage({
        id: "probe",
        title: "Probe",
        render: () => new env.FakeHTMLElement("div"),
    });
    unregister();
    assert.equal(events.length, prevCount, "ui.onSettingsPagesChange listener detached on unload");
});

test("chat.registerMenu consumes context target one-shot and does not leak into subsequent left-click popup menus or avatar menus", () => {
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
