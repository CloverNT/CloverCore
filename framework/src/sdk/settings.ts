import type { CloverUiApi, SettingsPageConfig } from "./shared/settings";

function rendererUi(): CloverUiApi | undefined {
    return (globalThis as { clovernt?: { ui?: CloverUiApi } }).clovernt?.ui;
}

export function registerSettingsPage(config: SettingsPageConfig): () => void {
    const ui = rendererUi();
    if (!ui || typeof ui.registerSettingsPage !== "function") {
        return () => {
        };
    }
    return ui.registerSettingsPage(config);
}

export function unregisterSettingsPage(id: string): boolean {
    const ui = rendererUi();
    if (!ui || typeof ui.unregisterSettingsPage !== "function") {
        return false;
    }
    return ui.unregisterSettingsPage(id);
}

export function openCloverSettings(target?: string): boolean {
    const ui = rendererUi();
    if (!ui || typeof ui.openSettings !== "function") {
        return false;
    }
    return ui.openSettings(target);
}
