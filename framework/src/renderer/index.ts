import type { HostEnvironment } from "../clovernt.gen";
import { AboutPage } from "./about";
import { createFontsApi } from "./core/fonts-api";
import { createPluginBridgeApi } from "./core/plugin-bridge";
import { createRuntimeApi } from "./core/runtime-api";
import { createUiApi } from "./core/ui-api";
import { uiRegistry } from "./core/ui-registry";
import { SettingsHost } from "./settings/host";
import { mountPanel } from "./settings/mount";
import { injectStyles } from "./stylesheet";

/** What plugins reach through `globalThis.clovernt` in the renderer. */
function publishClovernt(): void {
    const ui = createUiApi();
    (globalThis as Record<string, unknown>).clovernt = {
        env: { hasUI: true } as unknown as HostEnvironment,
        ui,
        runtime: createRuntimeApi(),
        fonts: createFontsApi(),
        bridge: createPluginBridgeApi(),
        // Kept for page scripts that call the history-style name.
        openSettings: (target = "overview") => ui.openSettings(target),
    };
}

interface WindowType {
    windowName: string;
}

async function main(): Promise<void> {
    publishClovernt();
    const registry = uiRegistry();
    registry.setPanelFactory(mountPanel);
    const ensureWindowType = (window as unknown as { waitForWindowTypeEnsure?: () => Promise<WindowType> })
        .waitForWindowTypeEnsure;
    if ((await ensureWindowType?.())?.windowName !== "SettingWindow") {
        return;
    }
    injectStyles();
    const about = new AboutPage();
    let scheduled = false;
    const host = new SettingsHost(schedule);
    function schedule(): void {
        if (!scheduled) {
            scheduled = true;
            requestAnimationFrame(() => {
                scheduled = false;
                host.sync();
                about.sync();
            });
        }
    }
    registry.subscribe(schedule);
    new MutationObserver(schedule).observe(document, { childList: true, subtree: true });
    addEventListener("hashchange", () => host.leave());
    schedule();
}

void main().catch((error: unknown) => {
    console.error("[CloverNT UI] renderer initialization failed:", error);
});
