import type { CloverDomApi, CloverStyleHandle } from "../sdk/shared/hooks";
import about from "./about/about.css";
import components from "./core/styles/components.css";
import toast from "./core/styles/toast.css";
import tokens from "./core/styles/tokens.css";
import fonts from "./settings/styles/fonts.css";
import host from "./settings/styles/host.css";
import integration from "./settings/styles/integration.css";
import overview from "./settings/styles/overview.css";
import panel from "./settings/styles/panel.css";
import plugins from "./settings/styles/plugins.css";

const UI_STYLE_ID = "ui-styles";

export const coreCss = [
    tokens,
    components,
    toast,
].join("\n");

export const css = [
    tokens,
    host,
    components,
    panel,
    overview,
    plugins,
    fonts,
    about,
    toast,
    integration,
].join("\n");

let styleHandle: CloverStyleHandle | undefined;
let fullStylesApplied = false;

function resolveDomApi(): CloverDomApi | undefined {
    const g = globalThis as unknown as { clovernt?: { dom?: CloverDomApi } };
    return g.clovernt?.dom;
}

export function injectCoreStyles(dom = resolveDomApi()): void {
    if (styleHandle || !dom) {
        return;
    }
    styleHandle = dom.injectStyle(coreCss, { id: UI_STYLE_ID });
}

export function injectStyles(dom = resolveDomApi()): void {
    if (fullStylesApplied || !dom) {
        return;
    }
    fullStylesApplied = true;
    if (styleHandle) {
        styleHandle.update(css);
    }
    else {
        styleHandle = dom.injectStyle(css, { id: UI_STYLE_ID });
    }
}
