import type { CloverIpcApi, CloverWindowsApi } from "../sdk/shared/hooks";
import type { CloverLogger } from "../sdk/shared/log";
import { errorMessage } from "../sdk/shared/errors";
import { Channel } from "../shared/ipc";
import { readAboutAssets } from "./assets";
import { loadBinding } from "./binding";
import { installBridgeGateway } from "./bridge-gateway";
import { broadcast, broadcastToAll, handle } from "./ipc";
import { createScopedIpcApi, installNtIpcInterceptor } from "./nt-ipc";
import { installPluginEntries } from "./plugin-entries";
import { collectPlugins, runPluginAction } from "./plugins";
import { installCloverProtocol } from "./protocol";
import { buildRuntimeInfo } from "./runtime-info";
import { completeFonts, readFonts, saveFonts, settingsFile } from "./settings";
import { ensureSettingsWindowWidth } from "./settings-window";
import { openTarget } from "./shell";
import { listSystemFonts } from "./system-fonts";
import {
    createScopedWindowsApi,
    installWindowsHook,
    reloadWindows,
    reportPageInfo,
} from "./windows";

const binding = loadBinding();
const cloverGlobal = (globalThis as unknown as {
    clovernt: {
        log: (scope: string) => CloverLogger;
        ipc?: CloverIpcApi;
        windows?: CloverWindowsApi;
    };
}).clovernt;
const logger = cloverGlobal.log("clovernt-ui");
const uiSettings = settingsFile(binding.coreDir);

installWindowsHook(logger);
installNtIpcInterceptor(logger);
installCloverProtocol(binding);
installBridgeGateway(binding);
installPluginEntries(binding, logger);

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
    broadcast(Channel.PluginsChanged);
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
// Every page applies the fonts, web views included.
handle(Channel.GetFonts, () => readFonts(uiSettings), { anyOrigin: true });
handle(Channel.SetFonts, async (_event, choices) => {
    const saved = await saveFonts(uiSettings, choices, listSystemFonts);
    broadcastToAll(Channel.FontsChanged, saved);
    return saved;
});
handle(Channel.ListSystemFonts, () => listSystemFonts());

setTimeout(() => {
    completeFonts(uiSettings, listSystemFonts).then(
        saved => saved && broadcastToAll(Channel.FontsChanged, saved),
        (error: unknown) => logger.error(`completing the font settings failed: ${errorMessage(error)}`),
    );
}, 5000);
