import type { DebugCloverGlobal } from "../debug/types";
import type { CloverIpcApi, CloverWindowsApi } from "../sdk/shared/hooks";
import type { CloverLogger } from "../sdk/shared/log";
import { app, webContents } from "electron";
import { RpcError, RpcErrorCode } from "../debug/codec";
import { RemoteDebugController } from "../debug/controller";
import { errorMessage } from "../sdk/shared/errors";
import { Channel } from "../shared/ipc";
import { readAboutAssets } from "./assets";
import { loadBinding } from "./binding";
import { createBridgeStreamRouter, installBridgeGateway } from "./bridge-gateway";
import { broadcast, broadcastToAll, handle } from "./ipc";
import { createScopedIpcApi, installNtIpcInterceptor } from "./nt-ipc";
import { installPluginEntries } from "./plugin-entries";
import { collectPlugins, runPluginAction } from "./plugins";
import { installCloverProtocol } from "./protocol";
import { buildRuntimeInfo } from "./runtime-info";
import {
    completeFonts,
    coreConfigDirectory,
    migrateLegacyUiSettings,
    readFonts,
    saveFonts,
    settingsFile,
} from "./settings";
import { ensureSettingsWindowWidth } from "./settings-window";
import { openTarget } from "./shell";
import { listSystemFonts } from "./system-fonts";
import {
    createScopedWindowsApi,
    installWindowsHook,
    listWindows,
    reloadWindows,
    reportPageInfo,
} from "./windows";

const binding = loadBinding();
const cloverGlobal = (globalThis as unknown as {
    clovernt: DebugCloverGlobal & {
        log: (scope: string) => CloverLogger;
        ipc?: CloverIpcApi;
        windows?: CloverWindowsApi;
    };
}).clovernt;
const logger = cloverGlobal.log("clovernt-ui");
const coreConfigDir = coreConfigDirectory(binding);
const uiSettings = settingsFile(coreConfigDir);
migrateLegacyUiSettings(uiSettings, binding.coreDir);

const bridgeStreamRouter = createBridgeStreamRouter(binding);

installWindowsHook(logger);
installNtIpcInterceptor(logger);
installCloverProtocol(binding);
installBridgeGateway(binding, handle, bridgeStreamRouter);
installPluginEntries(binding, logger);

function buildRendererEvalScript(code: string, awaitPromise: boolean): string {
    const body = JSON.stringify(code);
    const asyncFlag = awaitPromise ? "true" : "false";
    return String.raw`(() => {
        const __code = ${body};
        const __await = ${asyncFlag};
        const __run = async () => {
            let __fn;
            try {
                __fn = new Function("return (" + __code + ")");
            } catch {
                __fn = __await
                    ? new Function("return (async () => {\n" + __code + "\n})()")
                    : new Function(__code);
            }
            const __res = __fn();
            return __await ? await __res : __res;
        };
        const __safe = (v, depth = 0, seen = new WeakSet()) => {
            if (v === null || typeof v === "boolean") return v;
            if (typeof v === "number") return Number.isFinite(v) ? v : { $type: "number", value: String(v) };
            if (typeof v === "string") return v.length > 65536 ? v.slice(0, 65536) + "...[truncated]" : v;
            if (typeof v === "undefined") return { $type: "undefined" };
            if (typeof v === "bigint") return { $type: "bigint", value: v.toString() };
            if (typeof v === "function") return { $type: "function", name: v.name || "anonymous" };
            if (v instanceof Error) return { $type: "error", name: v.name, message: v.message, stack: v.stack };
            if (typeof v !== "object") return String(v);
            if (seen.has(v)) return { $type: "circular" };
            if (depth >= 6) return { $type: "maxDepth", tag: Object.prototype.toString.call(v) };
            seen.add(v);
            try {
                if (Array.isArray(v)) return v.slice(0, 200).map(item => __safe(item, depth + 1, seen));
                const out = {};
                for (const k of Object.keys(v).slice(0, 100)) {
                    try { out[k] = __safe(v[k], depth + 1, seen); }
                    catch (e) { out[k] = { $type: "getterError", message: String(e) }; }
                }
                return out;
            } finally { seen.delete(v); }
        };
        return __run().then(
            value => ({ ok: true, value: __safe(value) }),
            error => ({ ok: false, error: __safe(error) }),
        );
    })()`;
}

async function evalInRendererWindow(
    windowId: number,
    code: string,
    awaitPromise: boolean,
    timeoutMs: number,
): Promise<unknown> {
    const trusted = listWindows().some(win => win.id === windowId);
    if (!trusted) {
        throw new RpcError(RpcErrorCode.ActionFailed, `Window ${windowId} not found or not trusted`);
    }
    const contents = webContents.fromId(windowId);
    if (!contents || contents.isDestroyed()) {
        throw new RpcError(RpcErrorCode.ActionFailed, `Window ${windowId} is already destroyed`);
    }
    const execPromise = contents.executeJavaScript(buildRendererEvalScript(code, awaitPromise), true) as Promise<{
        ok: boolean;
        value?: unknown;
        error?: unknown;
    }>;
    const outcome = await (timeoutMs > 0
        ? new Promise<{ ok: boolean; value?: unknown; error?: unknown }>((resolve, reject) => {
                const timer = setTimeout(() => {
                    reject(new RpcError(RpcErrorCode.Timeout, `eval.run(renderer:${windowId}) timed out after ${timeoutMs}ms`));
                }, timeoutMs);
                timer.unref();
                execPromise.then(
                    res => {
                        clearTimeout(timer);
                        resolve(res);
                    },
                    (err: unknown) => {
                        clearTimeout(timer);
                        reject(err);
                    },
                );
            })
        : execPromise);
    if (!outcome.ok) {
        const errObj = outcome.error as { message?: unknown } | undefined;
        const msg = typeof errObj?.message === "string"
            ? errObj.message
            : "Renderer eval threw an error";
        throw new RpcError(RpcErrorCode.ActionFailed, msg, outcome.error);
    }
    return outcome.value;
}

const remoteDebug = new RemoteDebugController(
    {
        mode: "desktop",
        hasUI: true,
        binding,
        cloverGlobal,
        logger: cloverGlobal.log("remote-debug"),
        listWindows: () => listWindows().map(({ id, kind, name, route, url }) => ({ id, kind, name, route, url })),
        reloadWindows: filter => {
            if (filter?.windowId !== undefined) {
                const target = listWindows().find(win => win.id === filter.windowId);
                if (!target) {
                    return 0;
                }
                target.reload();
                return 1;
            }
            if (filter?.kind) {
                return reloadWindows({ kind: filter.kind as Parameters<typeof reloadWindows>[0] extends { kind?: infer K } ? K : never });
            }
            return reloadWindows();
        },
        evalInRenderer: evalInRendererWindow,
        subscribeBridgeStream: (targetPlugin, name, onBatch) => {
            const subId = bridgeStreamRouter.subscribe(targetPlugin, name, onBatch);
            return {
                subId,
                unsubscribe: () => {
                    bridgeStreamRouter.unsubscribe(subId);
                },
            };
        },
        onPluginsChanged: () => {
            broadcast(Channel.PluginsChanged);
        },
    },
    coreConfigDir,
);

remoteDebug.onStateChange(state => {
    broadcast(Channel.RemoteDebugStateChanged, state);
});

app.on("before-quit", () => {
    void remoteDebug.shutdown();
});

const resolveOwner = (): string => binding.resolveCallerOwner?.() ?? "CloverCore";
Object.defineProperties(cloverGlobal, {
    ipc: {
        configurable: true,
        enumerable: true,
        get: () => createScopedIpcApi(resolveOwner()),
    },
    windows: {
        configurable: true,
        enumerable: true,
        get: () => createScopedWindowsApi(resolveOwner()),
    },
});

binding.setContextDecorator?.((ctx, ownerKey, registerCleanup) => {
    ctx.ipc = createScopedIpcApi(ownerKey, registerCleanup);
    ctx.windows = createScopedWindowsApi(ownerKey, registerCleanup);
});

handle(Channel.GetRuntimeInfo, () => buildRuntimeInfo(binding));
handle(Channel.GetAboutAssets, () => readAboutAssets());
handle(Channel.GetPlugins, () => collectPlugins(binding));
handle(Channel.PluginAction, (_event, request) => {
    const result = runPluginAction(binding, request);
    remoteDebug.notifyPluginsChanged(request.action === "rescan"
        ? "rescan"
        : `${request.action}:${request.name}`);
    return result;
});
handle(Channel.ReloadWindows, () => reloadWindows());
handle(Channel.OpenTarget, (_event, request) => openTarget(binding, request));
handle(Channel.EnsureWindowSize, event => ensureSettingsWindowWidth(event.sender));
handle(Channel.ReportPageInfo, (event, info) => reportPageInfo(event.sender.id, info));
handle(Channel.GetGuard, () => binding.getGuardLocked());
handle(Channel.SetGuard, async (_event, request: unknown) => {
    if (
        request === null
        || typeof request !== "object"
        || typeof (request as { families?: unknown }).families !== "number"
        || !Number.isInteger((request as { families: number }).families)
        || typeof (request as { locked?: unknown }).locked !== "boolean"
    ) {
        throw new TypeError("Invalid SetGuard request");
    }
    const { families, locked } = request as { families: number; locked: boolean };
    const result = await binding.setGuardLocked(families, locked);
    broadcast(Channel.GuardChanged, result.lockedMask);
    return result;
});
handle(Channel.GetRemoteDebugState, () => remoteDebug.getState());
handle(Channel.UpdateRemoteDebugConfig, (_event, patch: unknown) => {
    if (patch === null || typeof patch !== "object" || Array.isArray(patch)) {
        throw new TypeError("Invalid remote debug config patch");
    }
    return remoteDebug.updateConfig(patch);
});
handle(Channel.RegenerateRemoteDebugToken, () => remoteDebug.regenerateToken());
handle(Channel.DisconnectRemoteDebugClients, () => remoteDebug.disconnectAllClients());
// Every page applies the fonts, web views included.
handle(Channel.GetFonts, () => readFonts(uiSettings), { anyOrigin: true });
handle(Channel.SetFonts, async (_event, choices) => {
    const saved = await saveFonts(uiSettings, choices, listSystemFonts);
    broadcastToAll(Channel.FontsChanged, saved);
    return saved;
});
handle(Channel.ListSystemFonts, () => listSystemFonts());

void remoteDebug.init().catch((error: unknown) => {
    logger.error(`starting remote debug failed: ${errorMessage(error)}`);
});

setTimeout(() => {
    completeFonts(uiSettings, listSystemFonts).then(
        saved => saved && broadcastToAll(Channel.FontsChanged, saved),
        (error: unknown) => logger.error(`completing the font settings failed: ${errorMessage(error)}`),
    );
}, 5000);
