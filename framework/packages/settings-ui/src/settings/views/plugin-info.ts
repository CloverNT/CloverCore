import type { PluginItem, PluginKind } from "../../../../protocol/src/ipc";
import type { SettingsStore } from "../store";
import { avatar, type TagColor, type Tone } from "../../../../renderer/src/core/components";
import { ICONS } from "../../../../renderer/src/core/icons";

export const KIND_STYLE: Record<PluginKind, { icon: string; tag: TagColor }> = {
    native: { icon: ICONS.nativePlugin, tag: "blue" },
    js: { icon: ICONS.jsPlugin, tag: "grey" },
    mixed: { icon: ICONS.mixedPlugin, tag: "mixed" },
    external: { icon: ICONS.externalPlugin, tag: "purple" },
};

export function kindLabel(plugin: PluginItem): string {
    if (plugin.kind === "native")
        return "Native";
    if (plugin.kind === "js")
        return "JS";
    if (plugin.kind === "mixed")
        return "Mixed";
    return plugin.type;
}

export function pluginAvatar(plugin: PluginItem): HTMLElement {
    return avatar(KIND_STYLE[plugin.kind].icon, plugin.kind, plugin.logoDataUrl);
}

export type PluginState = "on" | "pendingDisable" | "disabled" | "off" | "failed";

export const PLUGIN_STATE: Record<PluginState, { label: string; tone?: Tone }> = {
    on: { label: "已启用", tone: "ok" },
    pendingDisable: { label: "重启后禁用", tone: "warn" },
    disabled: { label: "已禁用" },
    off: { label: "未加载" },
    failed: { label: "加载失败", tone: "error" },
};

export function pluginState(plugin: PluginItem, store: SettingsStore): PluginState {
    if (plugin.loaded && plugin.disabled) {
        return "pendingDisable";
    }
    if (plugin.loaded) {
        return "on";
    }
    if (store.pluginErrors.has(plugin.id)) {
        return "failed";
    }
    return plugin.disabled
        ? "disabled"
        : "off";
}
