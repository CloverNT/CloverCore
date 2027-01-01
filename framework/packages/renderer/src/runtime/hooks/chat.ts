import type {
    Cleanup,
    CloverChatApi,
    CloverChatMessageContext,
    CloverDomApi,
    CloverMenuItem,
    CloverMenuProvider,
    CloverMenuScope,
    CloverStoresApi,
    CloverVueApi,
} from "../../../../sdk/src/shared/hooks";

interface MenuRegistration {
    scope: CloverMenuScope;
    provider: CloverMenuProvider;
}

interface MessageHandlerEntry {
    handler: (ctx: CloverChatMessageContext) => Cleanup | void;
    active: boolean;
}

interface TrackedMessageState {
    ctx: CloverChatMessageContext;
    cleanups: Map<MessageHandlerEntry, Cleanup>;
}

const MESSAGE_CONTAINER_SELECTOR = ".message-container";
const CONTENT_WRAPPER_SELECTOR = ".message-content__wrapper, .msg-content-container, .message-content";
const CONTEXT_MENU_SELECTOR = ".q-context-menu, .q-popup-menu";
const CONTEXT_TARGET_MAX_AGE_MS = 1500;
const NON_MESSAGE_MENU_CLASSES = [
    "buddy-avatar-context-menu",
    "group-member-menu",
    "online-member-menu",
];

const SCOPE_SELECTORS: Record<CloverMenuScope, string> = {
    avatar: ".avatar-span, .message-container__avatar, .q-avatar, .avatar",
    message: ".message-container, .ml-item",
    contact: ".recent-contact-item, .list-item, .buddy-item, .group-item",
};

function isMessageRecordLike(val: unknown): val is Record<string, unknown> {
    if (!val || typeof val !== "object") {
        return false;
    }
    const rec = val as Record<string, unknown>;
    return (typeof rec.msgId === "string" || typeof rec.msgId === "number")
        && ("elements" in rec || "peerUid" in rec || "chatType" in rec || "senderUid" in rec);
}

function extractMessageFromObject(source: unknown): Record<string, unknown> | null {
    if (!source || typeof source !== "object") {
        return null;
    }
    if (isMessageRecordLike(source)) {
        return source;
    }
    const obj = source as Record<string, unknown>;
    for (const key of [
        "msgRecord",
        "message",
        "msg",
        "record",
        "msgData",
    ]) {
        const candidate = obj[key];
        if (isMessageRecordLike(candidate)) {
            return candidate;
        }
    }
    return null;
}

export function createChatHook(
    dom: CloverDomApi,
    vue: CloverVueApi,
    stores: CloverStoresApi,
): CloverChatApi {
    const menuRegistrations = new Set<MenuRegistration>();
    const messageHandlers = new Set<MessageHandlerEntry>();
    const trackedMessages = new Map<HTMLElement, TrackedMessageState>();
    let messageObserverCleanup: Cleanup | null = null;
    let lastContextTargetRef: WeakRef<HTMLElement> | null = null;
    let lastContextAt = 0;
    let menuObserverCleanup: Cleanup | null = null;
    let contextListenersCleanup: Cleanup | null = null;

    function lookupMessageByIdInStores(msgId: string): Record<string, unknown> | null {
        if (!msgId) {
            return null;
        }
        const msgStore = stores.get<Record<string, unknown>>({
            where: (s): s is Record<string, unknown> => {
                if (!s || typeof s !== "object") {
                    return false;
                }
                const obj = s as Record<string, unknown>;
                return typeof obj.getMsgById === "function"
                    || typeof obj.findMsg === "function"
                    || obj.msgMap instanceof Map;
            },
        });
        if (!msgStore) {
            return null;
        }
        try {
            if (typeof msgStore.getMsgById === "function") {
                const found = (msgStore.getMsgById as (id: string) => unknown)(msgId);
                if (isMessageRecordLike(found)) {
                    return found;
                }
            }
            if (msgStore.msgMap instanceof Map) {
                const found: unknown = (msgStore.msgMap as Map<unknown, unknown>).get(msgId);
                if (isMessageRecordLike(found)) {
                    return found;
                }
            }
        }
        catch {
            // ignore store lookup failure
        }
        return null;
    }

    function getMessage(el: Element | null): Record<string, unknown> | null {
        if (!el) {
            return null;
        }

        let cur: Element | null = el;
        while (cur) {
            const direct = extractMessageFromObject(
                (cur as unknown as { __cloverntMsgRecord?: unknown; msgRecord?: unknown }).__cloverntMsgRecord
                ?? (cur as unknown as { msgRecord?: unknown }).msgRecord,
            );
            if (direct) {
                return direct;
            }
            const inst = vue.getInstance(cur, { closest: false });
            if (inst) {
                let walkInst: typeof inst | null = inst;
                while (walkInst) {
                    const fromProps = extractMessageFromObject(walkInst.props)
                        ?? extractMessageFromObject(walkInst.setupState)
                        ?? extractMessageFromObject(walkInst.proxy);
                    if (fromProps) {
                        return fromProps;
                    }
                    walkInst = walkInst.parent;
                }
            }
            const dataId = cur.getAttribute?.("data-msg-id")
                || (cur.classList?.contains("ml-item")
                    ? cur.id
                    : "");
            if (dataId && /^\d+$/.test(dataId)) {
                const fromStore = lookupMessageByIdInStores(dataId);
                if (fromStore) {
                    return fromStore;
                }
            }
            cur = cur.parentElement;
        }

        const container = typeof el.closest === "function"
            ? el.closest(MESSAGE_CONTAINER_SELECTOR) ?? el
            : el;
        if (typeof container.querySelectorAll === "function") {
            for (const child of container.querySelectorAll("*")) {
                const childInst = vue.getInstance(child, { closest: false });
                if (childInst) {
                    const found = extractMessageFromObject(childInst.props)
                        ?? extractMessageFromObject(childInst.setupState);
                    if (found) {
                        return found;
                    }
                }
            }
        }

        return null;
    }

    function detectIsSelf(el: HTMLElement, message: Record<string, unknown> | null): boolean {
        if (
            el.classList.contains("message-container--self")
            || el.classList.contains("message-container--align-right")
        ) {
            return true;
        }
        if (message) {
            if (message.sendType === 1 || message.sendType === 2 || message.isSelf === true) {
                return true;
            }
            if (typeof message.sendType === "number" || typeof message.isSelf === "boolean") {
                return false;
            }
        }
        if (typeof el.querySelector === "function" && el.querySelector(".message-container--self, .message-container--align-right")) {
            return true;
        }
        return false;
    }

    function invokeMessageHandler(entry: MessageHandlerEntry, state: TrackedMessageState): void {
        if (!entry.active) {
            return;
        }
        try {
            const cleanup = entry.handler(state.ctx);
            if (typeof cleanup === "function") {
                if (entry.active && trackedMessages.get(state.ctx.el) === state) {
                    state.cleanups.set(entry, cleanup);
                }
                else {
                    try {
                        cleanup();
                    }
                    catch {
                        // isolate cleanup error
                    }
                }
            }
        }
        catch {
            // isolate message handler error
        }
    }

    function ensureMessageObserver(): void {
        if (messageObserverCleanup || messageHandlers.size === 0) {
            return;
        }
        messageObserverCleanup = dom.observe(MESSAGE_CONTAINER_SELECTOR, el => {
            const contentEl = typeof el.querySelector === "function"
                ? el.querySelector<HTMLElement>(CONTENT_WRAPPER_SELECTOR)
                : null;
            const message = getMessage(el);
            const isSelf = detectIsSelf(el, message);
            const state: TrackedMessageState = {
                ctx: { el, contentEl, message, isSelf },
                cleanups: new Map(),
            };
            trackedMessages.set(el, state);

            for (const entry of [...messageHandlers]) {
                if (trackedMessages.get(el) !== state) {
                    break;
                }
                invokeMessageHandler(entry, state);
            }

            return () => {
                if (trackedMessages.get(el) === state) {
                    trackedMessages.delete(el);
                }
                const cleanups = [
                    ...state.cleanups.values(),
                ];
                state.cleanups.clear();
                for (const fn of cleanups) {
                    try {
                        fn();
                    }
                    catch {
                        // isolate cleanup error
                    }
                }
            };
        });
    }

    function maybeStopMessageObserver(): void {
        if (messageHandlers.size === 0 && messageObserverCleanup) {
            const stop = messageObserverCleanup;
            messageObserverCleanup = null;
            stop();
            trackedMessages.clear();
        }
    }

    function buildMenuItemElement(item: CloverMenuItem, menuEl: HTMLElement): HTMLElement {
        const anchor = document.createElement("a");
        let cls = "q-context-menu-item q-context-menu-item--normal";
        if (item.disabled) {
            cls += " is-disabled";
        }
        if (item.danger) {
            cls += " is-danger";
        }
        anchor.className = cls;
        anchor.setAttribute("role", "menuitem");
        anchor.dataset.cloverntMenuItem = item.id;
        if (item.danger) {
            anchor.style.color = "var(--feedback_error, #f74c30)";
        }

        if (item.icon) {
            const iconWrap = document.createElement("span");
            iconWrap.className = "q-context-menu-item__icon q-icon";
            if (typeof item.icon === "string") {
                iconWrap.innerHTML = item.icon;
            }
            else {
                iconWrap.append(item.icon.cloneNode(true));
            }
            anchor.append(iconWrap);
        }

        const labelSpan = document.createElement("span");
        labelSpan.className = "q-context-menu-item__text";
        labelSpan.textContent = item.label;
        anchor.append(labelSpan);

        anchor.addEventListener("click", ev => {
            ev.stopPropagation();
            if (item.disabled) {
                return;
            }
            try {
                void item.onClick();
            }
            finally {
                document.body?.dispatchEvent(new MouseEvent("mousedown", { bubbles: true }));
                menuEl.style.display = "none";
            }
        });

        return anchor;
    }

    function clearContextTarget(): void {
        lastContextTargetRef = null;
        lastContextAt = 0;
    }

    function ensureMenuObserver(): void {
        if (!contextListenersCleanup && typeof document !== "undefined" && typeof document.addEventListener === "function") {
            const onContextMenu = (ev: Event): void => {
                const t = ev.target;
                const el = t && typeof t === "object" && "nodeType" in t && (t as Node).nodeType === 1
                    ? (t as HTMLElement)
                    : null;
                lastContextTargetRef = el
                    ? new WeakRef(el)
                    : null;
                lastContextAt = el
                    ? Date.now()
                    : 0;
            };

            const onNonRightPointer = (ev: MouseEvent): void => {
                if (typeof ev.button === "number" && ev.button !== 2) {
                    clearContextTarget();
                }
            };

            const onKeyDown = (ev: KeyboardEvent): void => {
                if (ev.key !== "ContextMenu" && !(ev.shiftKey && ev.key === "F10")) {
                    clearContextTarget();
                }
            };

            document.addEventListener("contextmenu", onContextMenu, true);
            document.addEventListener("pointerdown", onNonRightPointer, true);
            document.addEventListener("mousedown", onNonRightPointer, true);
            document.addEventListener("keydown", onKeyDown, true);
            contextListenersCleanup = () => {
                if (typeof document.removeEventListener === "function") {
                    document.removeEventListener("contextmenu", onContextMenu, true);
                    document.removeEventListener("pointerdown", onNonRightPointer, true);
                    document.removeEventListener("mousedown", onNonRightPointer, true);
                    document.removeEventListener("keydown", onKeyDown, true);
                }
                clearContextTarget();
            };
        }

        if (menuObserverCleanup || menuRegistrations.size === 0) {
            return;
        }

        menuObserverCleanup = dom.observe(CONTEXT_MENU_SELECTOR, menuEl => {
            const contextTarget = lastContextTargetRef?.deref() ?? null;
            if (!contextTarget || menuRegistrations.size === 0 || typeof document === "undefined") {
                clearContextTarget();
                return;
            }

            const contextAge = Date.now() - lastContextAt;
            clearContextTarget();

            if (contextAge > CONTEXT_TARGET_MAX_AGE_MS || contextTarget.isConnected === false) {
                return;
            }

            const isNonMessageMenu = NON_MESSAGE_MENU_CLASSES.some(
                cls => Boolean(menuEl.classList?.contains(cls)),
            );
            const avatarHit = typeof contextTarget.closest === "function"
                ? contextTarget.closest<HTMLElement>(SCOPE_SELECTORS.avatar)
                : null;

            const collected: CloverMenuItem[] = [];
            for (const reg of menuRegistrations) {
                if (reg.scope === "message" && isNonMessageMenu) {
                    continue;
                }
                const selector = SCOPE_SELECTORS[reg.scope];
                const matchedEl = typeof contextTarget.closest === "function"
                    ? contextTarget.closest<HTMLElement>(selector)
                    : null;
                if (!matchedEl) {
                    continue;
                }
                if (
                    reg.scope === "message"
                    && avatarHit
                    && typeof matchedEl.contains === "function"
                    && matchedEl.contains(avatarHit)
                ) {
                    continue;
                }
                try {
                    const message = reg.scope === "contact"
                        ? undefined
                        : getMessage(matchedEl);
                    const provided = reg.provider({ el: matchedEl, message });
                    if (Array.isArray(provided)) {
                        collected.push(...provided);
                    }
                    else if (provided) {
                        collected.push(provided);
                    }
                }
                catch {
                    // isolate menu provider error
                }
            }

            if (collected.length === 0) {
                return;
            }

            const injectedNodes: HTMLElement[] = [];
            if (menuEl.children.length > 0) {
                const sep = document.createElement("div");
                sep.className = "q-context-menu-separator";
                sep.dataset.cloverntMenuItem = "__separator__";
                menuEl.append(sep);
                injectedNodes.push(sep);
            }

            for (const item of collected) {
                const node = buildMenuItemElement(item, menuEl);
                menuEl.append(node);
                injectedNodes.push(node);
            }

            return () => {
                for (const node of injectedNodes) {
                    node.remove();
                }
            };
        });
    }

    function maybeStopMenuObserver(): void {
        if (menuRegistrations.size === 0) {
            if (menuObserverCleanup) {
                menuObserverCleanup();
                menuObserverCleanup = null;
            }
            if (contextListenersCleanup) {
                contextListenersCleanup();
                contextListenersCleanup = null;
            }
        }
    }

    return {
        getMessage,

        onMessage(handler: (ctx: CloverChatMessageContext) => Cleanup | void): Cleanup {
            if (typeof handler !== "function") {
                throw new TypeError("chat.onMessage: handler must be a function");
            }
            const entry: MessageHandlerEntry = {
                handler,
                active: true,
            };
            const alreadyObserving = messageObserverCleanup !== null;
            messageHandlers.add(entry);

            if (alreadyObserving) {
                for (const state of [
                    ...trackedMessages.values(),
                ]) {
                    if (!entry.active) {
                        break;
                    }
                    if (trackedMessages.get(state.ctx.el) !== state || state.ctx.el.isConnected === false) {
                        continue;
                    }
                    invokeMessageHandler(entry, state);
                }
            }
            else {
                ensureMessageObserver();
            }

            return () => {
                if (!entry.active) {
                    return;
                }
                entry.active = false;
                messageHandlers.delete(entry);
                for (const state of [
                    ...trackedMessages.values(),
                ].toReversed()) {
                    const cleanup = state.cleanups.get(entry);
                    if (cleanup) {
                        state.cleanups.delete(entry);
                        try {
                            cleanup();
                        }
                        catch {
                            // isolate cleanup error
                        }
                    }
                }
                maybeStopMessageObserver();
            };
        },

        registerMenu(scope: CloverMenuScope, provider: CloverMenuProvider): Cleanup {
            if (!(scope in SCOPE_SELECTORS)) {
                throw new TypeError(`chat.registerMenu: invalid scope "${String(scope)}"`);
            }
            if (typeof provider !== "function") {
                throw new TypeError("chat.registerMenu: provider must be a function");
            }
            const reg: MenuRegistration = { scope, provider };
            menuRegistrations.add(reg);
            ensureMenuObserver();

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                menuRegistrations.delete(reg);
                maybeStopMenuObserver();
            };
        },
    };
}
