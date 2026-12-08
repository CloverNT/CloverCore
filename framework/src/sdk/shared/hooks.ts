import type { BrowserWindow, BrowserWindowConstructorOptions } from "electron";

export type Cleanup = () => void;

export type CommandMatcher = string | RegExp;

export type RouteMatcher = string | RegExp;

export type CloverWindowKind =
    | "main"
    | "chat"
    | "setting"
    | "guild"
    | "login"
    | "record"
    | "profile"
    | "other";

export interface WaitOptions {
    timeoutMs?: number;
    signal?: AbortSignal;
}

export interface CloverIpcContext {
    readonly command: string;
    readonly webContentsId: number;
    readonly windowKind: CloverWindowKind;
    readonly transport: "rm-ipc" | "legacy-ipc";
}

export interface CloverIpcCallContext extends CloverIpcContext {
    /** Short-circuits the call and responds directly to the renderer without hitting NTKernel. */
    respond: (result: unknown) => void;
}

export interface CloverIpcPushContext extends CloverIpcContext {
    /** Prevents this push payload from being delivered to the renderer. */
    cancel: () => void;
    readonly cancelled: boolean;
}

export interface CloverIpcCallHooks<TArgs extends unknown[] = unknown[], TResult = unknown> {
    onRequest?: (args: TArgs, ctx: CloverIpcCallContext) => void | Promise<void>;
    onResponse?: (result: TResult, args: TArgs, ctx: CloverIpcContext) => TResult | void | Promise<TResult | void>;
}

export interface CloverIpcOptions {
    /** Lower values run earlier; defaults to 0. */
    priority?: number;
    /** Restricts interception to specific window kinds. */
    windows?: readonly CloverWindowKind[];
}

export type CloverIpcPushHandler<TPayload = unknown> = (
    payload: TPayload,
    ctx: CloverIpcPushContext,
) => void;

export interface CloverIpcApi {
    intercept: <TArgs extends unknown[] = unknown[], TResult = unknown>(
        command: CommandMatcher,
        hooks: CloverIpcCallHooks<TArgs, TResult>,
        options?: CloverIpcOptions,
    ) => Cleanup;

    onPush: <TPayload = unknown>(
        command: CommandMatcher,
        handler: CloverIpcPushHandler<TPayload>,
        options?: CloverIpcOptions,
    ) => Cleanup;
}

export type CloverMutableWindowOptions = Omit<BrowserWindowConstructorOptions, "webPreferences"> & {
    webPreferences?: Pick<
        NonNullable<BrowserWindowConstructorOptions["webPreferences"]>,
        "backgroundThrottling" | "spellcheck" | "autoplayPolicy" | "defaultFontSize" | "minimumFontSize"
    >;
};

export interface CloverWindowInfo {
    readonly id: number;
    readonly kind: CloverWindowKind;
    readonly name: string;
    readonly route: string;
    readonly url: string;
    readonly browserWindow: BrowserWindow | null;
    reload: () => void;
    openDevTools: () => void;
}

export interface CloverWindowFilter {
    kind?: CloverWindowKind | readonly CloverWindowKind[];
}

export interface CloverWindowsApi {
    list: (filter?: CloverWindowFilter) => CloverWindowInfo[];
    reload: (filter?: CloverWindowFilter) => number;
    onBeforeCreate: (handler: (options: CloverMutableWindowOptions) => void) => Cleanup;
    onCreated: (
        handler: (win: CloverWindowInfo) => Cleanup | void,
        options?: { immediate?: boolean },
    ) => Cleanup;
}

export interface CloverPageInfo {
    readonly kind: CloverWindowKind;
    readonly name: string;
    readonly route: string;
    readonly url: string;
}

export interface CloverPageApi {
    info: () => CloverPageInfo;
    whenReady: () => Promise<CloverPageInfo>;
    onRouteChange: (
        listener: (info: CloverPageInfo, prev: CloverPageInfo | null) => Cleanup | void,
        options?: { immediate?: boolean },
    ) => Cleanup;
}

export interface CloverDomObserveOptions {
    root?: ParentNode;
    /** Scans existing matching DOM elements immediately; defaults to true. */
    immediate?: boolean;
}

export interface CloverStyleOptions {
    id?: string;
    kinds?: CloverWindowKind | readonly CloverWindowKind[];
    routes?: RouteMatcher | readonly RouteMatcher[];
}

export interface CloverStyleHandle {
    (): void;
    update: (nextCss: string) => void;
    readonly element: HTMLStyleElement | null;
}

export interface CloverDomApi {
    observe: (
        selector: string,
        onEnter: (el: HTMLElement) => Cleanup | void,
        options?: CloverDomObserveOptions,
    ) => Cleanup;

    injectStyle: (css: string, options?: CloverStyleOptions) => CloverStyleHandle;
}

export interface WebpackModuleFilter {
    code?: readonly string[];
    pattern?: RegExp;
    props?: readonly string[];
    proto?: readonly string[];
    where?: (exports: Record<string, unknown>) => boolean;
    label?: string;
}

export type WebpackExportFilter<T = unknown> =
    | { props: readonly string[]; label?: string }
    | { proto: readonly string[]; label?: string }
    | ((value: unknown, key: string, exports: Record<string, unknown>) => value is T)
    | ((value: unknown, key: string, exports: Record<string, unknown>) => boolean);

export type WebpackTarget = WebpackModuleFilter | WebpackExportFilter;

export interface CloverWebpackModule {
    readonly id: string | number;
    readonly exports: Record<string, unknown>;
}

export interface WebpackExportPatchContext {
    readonly moduleId: string | number;
    readonly key: string;
    readonly exports: Record<string, unknown>;
}

export type WebpackExportPatcher = (
    value: unknown,
    ctx: WebpackExportPatchContext,
) => unknown | undefined;

export type ProtoMethodWrapper<TThis = any, TArgs extends unknown[] = any[], TReturn = any> = (
    orig: (this: TThis, ...args: TArgs) => TReturn,
) => (this: TThis, ...args: TArgs) => TReturn;

export interface ProtoAccessorPatch<TThis = any, TValue = any> {
    get?: (orig: (this: TThis) => TValue) => (this: TThis) => TValue;
    set?: (orig: ((this: TThis, val: TValue) => void) | undefined) => (this: TThis, val: TValue) => void;
}

export type ProtoPatch<TThis = any, TArgs extends unknown[] = any[], TReturn = any> =
    | ProtoMethodWrapper<TThis, TArgs, TReturn>
    | ProtoAccessorPatch<TThis, TReturn>;

export interface CloverWebpackApi {
    find: <T = unknown>(filter: WebpackExportFilter<T>) => T | undefined;
    waitFor: <T = unknown>(filter: WebpackExportFilter<T>, options?: WaitOptions) => Promise<T>;
    onLoad: (filter: WebpackModuleFilter, cb: (mod: CloverWebpackModule) => Cleanup | void) => Cleanup;
    patchExport: (filter: WebpackModuleFilter, patcher: WebpackExportPatcher) => Cleanup;
    patchProto: <TThis = any, TArgs extends unknown[] = any[], TReturn = any>(
        target: WebpackTarget,
        prop: string,
        patch: ProtoPatch<TThis, TArgs, TReturn>,
    ) => Cleanup;
}

export interface StoreMatcher<T = unknown> {
    name?: string;
    props?: readonly string[];
    where?: (store: unknown) => store is T;
}

export interface CloverStoresApi {
    get: <T = unknown>(query: string | StoreMatcher<T>) => T | undefined;
    waitFor: <T = unknown>(query: string | StoreMatcher<T>, options?: WaitOptions) => Promise<T>;
    onReady: <T = unknown>(query: string | StoreMatcher<T>, cb: (store: T) => Cleanup | void) => Cleanup;
}

export interface VueComponentMatcher {
    name?: string | RegExp;
    props?: readonly string[];
    selector?: string;
    where?: (instance: CloverVueInstance) => boolean;
    label?: string;
}

export interface CloverVueInstance {
    readonly uid: number;
    readonly name: string;
    readonly el: Element | null;
    readonly props: Record<string, unknown>;
    readonly proxy: Record<string, unknown> | null;
    readonly setupState: Record<string, unknown>;
    readonly parent: CloverVueInstance | null;
    readonly raw: unknown;
    forceUpdate: () => void;
}

export interface CloverVueApp {
    readonly version: string;
    readonly container: Element | null;
    readonly raw: unknown;
    mixin: (mixin: Record<string, unknown>) => void;
    provide: (key: string | symbol, value: unknown) => void;
}

export interface VueComponentHooks {
    beforeCreate?: (inst: CloverVueInstance) => void;
    created?: (inst: CloverVueInstance) => void;
    beforeRender?: (inst: CloverVueInstance) => void;
    mounted?: (inst: CloverVueInstance) => Cleanup | void;
    updated?: (inst: CloverVueInstance) => void;
    unmounted?: (inst: CloverVueInstance) => void;
}

export interface CloverVueApi {
    onApp: (cb: (app: CloverVueApp) => Cleanup | void) => Cleanup;
    onComponent: (match: VueComponentMatcher, hooks: VueComponentHooks) => Cleanup;
    getInstance: (
        el: Element | null,
        options?: { closest?: boolean; match?: VueComponentMatcher },
    ) => CloverVueInstance | null;
    forceUpdate: (match: VueComponentMatcher) => number;
}

export interface CloverChatMessageContext {
    readonly el: HTMLElement;
    readonly contentEl: HTMLElement | null;
    readonly message: Record<string, unknown> | null;
    readonly isSelf: boolean;
}

export type CloverMenuScope = "message" | "avatar" | "contact";

export interface CloverMenuItem {
    id: string;
    label: string;
    icon?: string | Node;
    danger?: boolean;
    disabled?: boolean;
    onClick: () => void | Promise<void>;
}

export type CloverMenuProvider = (target: {
    el: HTMLElement;
    message?: Record<string, unknown> | null;
}) => CloverMenuItem | CloverMenuItem[] | null;

export interface CloverChatApi {
    onMessage: (handler: (ctx: CloverChatMessageContext) => Cleanup | void) => Cleanup;
    getMessage: (el: Element | null) => Record<string, unknown> | null;
    registerMenu: (scope: CloverMenuScope, provider: CloverMenuProvider) => Cleanup;
}

export type CloverToastKind = "info" | "success" | "error";

export type CloverUiContent = Node | string | false | null | undefined;

export type CloverUiButtonVariant = "primary" | "secondary";

export type CloverUiTagColor = "blue" | "grey" | "purple" | "orange" | "mixed" | "ok" | "warn" | "error";

export interface CloverSelectOption<T extends string = string> {
    value: T;
    label: string;
}

export interface CloverUiComponents {
    group: (
        title: string,
        body: CloverUiContent[],
        options?: { extra?: CloverUiContent | CloverUiContent[]; note?: string },
    ) => HTMLElement;

    row: (options: {
        title: CloverUiContent | CloverUiContent[];
        tip?: CloverUiContent | CloverUiContent[];
        wrapTip?: boolean;
        lead?: Node;
        tail?: CloverUiContent | CloverUiContent[];
        disabled?: boolean;
    }) => HTMLElement;

    toggle: (options: {
        checked: boolean;
        disabled?: boolean;
        title?: string;
        onChange: (checked: boolean) => void;
    }) => HTMLElement;

    button: (
        label: string,
        options: {
            variant?: CloverUiButtonVariant;
            disabled?: boolean;
            title?: string;
            onClick: () => void;
        },
    ) => HTMLButtonElement;

    tag: (text: string, color?: CloverUiTagColor, title?: string) => HTMLElement;

    alert: (options: {
        tone?: "warn" | "error";
        text: CloverUiContent | CloverUiContent[];
        block?: boolean;
        onClose?: () => void;
    }) => HTMLElement;

    input: (options: {
        value: string;
        placeholder?: string;
        disabled?: boolean;
        width?: string;
        onChange: (value: string) => void;
    }) => HTMLInputElement;

    numberInput: (options: {
        value: number;
        min?: number;
        max?: number;
        step?: number;
        disabled?: boolean;
        width?: string;
        onChange: (value: number) => void;
    }) => HTMLInputElement;

    select: <T extends string = string>(options: {
        value: T;
        options: ReadonlyArray<CloverSelectOption<T>>;
        disabled?: boolean;
        title?: string;
        onChange: (value: T) => void;
    }) => HTMLElement;
}
