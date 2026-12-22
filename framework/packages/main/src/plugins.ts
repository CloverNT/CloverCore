import type { PluginScan } from "../../protocol/src/clovernt.gen";
import type {
    PluginActionRequest,
    PluginActionResult,
    PluginDependency,
    PluginEntryKind,
    PluginItem,
    PluginKind,
} from "../../protocol/src/ipc";

import type { CloverBinding } from "./binding";
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";
import process from "node:process";
import { readPluginLogo } from "./plugin-logo";

interface ManifestUnit {
    type?: unknown;
    entry?: unknown;
    preloadEntry?: unknown;
    rendererEntry?: unknown;
    platform?: unknown;
}

interface Manifest {
    type?: unknown;
    logo?: unknown;
    entry?: string;
    preloadEntry?: string;
    rendererEntry?: string;
    plugins?: unknown;
    dependencies?: Record<string, string>;
    optionalDependencies?: Record<string, string>;
}

type StandaloneEntryKind = Exclude<PluginEntryKind, "native">;

const ENTRY_FIELDS = {
    main: "entry",
    preload: "preloadEntry",
    renderer: "rendererEntry",
} as const satisfies Record<StandaloneEntryKind, keyof Manifest>;

function resolveCurrentPlatform(): string {
    if (process.platform === "win32")
        return "windows";
    if (process.platform === "darwin")
        return "macos";
    return process.platform;
}

const CURRENT_PLATFORM = resolveCurrentPlatform();

function kindOf(type: string): PluginKind {
    if (type === "clover")
        return "native";
    if (type === "cloverjs")
        return "js";
    if (type === "clovermixed" || type === "mixed")
        return "mixed";
    return "external";
}

function supportsUnitPlatform(platform: unknown): boolean {
    if (typeof platform !== "string" || platform.length === 0 || platform === "any") {
        return true;
    }
    if (CURRENT_PLATFORM === "macos" && (platform === "macos" || platform === "darwin")) {
        return true;
    }
    return platform === CURRENT_PLATFORM;
}

function nonEmptyString(value: unknown): boolean {
    return typeof value === "string" && value.length > 0;
}

function extractEntries(manifest: Manifest, kind: PluginKind): PluginEntryKind[] {
    if (kind === "mixed" || manifest.type === "mixed") {
        if (!Array.isArray(manifest.plugins)) {
            return [];
        }
        const found = new Set<PluginEntryKind>();
        for (const raw of manifest.plugins) {
            if (raw === null || typeof raw !== "object" || Array.isArray(raw)) {
                continue;
            }
            const unit = raw as ManifestUnit;
            if (!supportsUnitPlatform(unit.platform)) {
                continue;
            }
            if (unit.type === "native") {
                if (nonEmptyString(unit.entry))
                    found.add("native");
            }
            else {
                if (nonEmptyString(unit.entry))
                    found.add("main");
                if (nonEmptyString(unit.preloadEntry))
                    found.add("preload");
                if (nonEmptyString(unit.rendererEntry))
                    found.add("renderer");
            }
        }
        return ([
            "native",
            "main",
            "preload",
            "renderer",
        ] as const).filter(entry => found.has(entry));
    }
    return (Object.keys(ENTRY_FIELDS) as StandaloneEntryKind[]).filter(entry => nonEmptyString(manifest[ENTRY_FIELDS[entry]]));
}

function dependencies(constraints: unknown, optional: boolean): PluginDependency[] {
    if (constraints === null || typeof constraints !== "object" || Array.isArray(constraints)) {
        return [];
    }
    return Object.entries(constraints as Record<string, unknown>).map(([name, version]) => ({
        name,
        version: typeof version === "string" && version.length > 0 && version !== "*"
            ? version
            : undefined,
        optional,
    }));
}

function readManifestSafe(directory: string): Manifest {
    try {
        const parsed: unknown = JSON.parse(readFileSync(join(directory, "clover.json"), "utf8"));
        if (parsed !== null && typeof parsed === "object" && !Array.isArray(parsed)) {
            return parsed;
        }
    }
    catch {
        // Fall back to scan metadata when clover.json is missing or unreadable.
    }
    return {};
}

function toItem(scan: PluginScan, pluginsDir: string): PluginItem {
    const name = scan.name.slice(scan.name.indexOf(":") + 1);
    const directory = join(pluginsDir, name);
    const manifest = readManifestSafe(directory);
    const kind = kindOf(scan.type);
    return {
        id: scan.name,
        name,
        type: scan.type,
        kind,
        version: scan.version,
        author: scan.author,
        description: scan.description,
        passive: scan.passive,
        loaded: scan.loaded,
        disabled: Boolean(scan.disabled) || existsSync(join(directory, ".disabled")),
        unloadable: scan.unloadable,
        logoDataUrl: typeof manifest.logo === "string"
            ? readPluginLogo(directory, manifest.logo)
            : undefined,
        entries: extractEntries(manifest, kind),
        dependencies: [
            ...dependencies(manifest.dependencies, false),
            ...dependencies(manifest.optionalDependencies, true),
        ],
    };
}

export function collectPlugins(binding: CloverBinding): PluginItem[] {
    return binding.pluginManager
        .scan()
        .filter(scan => !scan.builtin)
        .map(scan => toItem(scan, binding.pluginsDir))
        .sort((a, b) => Number(b.loaded && !b.disabled) - Number(a.loaded && !a.disabled)
            || Number(!b.disabled) - Number(!a.disabled)
            || a.name.localeCompare(b.name, "zh-CN"));
}

export function runPluginAction(binding: CloverBinding, request: PluginActionRequest): PluginActionResult {
    if (request === null || typeof request !== "object") {
        throw new TypeError("Invalid plugin action request");
    }
    const manager = binding.pluginManager;
    let result: PluginActionResult;
    switch (request.action) {
        case "rescan":
            result = manager.rescanWithResult();
            break;
        case "load":
        case "unload":
        case "reload":
        case "enable":
        case "disable": {
            if (typeof request.name !== "string" || request.name.length === 0) {
                throw new TypeError(`Invalid plugin name for action '${request.action}'`);
            }
            if (request.action === "load") {
                result = manager.loadWithResult(request.name);
            }
            else if (request.action === "unload") {
                result = manager.unloadWithResult(request.name);
            }
            else if (request.action === "reload") {
                result = manager.reloadWithResult(request.name);
            }
            else if (request.action === "enable") {
                result = manager.enableWithResult(request.name);
            }
            else {
                result = manager.disableWithResult(request.name);
            }
            break;
        }
        default:
            throw new TypeError(`Unsupported plugin action: ${String((request as { action?: unknown }).action)}`);
    }
    // Native result objects expose prototype getters, which IPC serialization would drop.
    return { ok: result.ok, error: result.error, count: result.count };
}
