import type { CloverFolder, CloverPluginActionResult, CloverRuntimeApi } from "../../../sdk/src/shared/public";
import { Channel, type OpenTargetRequest, type PluginActionRequest } from "../../../protocol/src/ipc";
import { errorMessage } from "../../../sdk/src/shared/errors";
import { invoke, subscribe } from "./ipc-client";

function requireId(method: string, id: unknown): string {
    if (typeof id !== "string" || !id.trim()) {
        throw new TypeError(`clovernt.runtime.${method}: id must be a non-empty string`);
    }
    return id.trim();
}

function folderRequest(target: CloverFolder): OpenTargetRequest {
    if (target === "plugins") {
        return { kind: "pluginsDir" };
    }
    if (target === "core") {
        return { kind: "coreDir" };
    }
    const plugin = (target as { plugin?: unknown } | null)?.plugin;
    if (typeof plugin === "string" && plugin.trim()) {
        return {
            kind: "plugin",
            name: plugin.trim(),
        };
    }
    throw new TypeError("clovernt.runtime.openFolder: target must be \"plugins\", \"core\" or { plugin: name }");
}

async function act(request: PluginActionRequest): Promise<CloverPluginActionResult & { count: number }> {
    const { ok, error, count } = await invoke(Channel.PluginAction, request);
    return error
        ? {
                ok,
                error: errorMessage(error),
                count,
            }
        : { ok, count };
}

async function pluginAction(
    method: string,
    action: "load" | "unload" | "reload" | "enable" | "disable",
    id: unknown,
) {
    const { ok, error } = await act({
        action,
        name: requireId(method, id),
    });
    return error
        ? { ok, error }
        : { ok };
}

export function createRuntimeApi(): CloverRuntimeApi {
    return Object.freeze({
        info: () => invoke(Channel.GetRuntimeInfo),
        plugins: () => invoke(Channel.GetPlugins),
        loadPlugin: (id: string) => pluginAction("loadPlugin", "load", id),
        unloadPlugin: (id: string) => pluginAction("unloadPlugin", "unload", id),
        reloadPlugin: (id: string) => pluginAction("reloadPlugin", "reload", id),
        enablePlugin: (id: string) => pluginAction("enablePlugin", "enable", id),
        disablePlugin: (id: string) => pluginAction("disablePlugin", "disable", id),
        rescan: () => act({ action: "rescan" }),
        async openFolder(target: CloverFolder) {
            const error = await invoke(Channel.OpenTarget, folderRequest(target));
            if (error) {
                throw new Error(errorMessage(error));
            }
        },
        onPluginsChange(listener: () => void) {
            if (typeof listener !== "function") {
                throw new TypeError("clovernt.runtime.onPluginsChange: listener must be a function");
            }
            return subscribe(Channel.PluginsChanged, () => listener());
        },
    });
}
