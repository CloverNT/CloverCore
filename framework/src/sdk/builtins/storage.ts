import type { PluginConfig, PluginStorage } from "../../clovernt.gen";
import type { TypedPluginConfig } from "../plugin";
import type { MainCloverApi } from "../runtime";
import { clovernt } from "../runtime";

export type { PluginConfig, PluginStorage, TypedPluginConfig };

export function storage(pluginName?: string): PluginStorage {
    return pluginName === undefined
        ? clovernt.storage()
        : clovernt.storage(pluginName);
}

export const config: MainCloverApi["config"] = (
    pluginNameOrDefaults?: string | Record<string, unknown>,
    defaults?: Record<string, unknown>,
) => {
    if (typeof pluginNameOrDefaults === "string") {
        return clovernt.config(pluginNameOrDefaults, defaults);
    }
    if (pluginNameOrDefaults !== undefined) {
        return clovernt.config(pluginNameOrDefaults);
    }
    return clovernt.config();
};

const storageApi = { storage, config };
export default storageApi;
