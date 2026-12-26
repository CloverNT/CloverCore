import type { DebugCloverGlobal } from "../../debug/src/types";
import type { CommandChatModeState } from "../../protocol/src/ipc";
import type { CloverCommands, CommandChatMode } from "../../sdk/src/commands";
import type { CloverIpcApi, CloverWindowKind, CloverWindowsApi } from "../../sdk/src/shared/hooks";
import type { CloverLogger } from "../../sdk/src/shared/log";
import { app } from "electron";
import { RemoteDebugController } from "../../debug/src/controller";
import { Channel } from "../../protocol/src/ipc";
import { createCommandsFacade } from "../../sdk/src/commands";
import { errorMessage } from "../../sdk/src/shared/errors";
import { readAboutAssets } from "./assets";
import { loadBinding } from "./binding";
import { createBridgeStreamRouter, installBridgeGateway } from "./bridge-gateway";
import { broadcast, broadcastToAll, handle } from "./ipc";
import { createScopedIpcApi, installNtIpcInterceptor } from "./nt-ipc";
import { installPluginEntries } from "./plugin-entries";
import { collectPlugins, runPluginAction } from "./plugins";
import { installCloverProtocol } from "./protocol";
import { evalInRendererWindow } from "./renderer-eval";
import { buildRuntimeInfo } from "./runtime-info";
import { completeFonts, readFonts, saveFonts, settingsFile } from "./settings";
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
        commands?: CloverCommands;
        ipc?: CloverIpcApi;
        windows?: CloverWindowsApi;
    };
}).clovernt;
const logger: CloverLogger = cloverGlobal.log("clovernt-ui");
const uiSettings = settingsFile(binding.coreConfigDir);
const bridgeStreamRouter = createBridgeStreamRouter(binding);
const coreCommands = createCommandsFacade(binding.commandsForOwner("CloverCore"));

function readCommandChatModeState(): CommandChatModeState {
    const cfg = coreCommands.config();
    return {
        chatMode: cfg.chatMode,
        effectiveChatMode: coreCommands.effectiveChatMode(),
        chatEnabled: coreCommands.isChatEnabled(),
    };
}

function isCommandChatMode(value: unknown): value is CommandChatMode {
    return value === "auto" || value === "off" || value === "selfOnly" || value === "all";
}

installWindowsHook(logger);
installNtIpcInterceptor(logger);
installCloverProtocol(binding);
installBridgeGateway(binding, handle, bridgeStreamRouter);
installPluginEntries(binding, logger);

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
            return reloadWindows(filter?.kind
                ? { kind: filter.kind as CloverWindowKind }
                : undefined);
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
        onCommandConfigChanged: () => {
            broadcast(Channel.CommandChatModeChanged, readCommandChatModeState());
        },
    },
    binding.coreConfigDir,
);

remoteDebug.onStateChange(state => {
    broadcast(Channel.RemoteDebugStateChanged, state);
});

app.on("before-quit", () => {
    void remoteDebug.shutdown();
});

Object.defineProperties(cloverGlobal, {
    commands: {
        configurable: true,
        enumerable: true,
        get: () => createCommandsFacade(binding.commandsForOwner(binding.resolveCallerOwner())),
    },
    ipc: {
        configurable: true,
        enumerable: true,
        get: () => createScopedIpcApi(binding.resolveCallerOwner()),
    },
    windows: {
        configurable: true,
        enumerable: true,
        get: () => createScopedWindowsApi(binding.resolveCallerOwner()),
    },
});

binding.setContextDecorator((ctx, ownerKey, registerCleanup) => {
    ctx.commands = createCommandsFacade(binding.commandsForOwner(ownerKey));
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
handle(Channel.GetCommandChatMode, () => readCommandChatModeState());
handle(Channel.SetCommandChatMode, (_event, mode: unknown) => {
    if (!isCommandChatMode(mode)) {
        throw new TypeError("Invalid command chat mode");
    }
    const nextConfig = {
        ...coreCommands.config(),
        chatMode: mode,
    };
    coreCommands.setConfig(nextConfig, true);
    const state = readCommandChatModeState();
    broadcast(Channel.CommandChatModeChanged, state);
    return state;
});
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
