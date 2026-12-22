import type { Cleanup, CloverToastKind, CloverUiComponents } from "./hooks";

export type SettingsPageRenderResult = void | HTMLElement | Cleanup;

export type SettingsPagePlacement = "panel" | "sidebar";

export interface SettingsPageConfig {
    id: string;
    title: string;
    plugin?: string;
    description?: string;
    icon?: string;
    order?: number;
    placement?: SettingsPagePlacement;

    render: (container: HTMLElement) => SettingsPageRenderResult | Promise<SettingsPageRenderResult>;
}

export interface CloverPanelHandle {
    readonly title: string;
    readonly canGoBack: boolean;
    readonly route: string;

    back: () => void;

    navigate: (target: string) => void;

    onChange: (listener: () => void) => Cleanup;

    dispose: () => void;
}

export interface CloverMountOptions {
    route?: string;
}

export interface CloverSettingsHost {
    open: (target: string) => void;
}

export interface CloverHostOptions {
    about?: boolean;
}

export interface CloverUiApi {
    registerSettingsPage: (config: SettingsPageConfig) => Cleanup;

    unregisterSettingsPage: (id: string) => boolean;

    getSettingsPages: () => ReadonlyArray<SettingsPageConfig>;

    onSettingsPagesChange: (listener: (pages: ReadonlyArray<SettingsPageConfig>) => void) => Cleanup;

    isDeveloperMode: () => boolean;

    mount: (container: HTMLElement, options?: CloverMountOptions) => CloverPanelHandle;

    setHost: (host: CloverSettingsHost | null, options?: CloverHostOptions) => void;

    openSettings: (target?: string) => boolean;

    toast: (message: string, kind?: CloverToastKind, durationMs?: number) => void;

    readonly components: CloverUiComponents;
}
