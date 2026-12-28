import type { CommandOriginInput, MessageSegment } from "../../protocol/src/clovernt.gen";
import type { CommandConfig } from "../../sdk/src/commands";
import type { DebugSessionHub } from "./types";
import type { WsConnection } from "./ws-server";
import { Buffer } from "node:buffer";
import { createRequire } from "node:module";
import { release } from "node:os";
import process from "node:process";
import vm from "node:vm";
import { collectPlugins, runPluginAction } from "../../main/src/plugins";
import {
    GuardFamily,
    isPatchGuardActive,
    isPatchGuardEnabledNext,
    isPatchGuardRestartPending,
} from "../../protocol/src/guard";
import { REMOTE_DEBUG_PROTOCOL_VERSION } from "../../protocol/src/remote-debug";
import { errorMessage } from "../../sdk/src/shared/errors";
import {
    deserializeValue,
    makeErrorResponse,
    makeNotification,
    makeResultResponse,
    parseJsonRpcMessage,
    RpcError,
    RpcErrorCode,
} from "./codec";

const PACKET_TOPIC_MAP: Record<string, string> = {
    "sso-send": "clovernt:packet-send",
    "sso-recv": "clovernt:packet-recv",
    "o3-send": "clovernt:o3-send",
    "o3-recv": "clovernt:o3-recv",
    credential: "clovernt:credential",
};

const CAPABILITIES = [
    "runtime",
    "plugins",
    "windows",
    "logs",
    "eval",
    "events",
    "commands",
    "bridge",
    "jsHook",
    "nt",
    "packet",
] as const;

type MethodHandler = (params: Record<string, unknown>, session: ClientSession) => unknown | Promise<unknown>;

function asParams(raw: unknown): Record<string, unknown> {
    if (raw === undefined || raw === null) {
        return {};
    }
    if (typeof raw !== "object" || Array.isArray(raw)) {
        throw new RpcError(RpcErrorCode.InvalidParams, "params must be a JSON object");
    }
    return raw as Record<string, unknown>;
}

function requireString(params: Record<string, unknown>, key: string): string {
    const val = params[key];
    if (typeof val !== "string" || val.length === 0) {
        throw new RpcError(RpcErrorCode.InvalidParams, `'${key}' must be a non-empty string`);
    }
    return val;
}

function optionalString(params: Record<string, unknown>, key: string): string | undefined {
    const val = params[key];
    if (val === undefined || val === null) {
        return undefined;
    }
    if (typeof val !== "string") {
        throw new RpcError(RpcErrorCode.InvalidParams, `'${key}' must be a string`);
    }
    return val;
}

function optionalNumber(params: Record<string, unknown>, key: string, fallback: number): number {
    const val = params[key];
    if (val === undefined || val === null) {
        return fallback;
    }
    if (typeof val !== "number" || !Number.isFinite(val)) {
        throw new RpcError(RpcErrorCode.InvalidParams, `'${key}' must be a finite number`);
    }
    return val;
}

function optionalBoolean(params: Record<string, unknown>, key: string, fallback: boolean): boolean {
    const val = params[key];
    if (val === undefined || val === null) {
        return fallback;
    }
    if (typeof val !== "boolean") {
        throw new RpcError(RpcErrorCode.InvalidParams, `'${key}' must be a boolean`);
    }
    return val;
}

function parseOptionalCommandOrigin(raw: unknown): CommandOriginInput | undefined {
    if (raw === undefined || raw === null) {
        return undefined;
    }
    if (typeof raw !== "object" || Array.isArray(raw)) {
        throw new RpcError(RpcErrorCode.InvalidParams, "'origin' must be a JSON object");
    }
    return deserializeValue(raw) as CommandOriginInput;
}

function decodeBytesParam(params: Record<string, unknown>, key: string): Uint8Array {
    const val = params[key];
    if (typeof val === "string") {
        const encoding = params.encoding === "hex"
            ? "hex"
            : "base64";
        return new Uint8Array(Buffer.from(val, encoding));
    }
    if (val instanceof Uint8Array) {
        return val;
    }
    if (val !== null && typeof val === "object") {
        const revived = deserializeValue(val);
        if (revived instanceof Uint8Array) {
            return revived;
        }
    }
    throw new RpcError(RpcErrorCode.InvalidParams, `'${key}' must be a base64/hex string or bytes object`);
}

function withTimeout<T>(promise: Promise<T>, timeoutMs: number, label: string): Promise<T> {
    if (timeoutMs <= 0) {
        return promise;
    }
    return new Promise<T>((resolve, reject) => {
        const timer = setTimeout(() => {
            reject(new RpcError(RpcErrorCode.Timeout, `${label} timed out after ${timeoutMs}ms`));
        }, timeoutMs);
        timer.unref();
        promise.then(
            value => {
                clearTimeout(timer);
                resolve(value);
            },
            (error: unknown) => {
                clearTimeout(timer);
                reject(error);
            },
        );
    });
}

function collectObjectMethodNames(target: unknown): string[] {
    if (target === null || typeof target !== "object") {
        return [];
    }
    const names = new Set<string>();
    const addFrom = (obj: object): void => {
        for (const name of Object.getOwnPropertyNames(obj)) {
            if (name === "constructor" || name.startsWith("_")) {
                continue;
            }
            try {
                const desc = Object.getOwnPropertyDescriptor(obj, name);
                if (desc && typeof desc.value === "function") {
                    names.add(name);
                }
            }
            catch {
                // Skip inaccessible descriptors.
            }
        }
    };
    addFrom(target);
    const proto = Object.getPrototypeOf(target) as object | null;
    if (proto && proto !== Object.prototype) {
        addFrom(proto);
    }
    return [...names].sort();
}

function parseLogLevel(raw: unknown, fallback: number): number {
    if (raw === undefined || raw === null) {
        return fallback;
    }
    if (typeof raw === "number" && Number.isInteger(raw) && raw >= 0 && raw <= 4) {
        return raw;
    }
    if (typeof raw === "string") {
        const map: Record<string, number> = {
            debug: 0,
            dbg: 0,
            info: 1,
            inf: 1,
            warn: 2,
            warning: 2,
            wrn: 2,
            error: 3,
            err: 3,
            fatal: 4,
            ftl: 4,
        };
        const mapped = map[raw.trim().toLowerCase()];
        if (mapped !== undefined) {
            return mapped;
        }
    }
    throw new RpcError(RpcErrorCode.InvalidParams, "Invalid log level (expected 0..4 or debug/info/warn/error/fatal)");
}

export class ClientSession {
    readonly conn: WsConnection;
    readonly hub: DebugSessionHub;
    private readonly cleanups = new Map<string, () => void>();
    private nextLocalId = 1;
    private disposed = false;

    constructor(conn: WsConnection, hub: DebugSessionHub) {
        this.conn = conn;
        this.hub = hub;
    }

    registerCleanup(category: string, cleanup: () => void): number {
        const id = this.nextLocalId++;
        this.cleanups.set(`${category}:${id}`, cleanup);
        return id;
    }

    removeCleanup(category: string, id: number): boolean {
        const key = `${category}:${id}`;
        const cleanup = this.cleanups.get(key);
        if (!cleanup) {
            return false;
        }
        this.cleanups.delete(key);
        try {
            cleanup();
        }
        catch {
            // Ignore teardown errors.
        }
        return true;
    }

    notify(method: string, params?: unknown): void {
        if (this.disposed || !this.conn.open) {
            return;
        }
        this.conn.sendJson(makeNotification(method, params));
    }

    dispose(): void {
        if (this.disposed) {
            return;
        }
        this.disposed = true;
        for (const cleanup of [
            ...this.cleanups.values(),
        ]) {
            try {
                cleanup();
            }
            catch {
                // Best-effort cleanup on disconnect.
            }
        }
        this.cleanups.clear();
    }
}

export function createMethodHandlers(hub: DebugSessionHub): Map<string, MethodHandler> {
    const { adapter } = hub;
    const { binding, cloverGlobal } = adapter;
    const handlers = new Map<string, MethodHandler>();

    const register = (method: string, fn: MethodHandler): void => {
        handlers.set(method, fn);
    };

    // --- meta ---
    register("debug.hello", () => ({
        protocolVersion: REMOTE_DEBUG_PROTOCOL_VERSION,
        mode: adapter.mode,
        hasUI: adapter.hasUI,
        version: binding.version,
        capabilities: CAPABILITIES,
        methods: [
            ...handlers.keys(),
        ].sort(),
    }));

    register("debug.ping", () => ({
        pong: true,
        timestampMs: Date.now(),
    }));

    // --- runtime ---
    register("runtime.info", () => {
        const { electron, chrome, node, v8 } = process.versions;
        return {
            mode: adapter.mode,
            hasUI: adapter.hasUI,
            version: binding.version,
            loaderVersion: binding.loaderVersion,
            qqVersion: binding.qqVersion,
            coreDir: binding.coreDir,
            pluginsDir: binding.pluginsDir,
            configDir: binding.configDir,
            dataDir: binding.dataDir,
            coreConfigDir: binding.coreConfigDir,
            coreDataDir: binding.coreDataDir,
            logsDir: cloverGlobal.env.logsDir,
            platform: process.platform,
            arch: process.arch,
            osRelease: release(),
            pid: process.pid,
            uptimeSec: Math.floor(process.uptime()),
            packetReady: cloverGlobal.packet.ready(),
            versions: { electron, chrome, node, v8 },
        };
    });

    register("runtime.guard", () => {
        const mask = binding.getGuardLocked();
        const available = mask !== null;
        return {
            available,
            lockedMask: mask,
            packetLocked: available
                ? (mask & GuardFamily.Packet) !== 0
                : null,
            credentialLocked: available
                ? (mask & GuardFamily.Credential) !== 0
                : null,
            patchGuardActive: available
                ? isPatchGuardActive(mask)
                : null,
            patchGuardEnabledNext: available
                ? isPatchGuardEnabledNext(mask)
                : null,
            patchGuardRestartPending: available
                ? isPatchGuardRestartPending(mask)
                : null,
        };
    });

    // --- plugins ---
    register("plugins.list", params => {
        const includeLogo = optionalBoolean(params, "includeLogo", false);
        const items = collectPlugins(binding);
        if (includeLogo) {
            return items;
        }
        return items.map(({ logoDataUrl: _logo, ...rest }) => rest);
    });

    register("plugins.get", params => {
        const query = requireString(params, "name");
        const includeLogo = optionalBoolean(params, "includeLogo", false);
        const items = collectPlugins(binding);
        const found = items.find(item => item.id === query || item.name === query);
        if (!found) {
            throw new RpcError(RpcErrorCode.ActionFailed, `Plugin '${query}' not found`);
        }
        const activeUnits = binding.getActiveJsUnits().filter(
            unit => unit.name === found.name || unit.key === found.id || unit.key.startsWith(`${found.name}#`),
        );
        const { logoDataUrl, ...rest } = found;
        return {
            ...rest,
            ...includeLogo && logoDataUrl
                ? { logoDataUrl }
                : {},
            activeJsUnits: activeUnits,
        };
    });

    for (const action of [
        "load",
        "unload",
        "reload",
        "enable",
        "disable",
    ] as const) {
        register(`plugins.${action}`, params => {
            const name = requireString(params, "name");
            const result = runPluginAction(binding, { action, name });
            hub.notifyPluginsChanged(`${action}:${name}`);
            return result;
        });
    }

    register("plugins.rescan", () => {
        const result = runPluginAction(binding, { action: "rescan" });
        hub.notifyPluginsChanged("rescan");
        return result;
    });

    register("plugins.subscribe", (_params, session) => {
        const hubSubId = hub.subscribePlugins(session.conn);
        const id = session.registerCleanup("plugins", () => hub.unsubscribePlugins(session.conn, hubSubId));
        return { subscriptionId: id };
    });

    register("plugins.unsubscribe", (params, session) => {
        const id = optionalNumber(params, "subscriptionId", -1);
        return {
            unsubscribed: session.removeCleanup("plugins", id),
        };
    });

    // --- windows ---
    register("windows.list", params => {
        const kind = optionalString(params, "kind");
        const list = adapter.listWindows();
        return kind
            ? list.filter(win => win.kind === kind)
            : list;
    });

    register("windows.reload", params => {
        const windowId = params.windowId === undefined
            ? undefined
            : optionalNumber(params, "windowId", -1);
        const kind = optionalString(params, "kind");
        const reloaded = adapter.reloadWindows({ windowId, kind });
        return { reloaded };
    });

    // --- logs ---
    register("logs.recent", params => {
        const limit = Math.max(1, Math.min(500, Math.floor(optionalNumber(params, "limit", 100))));
        const minLevel = parseLogLevel(params.minLevel, 0);
        const titleFilter = optionalString(params, "title");
        const records = hub.getRecentLogs(limit);
        return records.filter(entry => entry.level >= minLevel && (!titleFilter || entry.title === titleFilter));
    });

    register("logs.subscribe", (params, session) => {
        const minLevel = parseLogLevel(params.minLevel, 0);
        let titles: Set<string> | undefined;
        if (Array.isArray(params.titles)) {
            titles = new Set(params.titles.filter((item): item is string => typeof item === "string" && item.length > 0));
        }
        else if (typeof params.title === "string" && params.title.length > 0) {
            titles = new Set([params.title]);
        }
        const hubSubId = hub.subscribeLogs(session.conn, { minLevel, titles });
        const id = session.registerCleanup("logs", () => hub.unsubscribeLogs(session.conn, hubSubId));
        return { subscriptionId: id };
    });

    register("logs.unsubscribe", (params, session) => {
        const id = optionalNumber(params, "subscriptionId", -1);
        return {
            unsubscribed: session.removeCleanup("logs", id),
        };
    });

    register("logs.listLoggers", () => binding.listLoggers());

    register("logs.setLevel", params => {
        const title = requireString(params, "title");
        const level = parseLogLevel(params.level, 1);
        const updated = binding.setLoggerLevel(title, level);
        return { updated, title, level };
    });

    // --- eval ---
    register("eval.run", async params => {
        const target = optionalString(params, "target") ?? "main";
        const code = requireString(params, "code");
        const awaitPromise = optionalBoolean(params, "awaitPromise", true);
        const timeoutMs = Math.max(0, Math.min(120_000, Math.floor(optionalNumber(params, "timeoutMs", 10_000))));

        if (target === "renderer") {
            if (!adapter.hasUI) {
                throw new RpcError(RpcErrorCode.Unavailable, "Headless mode does not have renderer windows");
            }
            const windowId = optionalNumber(params, "windowId", -1);
            if (windowId < 0) {
                throw new RpcError(RpcErrorCode.InvalidParams, "'windowId' is required when target is 'renderer'");
            }
            const value = await adapter.evalInRenderer(windowId, code, awaitPromise, timeoutMs);
            return { target: "renderer", windowId, value };
        }

        if (target !== "main") {
            throw new RpcError(RpcErrorCode.InvalidParams, `'target' must be 'main' or 'renderer'`);
        }

        const evalRequire = createRequire(`${binding.coreDir}/clover.json`);
        const evalGlobals: Record<string, unknown> = {
            clovernt: cloverGlobal,
            binding,
            process,
            Buffer,
            require: evalRequire,
            windows: {
                list: () => adapter.listWindows(),
                reload: (filter?: { windowId?: number; kind?: string }) => adapter.reloadWindows(filter),
            },
        };

        const runMain = async (): Promise<unknown> => {
            const wrapped = awaitPromise
                ? `(async (clovernt, binding, process, Buffer, require, windows) => {\n${code}\n})`
                : `((clovernt, binding, process, Buffer, require, windows) => {\n${code}\n})`;
            // First try expression form so simple REPL snippets like `1 + 1` or `clovernt.version` return directly.
            const exprWrapped = awaitPromise
                ? `(async (clovernt, binding, process, Buffer, require, windows) => (\n${code}\n))`
                : `((clovernt, binding, process, Buffer, require, windows) => (\n${code}\n))`;
            let fn: (...args: unknown[]) => unknown;
            try {
                fn = vm.runInThisContext(exprWrapped, { filename: "clovernt-remote-eval.js", timeout: timeoutMs || undefined }) as (...args: unknown[]) => unknown;
            }
            catch {
                fn = vm.runInThisContext(wrapped, { filename: "clovernt-remote-eval.js", timeout: timeoutMs || undefined }) as (...args: unknown[]) => unknown;
            }
            const result = fn(
                evalGlobals.clovernt,
                evalGlobals.binding,
                evalGlobals.process,
                evalGlobals.Buffer,
                evalGlobals.require,
                evalGlobals.windows,
            );
            return awaitPromise
                ? await result
                : result;
        };

        const value = await withTimeout(runMain(), timeoutMs, "eval.run(main)");
        return { target: "main", value };
    });

    // --- events ---
    register("events.topics", () => binding.inspectEvents());

    register("events.subscribe", (params, session) => {
        const { events } = cloverGlobal;
        const topic = requireString(params, "topic");
        let localId = 0;
        const subId = events.monitor(topic, (...eventArgs: unknown[]) => {
            session.notify("events.message", {
                subscriptionId: localId,
                topic,
                timestampMs: Date.now(),
                args: eventArgs,
            });
        });
        localId = session.registerCleanup("events", () => {
            events.off(subId);
        });
        return { subscriptionId: localId, topic };
    });

    register("events.unsubscribe", (params, session) => {
        const id = optionalNumber(params, "subscriptionId", -1);
        return {
            unsubscribed: session.removeCleanup("events", id),
        };
    });

    register("events.emit", params => {
        const topic = requireString(params, "topic");
        const rawArgs = Array.isArray(params.args)
            ? params.args.map(arg => deserializeValue(arg))
            : [];
        const delivered = cloverGlobal.events.emit(topic, ...rawArgs);
        return { delivered, topic };
    });

    // --- commands ---
    const requireCommands = () => {
        if (!cloverGlobal.commands) {
            throw new RpcError(RpcErrorCode.Unavailable, "Commands API is not available");
        }
        return cloverGlobal.commands;
    };

    register("commands.list", params => {
        const commands = requireCommands();
        const origin = parseOptionalCommandOrigin(params.origin);
        return commands.list(origin);
    });

    register("commands.exec", params => {
        const commands = requireCommands();
        const rawOrigin = parseOptionalCommandOrigin(params.origin);
        const origin: CommandOriginInput = {
            kind: "remoteDebug",
            ...rawOrigin,
        };
        if (Array.isArray(params.segments)) {
            const segments = params.segments.map(seg => deserializeValue(seg)) as MessageSegment[];
            return commands.executeSegments(segments, origin);
        }
        const line = requireString(params, "line");
        return commands.execute(line, origin);
    });

    register("commands.complete", params => {
        const commands = requireCommands();
        const line = typeof params.line === "string"
            ? params.line
            : "";
        const cursor = params.cursor === undefined
            ? undefined
            : Math.max(0, Math.floor(optionalNumber(params, "cursor", line.length)));
        const origin = parseOptionalCommandOrigin(params.origin);
        return commands.complete(line, cursor, origin);
    });

    register("commands.softEnums", () => {
        const commands = requireCommands();
        return commands.listSoftEnums();
    });

    register("commands.status", () => {
        const commands = requireCommands();
        const config = commands.config();
        return {
            chatMode: config.chatMode,
            effectiveChatMode: commands.effectiveChatMode(),
            chatEnabled: commands.isChatEnabled(),
            config,
        };
    });

    register("commands.setChatMode", params => {
        const commands = requireCommands();
        const mode = requireString(params, "chatMode");
        if (mode !== "auto" && mode !== "off" && mode !== "selfOnly" && mode !== "all") {
            throw new RpcError(
                RpcErrorCode.InvalidParams,
                "'chatMode' must be one of: auto, off, selfOnly, all",
            );
        }
        const persist = optionalBoolean(params, "persist", true);
        const nextConfig: CommandConfig = {
            ...commands.config(),
            chatMode: mode,
        };
        commands.setConfig(nextConfig, persist);
        adapter.onCommandConfigChanged?.();
        const updated = commands.config();
        return {
            chatMode: updated.chatMode,
            effectiveChatMode: commands.effectiveChatMode(),
            chatEnabled: commands.isChatEnabled(),
            config: updated,
        };
    });

    // --- bridge ---
    register("bridge.inspect", () => binding.inspectBridge());

    register("bridge.get", params => {
        const plugin = requireString(params, "plugin");
        const name = requireString(params, "name");
        const value = binding.bridgeGet(plugin, name);
        return { plugin, name, value };
    });

    register("bridge.call", async params => {
        const plugin = requireString(params, "plugin");
        const name = requireString(params, "name");
        const rawArgs = Array.isArray(params.args)
            ? params.args.map(arg => deserializeValue(arg))
            : [];
        const value = await binding.bridgeInvoke(plugin, name, rawArgs);
        return { plugin, name, value };
    });

    register("bridge.subscribe", (params, session) => {
        const plugin = requireString(params, "plugin");
        const name = requireString(params, "name");
        let localId = 0;
        const handle = adapter.subscribeBridgeStream(plugin, name, batch => {
            session.notify("bridge.stream", {
                subscriptionId: localId,
                plugin,
                name,
                timestampMs: Date.now(),
                batch,
            });
        });
        localId = session.registerCleanup("bridge", () => handle.unsubscribe());
        return { subscriptionId: localId, plugin, name };
    });

    register("bridge.unsubscribe", (params, session) => {
        const id = optionalNumber(params, "subscriptionId", -1);
        return {
            unsubscribed: session.removeCleanup("bridge", id),
        };
    });

    // --- nt ---
    register("nt.services", () => {
        const { nt } = cloverGlobal;
        const services: Record<string, string[]> = {};
        const topMethods: string[] = [];
        const topKeys = new Set<string>(Object.keys(nt));
        const proto = Object.getPrototypeOf(nt) as object | null;
        if (proto && proto !== Object.prototype) {
            for (const name of Object.getOwnPropertyNames(proto)) {
                if (name !== "constructor" && !name.startsWith("_")) {
                    topKeys.add(name);
                }
            }
        }
        for (const key of [...topKeys].sort()) {
            let member: unknown;
            try {
                member = nt[key];
            }
            catch {
                continue;
            }
            if (typeof member === "function") {
                topMethods.push(key);
            }
            else if (member !== null && typeof member === "object") {
                const methods = collectObjectMethodNames(member);
                if (methods.length > 0) {
                    services[key] = methods;
                }
            }
        }
        return { methods: topMethods, services };
    });

    register("nt.call", async params => {
        const { nt } = cloverGlobal;
        const serviceName = optionalString(params, "service");
        const methodName = requireString(params, "method");
        const rawArgs = Array.isArray(params.args)
            ? params.args.map(arg => deserializeValue(arg))
            : [];
        const timeoutMs = Math.max(0, Math.min(120_000, Math.floor(optionalNumber(params, "timeoutMs", 30_000))));

        const target: Record<string, unknown> = serviceName
            ? (nt[serviceName] as Record<string, unknown>)
            : nt;
        if (!target || typeof target !== "object") {
            throw new RpcError(RpcErrorCode.ActionFailed, `NT service '${serviceName}' not found`);
        }
        const fn = target[methodName];
        if (typeof fn !== "function") {
            throw new RpcError(
                RpcErrorCode.ActionFailed,
                serviceName
                    ? `NT method '${serviceName}.${methodName}' not found`
                    : `NT method '${methodName}' not found`,
            );
        }
        const value = await withTimeout(
            Promise.resolve((fn as (...args: unknown[]) => unknown).apply(target, rawArgs)),
            timeoutMs,
            serviceName
                ? `nt.call(${serviceName}.${methodName})`
                : `nt.call(${methodName})`,
        );
        return { service: serviceName ?? null, method: methodName, value };
    });

    // --- packet ---
    register("packet.status", () => {
        const { packet } = cloverGlobal;
        return {
            ready: packet.ready(),
            guardAvailable: packet.guardAvailable(),
            packetLocked: packet.packetLocked(),
            credentialLocked: packet.credentialLocked(),
        };
    });

    register("packet.send", params => {
        const { packet } = cloverGlobal;
        if (packet.packetLocked()) {
            throw new RpcError(RpcErrorCode.GuardLocked, "Packet API is locked by CloverGuard");
        }
        const command = requireString(params, "command");
        const body = decodeBytesParam(params, "body");
        const seq = packet.send(command, body);
        if (seq === undefined) {
            throw new RpcError(RpcErrorCode.ActionFailed, `Failed to send packet '${command}'`);
        }
        return { command, seq };
    });

    register("packet.call", params => {
        const { packet } = cloverGlobal;
        if (packet.packetLocked()) {
            throw new RpcError(RpcErrorCode.GuardLocked, "Packet API is locked by CloverGuard");
        }
        const command = requireString(params, "command");
        const body = decodeBytesParam(params, "body");
        const timeoutMs = Math.max(100, Math.min(60_000, Math.floor(optionalNumber(params, "timeoutMs", 10_000))));
        const response = packet.call(command, body, timeoutMs);
        if (!response) {
            throw new RpcError(RpcErrorCode.Timeout, `No response for packet '${command}' within ${timeoutMs}ms`);
        }
        return response;
    });

    register("packet.subscribe", (params, session) => {
        const { packet, events } = cloverGlobal;
        const channel = optionalString(params, "channel") ?? "sso-recv";
        const topic = PACKET_TOPIC_MAP[channel];
        if (!topic) {
            throw new RpcError(
                RpcErrorCode.InvalidParams,
                `Unsupported packet channel '${channel}' (expected one of: ${Object.keys(PACKET_TOPIC_MAP).join(", ")})`,
            );
        }
        if (channel === "credential"
            ? packet.credentialLocked()
            : packet.packetLocked()) {
            throw new RpcError(RpcErrorCode.GuardLocked, `Channel '${channel}' is locked by CloverGuard`);
        }
        const commandPrefix = optionalString(params, "commandPrefix");
        const commandList = Array.isArray(params.commands)
            ? new Set(params.commands.filter((c): c is string => typeof c === "string" && c.length > 0))
            : undefined;
        let localId = 0;
        const subId = events.monitor(topic, (pkt: unknown) => {
            if ((commandPrefix || commandList) && pkt !== null && typeof pkt === "object") {
                const cmd = (pkt as { command?: unknown }).command;
                if (typeof cmd === "string") {
                    if (commandPrefix && !cmd.startsWith(commandPrefix)) {
                        return;
                    }
                    if (commandList && !commandList.has(cmd)) {
                        return;
                    }
                }
            }
            session.notify("packet.event", {
                subscriptionId: localId,
                channel,
                topic,
                timestampMs: Date.now(),
                packet: pkt,
            });
        });
        localId = session.registerCleanup("packet", () => {
            events.off(subId);
        });
        return { subscriptionId: localId, channel, topic };
    });

    register("packet.unsubscribe", (params, session) => {
        const id = optionalNumber(params, "subscriptionId", -1);
        return {
            unsubscribed: session.removeCleanup("packet", id),
        };
    });

    register("jsHook.status", () => {
        const jh = adapter.cloverGlobal.jsHook;
        if (!jh) {
            return { ready: false };
        }
        return jh.status();
    });

    register("jsHook.discoverScripts", () => {
        const jh = adapter.cloverGlobal.jsHook;
        if (!jh) {
            throw new RpcError(RpcErrorCode.Unavailable, "jsHook subsystem unavailable");
        }
        return {
            discovered: jh.discoverScripts(),
        };
    });

    register("jsHook.search", params => {
        const jh = adapter.cloverGlobal.jsHook;
        if (!jh) {
            throw new RpcError(RpcErrorCode.Unavailable, "jsHook subsystem unavailable");
        }
        const query = (params.query ?? params) as Record<string, unknown>;
        return {
            functions: jh.search(query),
        };
    });

    register("jsHook.inspect", params => {
        const jh = adapter.cloverGlobal.jsHook;
        if (!jh) {
            throw new RpcError(RpcErrorCode.Unavailable, "jsHook subsystem unavailable");
        }
        const query = (params.query ?? params) as Record<string, unknown>;
        return jh.inspect(query);
    });

    return handlers;
}

export function attachJsonRpcSession(
    conn: WsConnection,
    hub: DebugSessionHub,
    handlers: Map<string, MethodHandler>,
): ClientSession {
    const session = new ClientSession(conn, hub);

    conn.onMessage(rawText => {
        const { request, errorResponse } = parseJsonRpcMessage(rawText);
        if (errorResponse) {
            conn.sendJson(errorResponse);
            return;
        }
        if (!request) {
            return;
        }
        const isNotification = request.id === undefined;
        const id = request.id ?? null;
        const handler = handlers.get(request.method);
        if (!handler) {
            if (!isNotification) {
                conn.sendJson(makeErrorResponse(id, RpcErrorCode.MethodNotFound, `Method not found: ${request.method}`));
            }
            return;
        }

        void (async () => {
            try {
                const params = asParams(request.params);
                const result = await handler(params, session);
                if (!isNotification && conn.open) {
                    conn.sendJson(makeResultResponse(id, result));
                }
            }
            catch (error: unknown) {
                if (isNotification || !conn.open) {
                    return;
                }
                if (error instanceof RpcError) {
                    conn.sendJson(makeErrorResponse(id, error.code, error.message, error.data));
                    return;
                }
                conn.sendJson(makeErrorResponse(
                    id,
                    RpcErrorCode.InternalError,
                    errorMessage(error),
                    error instanceof Error
                        ? { name: error.name, stack: error.stack }
                        : undefined,
                ));
            }
        })();
    });

    conn.onClose(() => {
        session.dispose();
    });

    return session;
}
