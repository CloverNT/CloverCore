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
} from "../../sdk/shared/hooks";
import type { CloverLogger } from "../../sdk/shared/log";
import type { CloverFontsApi, CloverRendererBridgeApi, CloverRuntimeApi } from "../../sdk/shared/public";
import type { CloverUiApi } from "../../sdk/shared/settings";
import type {
    CloverRendererContext,
    RendererPluginDefinition,
    RendererPluginHooks,
    RendererPluginSetup,
} from "../plugin";
import type { RendererCloverApi } from "../runtime";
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
    CloverLogger,
    CloverMenuItem,
    CloverMenuProvider,
    CloverMenuScope,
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

export { cloverntRenderer, defineRendererPlugin };
export default cloverntRenderer;
