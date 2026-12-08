import type { CloverDomApi, CloverPageApi } from "../sdk/shared/hooks";
import { AboutPage } from "./about";
import { uiRegistry } from "./core/ui-registry";
import { SettingsHost } from "./settings/host";
import { mountPanel } from "./settings/mount";
import { injectCoreStyles, injectStyles } from "./stylesheet";

const SETTINGS_LAYOUT_OBSERVED_SELECTORS = [
    ".setting-layout .setting-tab .nav-bar",
    ".setting-layout .setting-tab .nav-bar > .nav-item:not(.clovernt-nav-item)",
    ".setting-layout .setting-main",
    ".setting-layout .setting-main > .setting-title:not(.clovernt-setting-title)",
    ".setting-layout .setting-main > .wrapper:not(.clovernt-host-wrapper)",
    ".setting-layout .setting-main > .wrapper:not(.clovernt-host-wrapper) .q-scroll-view > *",
].join(", ");

async function main(): Promise<void> {
    const clovernt = (globalThis as unknown as {
        clovernt?: {
            page: CloverPageApi;
            dom: CloverDomApi;
        };
    }).clovernt;
    if (!clovernt) {
        return;
    }
    const { page, dom } = clovernt;
    const registry = uiRegistry();
    registry.setPanelFactory(mountPanel);
    injectCoreStyles(dom);

    let settingsMounted = false;
    const mountSettingsWindowUi = (): void => {
        if (settingsMounted) {
            return;
        }
        settingsMounted = true;
        injectStyles(dom);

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
        about.observe(dom);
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
    };

    const readyInfo = await page.whenReady();
    if (readyInfo.kind === "setting") {
        mountSettingsWindowUi();
    }
    else {
        const stopRouteWatch = page.onRouteChange(info => {
            if (info.kind === "setting") {
                stopRouteWatch();
                mountSettingsWindowUi();
            }
        });
    }
}

void main().catch((error: unknown) => {
    console.error("[CloverNT UI] renderer initialization failed:", error);
});
