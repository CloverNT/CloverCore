import type { CloverLogger } from "../sdk/shared/log";
import { errorMessage } from "../sdk/shared/errors";
import { Channel } from "../shared/ipc";
import { readAboutAssets } from "./assets";
import { loadBinding } from "./binding";
import { installBridgeGateway } from "./bridge-gateway";
import { handle } from "./ipc";
import { installPluginEntries } from "./plugin-entries";
import { collectPlugins, runPluginAction } from "./plugins";
import { installCloverProtocol } from "./protocol";
import { buildRuntimeInfo } from "./runtime-info";
import { completeFonts, readFonts, saveFonts, settingsFile } from "./settings";
import { openTarget } from "./shell";
import { listSystemFonts } from "./system-fonts";
import { broadcast, broadcastToAll, ensureSettingsWindowWidth } from "./windows";

const binding = loadBinding();
const logger = (globalThis as unknown as { clovernt: { log: (scope: string) => CloverLogger } }).clovernt.log("clovernt-ui");
const uiSettings = settingsFile(binding.coreDir);

installCloverProtocol(binding);
installBridgeGateway(binding);
installPluginEntries(binding, logger);

handle(Channel.GetRuntimeInfo, () => buildRuntimeInfo(binding));
handle(Channel.GetAboutAssets, () => readAboutAssets());
handle(Channel.GetPlugins, () => collectPlugins(binding));
handle(Channel.PluginAction, (_event, request) => {
    const result = runPluginAction(binding, request);
    broadcast(Channel.PluginsChanged);
    return result;
});
handle(Channel.OpenTarget, (_event, request) => openTarget(binding, request));
handle(Channel.EnsureWindowSize, event => ensureSettingsWindowWidth(event.sender));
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
