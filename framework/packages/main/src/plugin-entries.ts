import type { PreloadEntry, RendererEntry } from "../../protocol/src/ipc";
import type { CloverLogger } from "../../sdk/src/shared/log";
import type { ActiveJsUnit, CloverBinding } from "./binding";
import { existsSync, readFileSync } from "node:fs";
import { join, posix, relative } from "node:path";
import { ipcMain } from "electron";
import { Channel } from "../../protocol/src/ipc";
import { errorMessage } from "../../sdk/src/shared/errors";
import { broadcast, handle, isTrustedSender } from "./ipc";
import { detectFileFormat } from "./module-format";
import { clearNtIpcOwner } from "./nt-ipc";
import { clearPreloadCompilerCache, compilePreloadBundle } from "./preload-compiler";
import { clearWindowsOwner, reloadWindows } from "./windows";

function buildRendererEntry(unit: ActiveJsUnit, logger: CloverLogger): RendererEntry | null {
    if (!unit.rendererPath || !existsSync(unit.rendererPath)) {
        return null;
    }
    try {
        const source = readFileSync(unit.rendererPath, "utf8");
        const format = detectFileFormat(unit.rendererPath, source, {
            pluginDir: unit.directory,
            manifestFormat: unit.format,
        });
        if (format === "esm") {
            const rel = relative(unit.directory, unit.rendererPath).replaceAll("\\", "/");
            const moduleUrl = `clover://plugin/${encodeURIComponent(unit.key)}/@v${unit.epoch}/${posix.normalize(rel)}`;
            return {
                name: unit.key,
                mode: "esm",
                moduleUrl,
                epoch: unit.epoch,
            };
        }
        return {
            name: unit.key,
            mode: "script",
            source,
            epoch: unit.epoch,
        };
    }
    catch (error: unknown) {
        logger.error(`failed to read renderer entry for '${unit.key}': ${errorMessage(error)}`);
        return null;
    }
}

export function installPluginEntries(binding: CloverBinding, logger: CloverLogger): void {
    ipcMain.on(Channel.PreloadEntries, event => {
        if (!isTrustedSender(event)) {
            event.returnValue = [];
            return;
        }
        const out: PreloadEntry[] = [];
        for (const unit of binding.getActiveJsUnits()) {
            if (!unit.preloadPath) {
                continue;
            }
            try {
                const code = compilePreloadBundle({
                    ownerKey: unit.key,
                    pluginDir: unit.directory,
                    entryPath: unit.preloadPath,
                    coreDir: binding.coreDir,
                    epoch: unit.epoch,
                    manifestFormat: unit.format,
                });
                out.push({
                    name: unit.key,
                    code,
                    epoch: unit.epoch,
                });
            }
            catch (error: unknown) {
                logger.error(`failed to compile preload entry for '${unit.key}': ${errorMessage(error)}`);
            }
        }
        event.returnValue = out;
    });

    handle(Channel.RendererEntries, () => {
        const entries: RendererEntry[] = [];
        const uiScript = join(binding.coreDir, "framework", "clovernt-renderer.js");
        if (existsSync(uiScript)) {
            entries.push({
                name: "clovernt-ui",
                mode: "esm",
                moduleUrl: "clover://framework/clovernt-renderer.js",
                epoch: 0,
            });
        }
        for (const unit of binding.getActiveJsUnits()) {
            const built = buildRendererEntry(unit, logger);
            if (built) {
                entries.push(built);
            }
        }
        return entries;
    });

    let reloadScheduled = false;
    const pendingPreloadUnloads = new Set<string>();
    const scheduleReloadWindows = (): void => {
        if (reloadScheduled) {
            return;
        }
        reloadScheduled = true;
        queueMicrotask(() => {
            reloadScheduled = false;
            if (pendingPreloadUnloads.size > 0) {
                const names = [...pendingPreloadUnloads];
                pendingPreloadUnloads.clear();
                broadcast(Channel.PreloadUnload, names);
            }
            reloadWindows();
        });
    };

    binding.setLifecycleHook(ev => {
        if (ev.type === "unload") {
            clearPreloadCompilerCache(ev.key);
            clearNtIpcOwner(ev.key);
            clearWindowsOwner(ev.key);
            if (ev.hasPreload) {
                pendingPreloadUnloads.add(ev.key);
                scheduleReloadWindows();
            }
            else if (ev.hasRenderer) {
                broadcast(Channel.RendererPluginUpdate, { action: "unload", name: ev.key });
            }
            broadcast(Channel.PluginsChanged);
            return;
        }

        if (ev.type === "load") {
            if (ev.hasPreload) {
                scheduleReloadWindows();
            }
            else if (ev.hasRenderer) {
                const unit = binding.getActiveJsUnits().find(u => u.key === ev.key);
                const built = unit
                    ? buildRendererEntry(unit, logger)
                    : null;
                if (built) {
                    broadcast(Channel.RendererPluginUpdate, { action: "load", entry: built });
                }
            }
            broadcast(Channel.PluginsChanged);
        }
    });
}
