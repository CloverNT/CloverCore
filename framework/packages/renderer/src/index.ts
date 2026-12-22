import type { CloverDomApi, CloverPageApi } from "../../sdk/src/shared/hooks";
import { injectCoreStyles } from "./core-stylesheet";
import { uiRegistry } from "./core/ui-registry";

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
    injectCoreStyles(dom);

    let settingsBootstrapPromise: Promise<typeof import("../../settings-ui/src/settings-bootstrap")> | undefined;
    const loadSettingsBootstrap = (): Promise<typeof import("../../settings-ui/src/settings-bootstrap")> => {
        settingsBootstrapPromise ??= import("../../settings-ui/src/settings-bootstrap");
        return settingsBootstrapPromise;
    };

    const ensureSettingsMounted = (): void => {
        void loadSettingsBootstrap()
            .then(mod => mod.mountSettingsWindowUi(page, dom))
            .catch((error: unknown) => {
                console.error("[CloverNT UI] settings UI initialization failed:", error);
            });
    };

    const stopHostWatch = registry.subscribe(() => {
        if (registry.host !== undefined) {
            stopHostWatch();
            void loadSettingsBootstrap()
                .then(mod => mod.registerSettingsPanelFactory())
                .catch((error: unknown) => {
                    console.error("[CloverNT UI] settings panel factory failed:", error);
                });
        }
    });

    const readyInfo = await page.whenReady();
    if (readyInfo.kind === "setting") {
        ensureSettingsMounted();
    }
    else {
        const stopRouteWatch = page.onRouteChange(info => {
            if (info.kind === "setting") {
                stopRouteWatch();
                ensureSettingsMounted();
            }
        });
    }
}

void main().catch((error: unknown) => {
    console.error("[CloverNT UI] renderer initialization failed:", error);
});
