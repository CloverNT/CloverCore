import type { CloverDomApi, CloverPageApi } from "../../sdk/src/shared/hooks";
import { uiRegistry } from "../../renderer/src/core/ui-registry";
import { SettingsHost } from "./settings/host";
import { mountPanel } from "./settings/mount";
import { injectStyles } from "./stylesheet";

const SETTINGS_LAYOUT_OBSERVED_SELECTORS = [
    ".setting-layout .setting-tab .nav-bar",
    ".setting-layout .setting-tab .nav-bar > .nav-item:not(.clovernt-nav-item)",
    ".setting-layout .setting-main",
    ".setting-layout .setting-main > .setting-title:not(.clovernt-setting-title)",
    ".setting-layout .setting-main > .wrapper:not(.clovernt-host-wrapper)",
    ".setting-layout .setting-main > .wrapper:not(.clovernt-host-wrapper) .q-scroll-view > *",
].join(", ");

let panelRegistered = false;
let settingsMounted = false;

export function registerSettingsPanelFactory(): void {
    if (panelRegistered) {
        return;
    }
    panelRegistered = true;
    uiRegistry().setPanelFactory(mountPanel);
}

export function mountSettingsWindowUi(page: CloverPageApi, dom: CloverDomApi): void {
    registerSettingsPanelFactory();
    if (settingsMounted) {
        return;
    }
    settingsMounted = true;
    injectStyles(dom);

    const registry = uiRegistry();
    let scheduled = false;
    let aboutInstance: { sync: () => void } | undefined;
    let aboutLoadPromise: Promise<void> | undefined;

    const host = new SettingsHost(schedule);

    function schedule(): void {
        if (!scheduled) {
            scheduled = true;
            requestAnimationFrame(() => {
                scheduled = false;
                host.sync();
                aboutInstance?.sync();
            });
        }
    }

    // Lazily load the About page (PolarLight + WebGL2 3D ModelViewer) only when the user actually opens the About container.
    const stopAboutWatch = dom.observe(".setting-main .about-container", () => {
        if (aboutLoadPromise) {
            schedule();
            return;
        }
        stopAboutWatch();
        aboutLoadPromise = import("./about")
            .then(({ AboutPage }) => {
                const about = new AboutPage();
                aboutInstance = about;
                about.observe(dom);
                schedule();
            })
            .catch((error: unknown) => {
                console.error("[CloverNT UI] failed to load About page module:", error);
            });
    });

    registry.subscribe(schedule);
    dom.observe(SETTINGS_LAYOUT_OBSERVED_SELECTORS, () => {
        schedule();
        return () => schedule();
    });
    page.onRouteChange(
        () => {
            host.leave();
            schedule();
        },
        { immediate: false },
    );
    schedule();
}
