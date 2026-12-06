import type { CloverUiApi, SettingsPageConfig } from "../shared/settings";

function tryGetRendererUi(): CloverUiApi | undefined {
    const g = globalThis as { clovernt?: { ui?: CloverUiApi; env?: { hasUI?: boolean } } };
    if (!g.clovernt || g.clovernt.env?.hasUI === false) {
        return undefined;
    }
    return g.clovernt.ui;
}

export function registerSettingsPage(config: SettingsPageConfig): () => void {
    const ui = tryGetRendererUi();
    if (!ui || typeof ui.registerSettingsPage !== "function") {
        return () => {
        };
    }
    return ui.registerSettingsPage(config);
}

export function unregisterSettingsPage(id: string): boolean {
    const ui = tryGetRendererUi();
    if (!ui || typeof ui.unregisterSettingsPage !== "function") {
        return false;
    }
    return ui.unregisterSettingsPage(id);
}

export function openCloverSettings(target?: string): boolean {
    const ui = tryGetRendererUi();
    if (!ui || typeof ui.openSettings !== "function") {
        return false;
    }
    return ui.openSettings(target);
}
