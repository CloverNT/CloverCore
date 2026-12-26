import type { CloverPreloadContext, PreloadCloverApi } from "../../sdk/src";
import { contextBridge, ipcRenderer, type IpcRendererEvent, webFrame } from "electron";

import { fontCss, type FontSettings } from "../../protocol/src/fonts";
import { Channel, type PreloadEntry, type RendererEntry } from "../../protocol/src/ipc";
import { isTrustedOrigin } from "../../protocol/src/trust";
import { createPluginBridgeApi } from "../../renderer/src/core/plugin-bridge";
import { errorMessage, unwrapError } from "../../sdk/src/shared/errors";
import { LogLevel, type LogSink, makeLogger } from "../../sdk/src/shared/log";

declare const MAIN_WORLD_BOOTSTRAP: string;

const sink: LogSink = (level, scope, message) => ipcRenderer.send(Channel.Log, level, scope, message);

const ALLOWED_CLOVER_INVOKE = new Set<string>([
    Channel.GetRuntimeInfo,
    Channel.GetAboutAssets,
    Channel.GetPlugins,
    Channel.PluginAction,
    Channel.ReloadWindows,
    Channel.OpenTarget,
    Channel.EnsureWindowSize,
    Channel.GetGuard,
    Channel.SetGuard,
    Channel.GetRemoteDebugState,
    Channel.UpdateRemoteDebugConfig,
    Channel.RegenerateRemoteDebugToken,
    Channel.DisconnectRemoteDebugClients,
    Channel.GetCommandChatMode,
    Channel.SetCommandChatMode,
    Channel.GetFonts,
    Channel.SetFonts,
    Channel.ListSystemFonts,
    Channel.ReportPageInfo,
    Channel.BridgeInvoke,
    Channel.BridgeInvokeWire,
    Channel.BridgeSubscribe,
    Channel.BridgeUnsubscribe,
]);

const ALLOWED_CLOVER_EVENTS = new Set<string>([
    Channel.PluginsChanged,
    Channel.GuardChanged,
    Channel.RemoteDebugStateChanged,
    Channel.CommandChatModeChanged,
    Channel.FontsChanged,
    Channel.BridgeStreamBatch,
]);

const BLOCKED_INTERNAL_CHANNEL = /^(?:ELECTRON_|electron[:.]|IPC_UP_|IPC_DOWN_|___!|nodeIKernel)/i;
// eslint-disable-next-line no-control-regex -- control chars are never valid in a channel name
const CONTROL_CHAR = /[\x00-\x1F]/;

function assertAllowedChannel(channel: unknown, mode: "invoke" | "send" | "on"): asserts channel is string {
    if (typeof channel !== "string" || channel.length === 0 || channel.length > 256 || CONTROL_CHAR.test(channel)) {
        throw new Error(`Invalid IPC channel: ${String(channel)}`);
    }
    if (BLOCKED_INTERNAL_CHANNEL.test(channel)) {
        throw new Error(`IPC channel is not allowed: ${channel}`);
    }
    if (channel.startsWith("clovernt:")) {
        const allowed = mode === "invoke"
            ? ALLOWED_CLOVER_INVOKE.has(channel)
            : mode === "on" && ALLOWED_CLOVER_EVENTS.has(channel);
        if (!allowed) {
            throw new Error(`IPC channel is not allowed: ${channel}`);
        }
    }
}

const api: Omit<PreloadCloverApi, "bridge"> = {
    log: (scope: string) => makeLogger(sink, scope),
    invoke: (channel: string, ...args: unknown[]) => {
        assertAllowedChannel(channel, "invoke");
        return ipcRenderer.invoke(channel, ...args).catch((error: unknown) => {
            throw unwrapError(error);
        });
    },
    send: (channel: string, ...args: unknown[]) => {
        assertAllowedChannel(channel, "send");
        ipcRenderer.send(channel, ...args);
    },
    on: (channel: string, listener: (...args: unknown[]) => void): () => void => {
        assertAllowedChannel(channel, "on");
        if (typeof listener !== "function") {
            throw new TypeError("IPC listener must be a function");
        }
        const forward = (_event: IpcRendererEvent, ...args: unknown[]) => listener(...args);
        ipcRenderer.on(channel, forward);
        return () => void ipcRenderer.removeListener(channel, forward);
    },
};

const preloadBridge = createPluginBridgeApi({
    invoke: api.invoke,
    subscribe: api.on as Parameters<typeof createPluginBridgeApi>[0] extends infer T
        ? T extends { subscribe: infer S } ? S : never
        : never,
});

const preloadApi: PreloadCloverApi = {
    ...api,
    bridge: preloadBridge,
};

interface PreloadLifecycle {
    cleanup?: () => unknown;
    disposed: boolean;
}

const preloadLifecycles = new Map<string, PreloadLifecycle>();

function runPreloadCleanup(name: string, cleanup: () => unknown): void {
    try {
        const result = cleanup();
        if (result && typeof (result as PromiseLike<unknown>).then === "function") {
            void Promise.resolve(result).catch((error: unknown) => {
                sink(LogLevel.Error, `clovernt:${name}`, `preload cleanup failed: ${errorMessage(error)}`);
            });
        }
    }
    catch (error: unknown) {
        sink(LogLevel.Error, `clovernt:${name}`, `preload cleanup failed: ${errorMessage(error)}`);
    }
}

function registerPreloadResult(name: string, result: unknown): void {
    const state = preloadLifecycles.get(name) ?? { disposed: false };
    preloadLifecycles.set(name, state);
    const register = (cleanup: unknown): void => {
        if (typeof cleanup !== "function") {
            return;
        }
        if (state.disposed) {
            runPreloadCleanup(name, cleanup as () => unknown);
            return;
        }
        state.cleanup = cleanup as () => unknown;
    };
    if (result && typeof (result as PromiseLike<unknown>).then === "function") {
        void Promise.resolve(result).then(register, (error: unknown) => {
            sink(LogLevel.Error, `clovernt:${name}`, `preload entry failed: ${errorMessage(error)}`);
        });
        return;
    }
    register(result);
}

const trusted = isTrustedOrigin(location.origin);
// Electron extends process in preload; node:process is the bare module instance.
// eslint-disable-next-line node/prefer-global/process -- only Electron's process has isMainFrame/contextIsolated
const electronProcess = globalThis.process;
const isTopFrame = typeof electronProcess.isMainFrame === "boolean"
    ? electronProcess.isMainFrame
    : webFrame.top !== null && webFrame.top.routingId === webFrame.routingId;

if (trusted) {
    (globalThis as Record<string, unknown>).clovernt = preloadApi;
    if (isTopFrame && electronProcess.contextIsolated) {
        contextBridge.exposeInMainWorld("__clovernt_ipc__", api);
    }

    ipcRenderer.on(Channel.PreloadUnload, (_event, names: unknown) => {
        if (!Array.isArray(names)) {
            return;
        }
        for (const name of names) {
            if (typeof name !== "string") {
                continue;
            }
            const state = preloadLifecycles.get(name);
            if (!state) {
                preloadLifecycles.set(name, { disposed: true });
                continue;
            }
            state.disposed = true;
            const cleanup = state.cleanup;
            state.cleanup = undefined;
            if (cleanup) {
                runPreloadCleanup(name, cleanup);
            }
        }
    });

    if (typeof ipcRenderer.sendSync === "function") {
        try {
            const preloadEntries = ipcRenderer.sendSync(Channel.PreloadEntries) as PreloadEntry[] | undefined;
            if (Array.isArray(preloadEntries)) {
                for (const entry of preloadEntries) {
                    try {
                        const entryCtx: CloverPreloadContext = {
                            ...preloadApi,
                            name: entry.name,
                            logger: api.log(entry.name),
                        };
                        // eslint-disable-next-line no-eval -- executes main-compiled preload module graph in isolated world
                        const factory = (0, eval)(entry.code) as (req: NodeRequire, ctx: CloverPreloadContext) => unknown;

                        registerPreloadResult(entry.name, factory(require, entryCtx));
                    }
                    catch (error: unknown) {
                        sink(LogLevel.Error, `clovernt:${entry.name}`, `preload entry failed: ${errorMessage(error)}`);
                    }
                }
            }
        }
        catch (error: unknown) {
            sink(LogLevel.Error, "clovernt-preload", `loading preload entries failed: ${errorMessage(error)}`);
        }
    }
}

let fontSheet: string | undefined;
let fontsBroadcast = false;

function applyFonts(fonts: FontSettings): void {
    if (fontSheet !== undefined) {
        webFrame.removeInsertedCSS(fontSheet);
    }
    const css = fontCss(fonts);
    fontSheet = css
        ? webFrame.insertCSS(css)
        : undefined;
}

ipcRenderer.on(Channel.FontsChanged, (_event, fonts: FontSettings) => {
    fontsBroadcast = true;
    applyFonts(fonts);
});
void ipcRenderer.invoke(Channel.GetFonts).then(
    (fonts: FontSettings) => {
        if (!fontsBroadcast) {
            applyFonts(fonts);
        }
    },
    (error: unknown) => sink(LogLevel.Error, "clovernt-preload", `loading fonts failed: ${errorMessage(error)}`),
);

if (trusted && isTopFrame) {
    const bootstrapReady = webFrame.executeJavaScript(MAIN_WORLD_BOOTSTRAP).catch((error: unknown) => {
        sink(LogLevel.Error, "clovernt-preload", `main-world bootstrap failed: ${errorMessage(error)}`);
    });

    const initialEntriesReady = ipcRenderer.invoke(Channel.RendererEntries).then(
        async (entries: RendererEntry[]) => {
            await bootstrapReady;
            const payload = JSON.stringify(entries);
            await webFrame.executeJavaScript(`window.__cloverntLoadRendererEntries__?.(${payload});`).catch(
                (error: unknown) => {
                    sink(LogLevel.Error, "clovernt-preload", `executing renderer entries failed: ${errorMessage(error)}`);
                },
            );
        },
        (error: unknown) => sink(LogLevel.Error, "clovernt-preload", `loading renderer entries failed: ${errorMessage(error)}`),
    );

    let updateChain: Promise<void> = initialEntriesReady.then(() => {}, () => {});
    ipcRenderer.on(Channel.RendererPluginUpdate, (_event, update: unknown) => {
        updateChain = updateChain.then(async () => {
            const payload = JSON.stringify(update);
            await webFrame.executeJavaScript(`window.__cloverntApplyRendererUpdate__?.(${payload});`);
        }).catch((error: unknown) => {
            sink(LogLevel.Error, "clovernt-preload", `applying renderer plugin update failed: ${errorMessage(error)}`);
        });
    });
}
