import { applyFullStylesheet, coreCss, injectCoreStyles, resolveDomApi } from "../../renderer/src/core-stylesheet";
import components from "../../renderer/src/core/styles/components.css";
import toast from "../../renderer/src/core/styles/toast.css";
import tokens from "../../renderer/src/core/styles/tokens.css";
import about from "./about/about.css";
import fonts from "./settings/styles/fonts.css";
import host from "./settings/styles/host.css";
import integration from "./settings/styles/integration.css";
import overview from "./settings/styles/overview.css";
import panel from "./settings/styles/panel.css";
import plugins from "./settings/styles/plugins.css";

export { coreCss, injectCoreStyles };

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

export function injectStyles(dom = resolveDomApi()): void {
    applyFullStylesheet(css, dom);
}
