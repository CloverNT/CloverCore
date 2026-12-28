import type {
    CloverRendererContext,
    RendererPluginDefinition,
    RendererPluginHooks,
    RendererPluginSetup,
} from "../plugin";
import type { RendererCloverApi } from "../runtime";
import type {
    Cleanup,
    CloverChatApi,
    CloverChatMessageContext,
    CloverDomApi,
    CloverDomObserveOptions,
    CloverMenuItem,
    CloverMenuProvider,
    CloverMenuScope,
    CloverPageApi,
    CloverPageInfo,
    CloverSelectOption,
    CloverStoresApi,
    CloverStyleHandle,
    CloverStyleOptions,
    CloverToastKind,
    CloverUiButtonVariant,
    CloverUiComponents,
    CloverUiContent,
    CloverUiTagColor,
    CloverVueApi,
    CloverVueApp,
    CloverVueInstance,
    CloverWebpackApi,
    CloverWebpackModule,
    CloverWindowKind,
    ProtoAccessorPatch,
    ProtoMethodWrapper,
    ProtoPatch,
    RouteMatcher,
    StoreMatcher,
    VueComponentHooks,
    VueComponentMatcher,
    WaitOptions,
    WebpackExportFilter,
    WebpackExportPatchContext,
    WebpackExportPatcher,
    WebpackModuleFilter,
    WebpackTarget,
} from "../shared/hooks";
import type { CloverLogger } from "../shared/log";
import type {
    JsHookFunctionInfo,
    JsHookHandle,
    JsHookInspectReport,
    JsHookOptions,
    JsHookStatus,
} from "../clovernt.gen";
import type {
    CloverJsHook,
    JsHookBatchInlineSpec,
    JsHookIrKind,
    JsHookIrPatternStep,
    JsHookMatchPolicy,
    JsHookPatchOp,
    JsHookTarget,
    JsHookTargetQuery,
} from "../jshook";
import type {
    CloverFontsApi,
    CloverNativeSharedMemoryHandle,
    CloverRendererBridgeApi,
    CloverRuntimeApi,
} from "../shared/public";
import type { CloverUiApi } from "../shared/settings";
import { ir } from "../jshook";
import { lazySubProxy } from "../loader";
import { defineRendererPlugin } from "../plugin";
import { cloverntRenderer } from "../runtime";

export type {
    Cleanup,
    CloverChatApi,
    CloverChatMessageContext,
    CloverDomApi,
    CloverDomObserveOptions,
    CloverFontsApi,
    CloverJsHook,
    CloverLogger,
    CloverMenuItem,
    CloverMenuProvider,
    CloverMenuScope,
    CloverNativeSharedMemoryHandle,
    CloverPageApi,
    CloverPageInfo,
    CloverRendererBridgeApi,
    CloverRendererContext,
    CloverRuntimeApi,
    CloverSelectOption,
    CloverStoresApi,
    CloverStyleHandle,
    CloverStyleOptions,
    CloverToastKind,
    CloverUiApi,
    CloverUiButtonVariant,
    CloverUiComponents,
    CloverUiContent,
    CloverUiTagColor,
    CloverVueApi,
    CloverVueApp,
    CloverVueInstance,
    CloverWebpackApi,
    CloverWebpackModule,
    CloverWindowKind,
    JsHookBatchInlineSpec,
    JsHookFunctionInfo,
    JsHookHandle,
    JsHookInspectReport,
    JsHookIrKind,
    JsHookIrPatternStep,
    JsHookMatchPolicy,
    JsHookOptions,
    JsHookPatchOp,
    JsHookStatus,
    JsHookTarget,
    JsHookTargetQuery,
    ProtoAccessorPatch,
    ProtoMethodWrapper,
    ProtoPatch,
    RendererCloverApi,
    RendererPluginDefinition,
    RendererPluginHooks,
    RendererPluginSetup,
    RouteMatcher,
    StoreMatcher,
    VueComponentHooks,
    VueComponentMatcher,
    WaitOptions,
    WebpackExportFilter,
    WebpackExportPatchContext,
    WebpackExportPatcher,
    WebpackModuleFilter,
    WebpackTarget,
};

export const ui: CloverUiApi = lazySubProxy(() => cloverntRenderer.ui);
export const runtime: CloverRuntimeApi = lazySubProxy(() => cloverntRenderer.runtime);
export const fonts: CloverFontsApi = lazySubProxy(() => cloverntRenderer.fonts);
export const bridge: CloverRendererBridgeApi = lazySubProxy(() => cloverntRenderer.bridge);
export const page: CloverPageApi = lazySubProxy(() => cloverntRenderer.page);
export const dom: CloverDomApi = lazySubProxy(() => cloverntRenderer.dom);
export const webpack: CloverWebpackApi = lazySubProxy(() => cloverntRenderer.webpack);
export const stores: CloverStoresApi = lazySubProxy(() => cloverntRenderer.stores);
export const vue: CloverVueApi = lazySubProxy(() => cloverntRenderer.vue);
export const chat: CloverChatApi = lazySubProxy(() => cloverntRenderer.chat);
export const jsHook: CloverJsHook = lazySubProxy(() => cloverntRenderer.jsHook);

export function hasJsHook(): boolean {
    try {
        return Boolean(cloverntRenderer.jsHook?.status?.()?.ready);
    }
    catch {
        return false;
    }
}

export function log(scope: string): CloverLogger {
    return cloverntRenderer.log(scope);
}

export function invoke(channel: string, ...args: unknown[]): Promise<unknown> {
    return cloverntRenderer.invoke(channel, ...args);
}

export function send(channel: string, ...args: unknown[]): void {
    cloverntRenderer.send(channel, ...args);
}

export function on(channel: string, listener: (...args: unknown[]) => void): () => void {
    return cloverntRenderer.on(channel, listener);
}

export { cloverntRenderer, defineRendererPlugin, ir };
export default cloverntRenderer;
