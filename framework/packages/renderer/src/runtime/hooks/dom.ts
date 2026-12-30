import type {
    Cleanup,
    CloverDomApi,
    CloverDomObserveOptions,
    CloverPageInfo,
    CloverStyleHandle,
    CloverStyleOptions,
    CloverWindowKind,
    RouteMatcher,
} from "../../../../sdk/src/shared/hooks";
import { matchesRoute, type PageHookController } from "./page";

interface ObserveRule {
    selector: string;
    root: ParentNode | null;
    onEnter: (el: HTMLElement) => Cleanup | void;
    tracked: Set<HTMLElement>;
    cleanups: Map<HTMLElement, Cleanup>;
}

interface RootRuleGroup {
    bySelector: Map<string, Set<ObserveRule>>;
    combinedSelector: string | null;
    combinedDirty: boolean;
    combinedInvalid: boolean;
}

function isHtmlElementNode(node: unknown): node is HTMLElement {
    if (!node || typeof node !== "object") {
        return false;
    }
    if (typeof HTMLElement !== "undefined" && node instanceof HTMLElement) {
        return true;
    }
    return (node as { nodeType?: unknown }).nodeType === 1
        && typeof (node as { matches?: unknown }).matches === "function";
}

function isDescendantOf(node: Node, root: ParentNode | null): boolean {
    if (!root || typeof document !== "undefined" && root === document) {
        return true;
    }
    const asNode = root as unknown as Node;
    return typeof asNode.contains !== "function" || asNode.contains(node);
}

function isElementConnected(el: HTMLElement): boolean {
    if (typeof el.isConnected === "boolean") {
        return el.isConnected;
    }
    if (typeof document !== "undefined" && document.documentElement) {
        return document.documentElement.contains(el);
    }
    return el.parentElement !== null;
}

function shouldEnableStyle(info: CloverPageInfo, options?: CloverStyleOptions): boolean {
    if (options?.kinds) {
        const kinds: readonly CloverWindowKind[] = Array.isArray(options.kinds)
            ? options.kinds
            : [options.kinds as CloverWindowKind];
        if (!kinds.includes(info.kind)) {
            return false;
        }
    }
    if (options?.routes) {
        const routes: readonly RouteMatcher[] = Array.isArray(options.routes)
            ? options.routes
            : [options.routes as RouteMatcher];
        if (!routes.some(matcher => matchesRoute(matcher, info.route))) {
            return false;
        }
    }
    return true;
}

const NON_CONTAINER_TAGS = new Set([
    "TEMPLATE",
    "STYLE",
    "SCRIPT",
    "IMG",
    "BR",
    "HR",
    "INPUT",
    "META",
    "LINK",
]);

function canHaveDescendantElements(node: HTMLElement): boolean {
    if (typeof node.tagName === "string" && NON_CONTAINER_TAGS.has(node.tagName.toUpperCase())) {
        return false;
    }
    if ("firstElementChild" in node) {
        return node.firstElementChild !== null;
    }
    return true;
}

export function createDomHook(pageController: PageHookController): CloverDomApi {
    const rules = new Set<ObserveRule>();
    // Group active rules by (root -> selector -> Set<ObserveRule>) and maintain one cached
    // comma-joined `combinedSelector` per root so a container with K observed selectors only
    // traverses its DOM subtree ONCE (`node.querySelectorAll(combinedSelector)`) instead of K
    // separate full-subtree walks per mutation.
    const rulesByRoot = new Map<ParentNode | null, RootRuleGroup>();
    const trackedByElement = new Map<HTMLElement, Set<ObserveRule>>();
    let sharedObserver: MutationObserver | null = null;

    function addRuleToIndex(rule: ObserveRule): void {
        let group = rulesByRoot.get(rule.root);
        if (!group) {
            group = {
                bySelector: new Map(),
                combinedSelector: null,
                combinedDirty: true,
                combinedInvalid: false,
            };
            rulesByRoot.set(rule.root, group);
        }
        let bucket = group.bySelector.get(rule.selector);
        if (!bucket) {
            bucket = new Set();
            group.bySelector.set(rule.selector, bucket);
            group.combinedDirty = true;
            group.combinedInvalid = false;
        }
        bucket.add(rule);
    }

    function removeRuleFromIndex(rule: ObserveRule): void {
        const group = rulesByRoot.get(rule.root);
        if (!group) {
            return;
        }
        const bucket = group.bySelector.get(rule.selector);
        if (bucket) {
            bucket.delete(rule);
            if (bucket.size === 0) {
                group.bySelector.delete(rule.selector);
                group.combinedDirty = true;
                group.combinedInvalid = false;
            }
        }
        if (group.bySelector.size === 0) {
            rulesByRoot.delete(rule.root);
        }
    }

    function getCombinedSelector(group: RootRuleGroup): string | null {
        if (group.bySelector.size <= 1 || group.combinedInvalid) {
            return null;
        }
        if (group.combinedDirty) {
            group.combinedSelector = [
                ...group.bySelector.keys(),
            ].join(", ");
            group.combinedDirty = false;
        }
        return group.combinedSelector;
    }

    function enterElement(rule: ObserveRule, el: HTMLElement): void {
        if (rule.tracked.has(el) || !isDescendantOf(el, rule.root)) {
            return;
        }
        rule.tracked.add(el);
        let ownerRules = trackedByElement.get(el);
        if (!ownerRules) {
            ownerRules = new Set();
            trackedByElement.set(el, ownerRules);
        }
        ownerRules.add(rule);
        try {
            const cleanup = rule.onEnter(el);
            if (typeof cleanup === "function") {
                rule.cleanups.set(el, cleanup);
            }
        }
        catch {
            // isolate observer callback error
        }
        if (!isElementConnected(el) || !isDescendantOf(el, rule.root)) {
            leaveElement(rule, el);
        }
    }

    function leaveElement(rule: ObserveRule, el: HTMLElement): void {
        if (!rule.tracked.delete(el)) {
            return;
        }
        const ownerRules = trackedByElement.get(el);
        if (ownerRules) {
            ownerRules.delete(rule);
            if (ownerRules.size === 0) {
                trackedByElement.delete(el);
            }
        }
        const cleanup = rule.cleanups.get(el);
        if (cleanup) {
            rule.cleanups.delete(el);
            try {
                cleanup();
            }
            catch {
                // isolate cleanup error
            }
        }
    }

    function scanNodePerSelector(
        node: HTMLElement,
        canQueryChildren: boolean,
        bySelector: Map<string, Set<ObserveRule>>,
    ): void {
        for (const [selector, bucket] of bySelector) {
            try {
                if (node.matches(selector)) {
                    for (const rule of bucket) {
                        enterElement(rule, node);
                    }
                }
                if (canQueryChildren) {
                    const matchedChildren = node.querySelectorAll(selector);
                    if (matchedChildren.length > 0) {
                        for (const child of matchedChildren) {
                            if (isHtmlElementNode(child)) {
                                for (const rule of bucket) {
                                    enterElement(rule, child);
                                }
                            }
                        }
                    }
                }
            }
            catch {
                // ignore invalid selector runtime error
            }
        }
    }

    function scanAddedNode(node: Node): void {
        if (!isHtmlElementNode(node)) {
            return;
        }
        const canQueryChildren = typeof node.querySelectorAll === "function" && canHaveDescendantElements(node);
        for (const [root, group] of rulesByRoot) {
            if (!isDescendantOf(node, root)) {
                continue;
            }
            const combined = getCombinedSelector(group);
            if (!combined) {
                scanNodePerSelector(node, canQueryChildren, group.bySelector);
                continue;
            }
            try {
                if (node.matches(combined)) {
                    for (const [selector, bucket] of group.bySelector) {
                        if (node.matches(selector)) {
                            for (const rule of bucket) {
                                enterElement(rule, node);
                            }
                        }
                    }
                }
                if (canQueryChildren) {
                    const matchedChildren = node.querySelectorAll(combined);
                    if (matchedChildren.length > 0) {
                        for (const child of matchedChildren) {
                            if (!isHtmlElementNode(child)) {
                                continue;
                            }
                            for (const [selector, bucket] of group.bySelector) {
                                if (child.matches(selector)) {
                                    for (const rule of bucket) {
                                        enterElement(rule, child);
                                    }
                                }
                            }
                        }
                    }
                }
            }
            catch {
                // One of the registered selectors is invalid; fall back to isolated per-selector scans.
                group.combinedInvalid = true;
                group.combinedSelector = null;
                scanNodePerSelector(node, canQueryChildren, group.bySelector);
            }
        }
    }

    function sweepDisconnectedElements(): void {
        if (trackedByElement.size === 0) {
            return;
        }
        const pendingLeaves: Array<[ObserveRule, HTMLElement]> = [];
        for (const [el, ownerRules] of trackedByElement) {
            const connected = isElementConnected(el);
            for (const rule of ownerRules) {
                if (!connected || !isDescendantOf(el, rule.root)) {
                    pendingLeaves.push([rule, el]);
                }
            }
        }
        for (const [rule, el] of pendingLeaves) {
            leaveElement(rule, el);
        }
    }

    function ensureObserver(): void {
        if (sharedObserver || rules.size === 0) {
            return;
        }
        if (typeof MutationObserver === "undefined" || typeof document === "undefined") {
            return;
        }
        const target = document.documentElement ?? document;
        if (!target) {
            return;
        }
        sharedObserver = new MutationObserver(records => {
            let hasRemovals = false;
            const seenAdded = records.length > 1
                ? new Set<Node>()
                : null;
            for (const rec of records) {
                if (rec.removedNodes.length > 0) {
                    hasRemovals = true;
                }
                for (const added of rec.addedNodes) {
                    if (seenAdded) {
                        if (seenAdded.has(added)) {
                            continue;
                        }
                        seenAdded.add(added);
                    }
                    scanAddedNode(added);
                }
            }
            if (hasRemovals) {
                sweepDisconnectedElements();
            }
        });
        sharedObserver.observe(target, { childList: true, subtree: true });
    }

    function maybeStopObserver(): void {
        if (rules.size === 0 && sharedObserver) {
            sharedObserver.disconnect();
            sharedObserver = null;
        }
    }

    return {
        observe(
            selector: string,
            onEnter: (el: HTMLElement) => Cleanup | void,
            options?: CloverDomObserveOptions,
        ): Cleanup {
            if (typeof selector !== "string" || !selector.trim()) {
                throw new TypeError("dom.observe: selector must be a non-empty string");
            }
            if (typeof onEnter !== "function") {
                throw new TypeError("dom.observe: onEnter must be a function");
            }

            const root = options?.root ?? (typeof document === "undefined"
                ? null
                : document);
            const rule: ObserveRule = {
                selector,
                root,
                onEnter,
                tracked: new Set(),
                cleanups: new Map(),
            };
            rules.add(rule);
            addRuleToIndex(rule);
            ensureObserver();

            if ((options?.immediate ?? true) && root && typeof root.querySelectorAll === "function") {
                for (const found of root.querySelectorAll(selector)) {
                    if (isHtmlElementNode(found)) {
                        enterElement(rule, found);
                    }
                }
            }

            let active = true;
            return () => {
                if (!active) {
                    return;
                }
                active = false;
                rules.delete(rule);
                removeRuleFromIndex(rule);
                for (const el of [...rule.tracked].toReversed()) {
                    leaveElement(rule, el);
                }
                rule.root = null;
                maybeStopObserver();
            };
        },

        injectStyle(css: string, options?: CloverStyleOptions): CloverStyleHandle {
            if (typeof css !== "string") {
                throw new TypeError("dom.injectStyle: css must be a string");
            }
            let styleEl: HTMLStyleElement | null = null;
            let currentCss = css;
            let unsubPage: Cleanup | null = null;
            let waitingDomReady = false;
            let disposed = false;

            const syncEnabled = (info: CloverPageInfo): void => {
                if (!styleEl) {
                    return;
                }
                const enabled = shouldEnableStyle(info, options);
                styleEl.media = enabled
                    ? ""
                    : "not all";
            };

            const mountStyle = (): void => {
                waitingDomReady = false;
                if (disposed || styleEl || typeof document === "undefined") {
                    return;
                }
                const host = document.head ?? document.documentElement;
                if (!host || typeof document.createElement !== "function") {
                    return;
                }
                styleEl = document.createElement("style");
                styleEl.dataset.cloverntStyle = options?.id ?? "plugin";
                if (options?.id) {
                    styleEl.id = `clovernt-style-${options.id}`;
                }
                styleEl.textContent = currentCss;
                syncEnabled(pageController.api.info());
                host.append(styleEl);
            };

            mountStyle();
            if (!styleEl && typeof document !== "undefined" && typeof document.addEventListener === "function") {
                waitingDomReady = true;
                document.addEventListener("DOMContentLoaded", mountStyle, { once: true });
            }

            if (options?.kinds || options?.routes) {
                unsubPage = pageController.subscribeInternal(syncEnabled);
            }

            const dispose = (() => {
                if (disposed) {
                    return;
                }
                disposed = true;
                if (waitingDomReady && typeof document !== "undefined" && typeof document.removeEventListener === "function") {
                    waitingDomReady = false;
                    document.removeEventListener("DOMContentLoaded", mountStyle);
                }
                unsubPage?.();
                unsubPage = null;
                styleEl?.remove();
                styleEl = null;
                currentCss = "";
            }) as CloverStyleHandle;

            dispose.update = (nextCss: string) => {
                if (disposed) {
                    return;
                }
                currentCss = nextCss;
                if (styleEl) {
                    styleEl.textContent = nextCss;
                }
            };

            Object.defineProperty(dispose, "element", {
                enumerable: true,
                get: () => styleEl,
            });

            return dispose;
        },
    };
}
