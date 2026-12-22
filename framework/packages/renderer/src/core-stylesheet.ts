import type { CloverDomApi, CloverStyleHandle } from "../../sdk/src/shared/hooks";
import components from "./core/styles/components.css";
import toast from "./core/styles/toast.css";
import tokens from "./core/styles/tokens.css";

const UI_STYLE_ID = "ui-styles";

export const coreCss = [
    tokens,
    components,
    toast,
].join("\n");

let styleHandle: CloverStyleHandle | undefined;
let fullStylesApplied = false;

export function resolveDomApi(): CloverDomApi | undefined {
    const g = globalThis as unknown as { clovernt?: { dom?: CloverDomApi } };
    return g.clovernt?.dom;
}

export function injectCoreStyles(dom = resolveDomApi()): void {
    if (styleHandle || !dom) {
        return;
    }
    styleHandle = dom.injectStyle(coreCss, { id: UI_STYLE_ID });
}

export function applyFullStylesheet(fullCss: string, dom = resolveDomApi()): void {
    if (fullStylesApplied || !dom) {
        return;
    }
    fullStylesApplied = true;
    if (styleHandle) {
        styleHandle.update(fullCss);
    }
    else {
        styleHandle = dom.injectStyle(fullCss, { id: UI_STYLE_ID });
    }
}
