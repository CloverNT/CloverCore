import type { IpcMainEvent, WebContents } from "electron";
import type {
    Cleanup,
    CloverIpcApi,
    CloverIpcCallContext,
    CloverIpcCallHooks,
    CloverIpcContext,
    CloverIpcOptions,
    CloverIpcPushContext,
    CloverIpcPushHandler,
    CloverWindowKind,
    CommandMatcher,
} from "../../sdk/src/shared/hooks";
import type { CloverLogger } from "../../sdk/src/shared/log";
import { createRequire } from "node:module";
import { errorMessage } from "../../sdk/src/shared/errors";
import { observeWebContentsLifecycle } from "./web-contents-lifecycle";
import { getWindowKindForWebContents } from "./windows";

const UP_CHANNEL_RE = /^(?:RM_IPCFROM_RENDERER|IPC_UP_)(.*)$/;
const DOWN_CHANNEL_RE = /^(?:RM_IPCFROM_MAIN|IPC_DOWN_)/;
const PENDING_TTL_MS = 60_000;

interface InterceptRule {
    id: number;
    seq: number;
    owner: string;
    matcher: CommandMatcher;
    hooks: CloverIpcCallHooks;
    priority: number;
    windows?: readonly CloverWindowKind[];
}

interface PushRule {
    id: number;
    seq: number;
    owner: string;
    matcher: CommandMatcher;
    handler: CloverIpcPushHandler<any>;
    priority: number;
    windows?: readonly CloverWindowKind[];
}

interface PendingCallRecord {
    command: string;
    rawCommand: string;
    args: unknown[];
    webContentsId: number;
    windowKind: CloverWindowKind;
    transport: "rm-ipc" | "legacy-ipc";
    createdAt: number;
}

interface NtIpcHeader {
    type?: string;
    callbackId?: string;
    eventName?: string;
    promiseStatue?: string;
    peerId?: unknown;
    cmdName?: string;
    payload?: unknown;
}

interface ParsedRequestPacket {
    transport: "rm-ipc" | "legacy-ipc";
    downChannel: string;
    callbackId?: string;
    peerId?: unknown;
    eventName: string;
    command: string;
    rawCommand: string;
    args: unknown[];
    writeArgs: (nextArgs: unknown[]) => void;
}

interface ParsedDownPacket {
    kind: "response" | "push";
    transport: "rm-ipc" | "legacy-ipc";
    callbackId?: string;
    command?: string;
    rawCommand?: string;
    value: unknown;
    buildSendArgs: (nextValue: unknown) => unknown[];
}

const interceptRules: InterceptRule[] = [];
const pushRules: PushRule[] = [];
const pendingCalls = new Map<string, PendingCallRecord>();
const patchedContents = new WeakSet<object>();
const rawSendByContents = new WeakMap<WebContents, WebContents["send"]>();

let nextRuleId = 1;
let nextSeq = 1;
let lastSweepAt = 0;
let activeLogger: CloverLogger | undefined;
let installedOnModule: object | null = null;

function getElectron(): typeof import("electron") {
    const req = createRequire(__filename);
    return req("electron") as typeof import("electron");
}

function logWarn(msg: string): void {
    activeLogger?.warn(msg);
}

function isPromiseLike<T = unknown>(val: unknown): val is PromiseLike<T> {
    return val !== null && (typeof val === "object" || typeof val === "function") && typeof (val as { then?: unknown }).then === "function";
}

function sweepExpiredCalls(now: number): void {
    if (now - lastSweepAt < 10_000 && pendingCalls.size < 512) {
        return;
    }
    lastSweepAt = now;
    for (const [key, entry] of pendingCalls) {
        if (now - entry.createdAt > PENDING_TTL_MS) {
            pendingCalls.delete(key);
        }
    }
}

function clearPendingCallsForWebContents(webContentsId: number): void {
    for (const [key, entry] of pendingCalls) {
        if (entry.webContentsId === webContentsId) {
            pendingCalls.delete(key);
        }
    }
}

function maybeClearOrphanedPendingCalls(): void {
    if (pendingCalls.size === 0) {
        return;
    }
    if (!interceptRules.some(rule => Boolean(rule.hooks.onResponse))) {
        pendingCalls.clear();
    }
}

function insertSorted<T extends { priority: number; seq: number }>(list: T[], item: T): void {
    let idx = list.findIndex(existing => item.priority < existing.priority || item.priority === existing.priority && item.seq < existing.seq);
    if (idx < 0) {
        idx = list.length;
    }
    list.splice(idx, 0, item);
}

function matchesCommand(matcher: CommandMatcher, command: string, rawCommand: string): boolean {
    if (typeof matcher === "string") {
        return command === matcher || rawCommand === matcher || command.endsWith(`/${matcher}`);
    }
    matcher.lastIndex = 0;
    if (matcher.test(command)) {
        return true;
    }
    matcher.lastIndex = 0;
    return matcher.test(rawCommand);
}

function matchesRule(
    rule: { matcher: CommandMatcher; windows?: readonly CloverWindowKind[] },
    command: string,
    rawCommand: string,
    windowKind: CloverWindowKind,
): boolean {
    if (rule.windows && rule.windows.length > 0 && !rule.windows.includes(windowKind)) {
        return false;
    }
    return matchesCommand(rule.matcher, command, rawCommand);
}

function qualifyCommand(eventName: string | undefined, rawCommand: string): string {
    if (!eventName || rawCommand.includes("/") || eventName.startsWith("ns-")) {
        return rawCommand;
    }
    const cleanEvent = eventName.endsWith("-emit")
        ? eventName.slice(0, -5)
        : eventName;
    return cleanEvent
        ? `${cleanEvent}/${rawCommand}`
        : rawCommand;
}

function parseRequestPacket(channel: string, ipcArgs: unknown[]): ParsedRequestPacket | null {
    const match = UP_CHANNEL_RE.exec(channel);
    if (!match) {
        return null;
    }
    const isRm = channel.startsWith("RM_IPCFROM_RENDERER");
    const transport: "rm-ipc" | "legacy-ipc" = isRm
        ? "rm-ipc"
        : "legacy-ipc";
    const suffix = match[1] ?? "";
    const downChannel = isRm
        ? `RM_IPCFROM_MAIN${suffix}`
        : `IPC_DOWN_${suffix}`;

    const first = ipcArgs[0] as NtIpcHeader | undefined;
    if (!first || typeof first !== "object") {
        return null;
    }

    const second = ipcArgs[1] as { cmdName?: unknown; payload?: unknown } | undefined;
    if (second && typeof second === "object" && !Array.isArray(second) && typeof second.cmdName === "string") {
        if (first.type && first.type !== "request") {
            return null;
        }
        const rawCommand = second.cmdName;
        const eventName = typeof first.eventName === "string"
            ? first.eventName
            : "";
        const command = qualifyCommand(eventName, rawCommand);
        let args: unknown[];
        if (Array.isArray(second.payload)) {
            args = second.payload;
        }
        else if (second.payload === undefined) {
            args = [];
        }
        else {
            args = [second.payload];
        }
        return {
            transport,
            downChannel,
            callbackId: typeof first.callbackId === "string"
                ? first.callbackId
                : undefined,
            peerId: first.peerId,
            eventName,
            command,
            rawCommand,
            args,
            writeArgs: nextArgs => {
                if (Array.isArray(second.payload) || second.payload === undefined) {
                    second.payload = nextArgs;
                }
                else if (nextArgs.length > 0) {
                    second.payload = nextArgs[0];
                }
            },
        };
    }

    if (Array.isArray(ipcArgs[1])) {
        if (first.type && first.type !== "request") {
            return null;
        }
        const body = ipcArgs[1] as unknown[];
        const envelope = body[0] as { cmdName?: unknown; payload?: unknown } | string | undefined;
        if (envelope && typeof envelope === "object" && typeof envelope.cmdName === "string") {
            const rawCommand = envelope.cmdName;
            const eventName = typeof first.eventName === "string"
                ? first.eventName
                : "";
            const command = qualifyCommand(eventName, rawCommand);
            let args: unknown[];
            if (Array.isArray(envelope.payload)) {
                args = envelope.payload;
            }
            else if (envelope.payload === undefined) {
                args = body.slice(1);
            }
            else {
                args = [envelope.payload];
            }
            return {
                transport,
                downChannel,
                callbackId: typeof first.callbackId === "string"
                    ? first.callbackId
                    : undefined,
                eventName,
                command,
                rawCommand,
                args,
                writeArgs: nextArgs => {
                    if (Array.isArray(envelope.payload) || envelope.payload === undefined) {
                        envelope.payload = nextArgs;
                    }
                    else if (nextArgs.length > 0) {
                        envelope.payload = nextArgs[0];
                    }
                },
            };
        }
        if (typeof envelope === "string") {
            const rawCommand = envelope;
            const eventName = typeof first.eventName === "string"
                ? first.eventName
                : "";
            const command = qualifyCommand(eventName, rawCommand);
            const args = body.slice(1);
            return {
                transport,
                downChannel,
                callbackId: typeof first.callbackId === "string"
                    ? first.callbackId
                    : undefined,
                eventName,
                command,
                rawCommand,
                args,
                writeArgs: nextArgs => {
                    body.splice(1, body.length - 1, ...nextArgs);
                },
            };
        }
    }

    if (typeof first.cmdName === "string") {
        const rawCommand = first.cmdName;
        const eventName = typeof first.eventName === "string"
            ? first.eventName
            : "";
        const command = qualifyCommand(eventName, rawCommand);
        let args: unknown[];
        if (Array.isArray(first.payload)) {
            args = first.payload;
        }
        else if (first.payload === undefined) {
            args = [];
        }
        else {
            args = [first.payload];
        }
        return {
            transport,
            downChannel,
            callbackId: typeof first.callbackId === "string"
                ? first.callbackId
                : undefined,
            eventName,
            command,
            rawCommand,
            args,
            writeArgs: nextArgs => {
                first.payload = Array.isArray(first.payload) || first.payload === undefined
                    ? nextArgs
                    : nextArgs[0];
            },
        };
    }

    return null;
}

function parseDownPacket(channel: string, sendArgs: unknown[]): ParsedDownPacket | null {
    if (!DOWN_CHANNEL_RE.test(channel)) {
        return null;
    }
    const transport: "rm-ipc" | "legacy-ipc" = channel.startsWith("RM_IPCFROM_MAIN")
        ? "rm-ipc"
        : "legacy-ipc";

    const header = sendArgs[0] as NtIpcHeader | undefined;
    if (!header || typeof header !== "object") {
        return null;
    }

    if (header.type === "response" && typeof header.callbackId === "string") {
        return {
            kind: "response",
            transport,
            callbackId: header.callbackId,
            value: sendArgs[1],
            buildSendArgs: nextValue => [
                header,
                nextValue,
                ...sendArgs.slice(2),
            ],
        };
    }

    if (Array.isArray(sendArgs[1])) {
        const body = sendArgs[1] as unknown[];
        const first = body[0] as { cmdName?: unknown; payload?: unknown } | undefined;
        if (first && typeof first === "object" && typeof first.cmdName === "string") {
            const rawCommand = first.cmdName;
            const command = qualifyCommand(header.eventName, rawCommand);
            return {
                kind: "push",
                transport,
                command,
                rawCommand,
                value: first.payload,
                buildSendArgs: nextValue => {
                    const clonedFirst = { ...first, payload: nextValue };
                    return [
                        header,
                        [
                            clonedFirst,
                            ...body.slice(1),
                        ],
                        ...sendArgs.slice(2),
                    ];
                },
            };
        }
    }

    if (typeof header.cmdName === "string") {
        const rawCommand = header.cmdName;
        const command = qualifyCommand(header.eventName, rawCommand);
        return {
            kind: "push",
            transport,
            command,
            rawCommand,
            value: header.payload,
            buildSendArgs: nextValue => [
                { ...header, payload: nextValue },
                ...sendArgs.slice(1),
            ],
        };
    }

    const secondDown = sendArgs[1] as { cmdName?: unknown; payload?: unknown } | undefined;
    if (secondDown && typeof secondDown === "object" && !Array.isArray(secondDown) && typeof secondDown.cmdName === "string") {
        const rawCommand = secondDown.cmdName;
        const command = qualifyCommand(header.eventName, rawCommand);
        return {
            kind: "push",
            transport,
            command,
            rawCommand,
            value: secondDown.payload,
            buildSendArgs: nextValue => [
                header,
                { ...secondDown, payload: nextValue },
                ...sendArgs.slice(2),
            ],
        };
    }

    return null;
}

function sendRawToContents(contents: WebContents, channel: string, ...args: unknown[]): void {
    if (contents.isDestroyed?.()) {
        return;
    }
    const rawSend = rawSendByContents.get(contents) ?? contents.send.bind(contents);
    rawSend(channel, ...args);
}

function runResponseHooks(
    rules: InterceptRule[],
    initialResult: unknown,
    args: unknown[],
    ctx: CloverIpcContext,
): unknown | Promise<unknown> {
    let current = initialResult;
    for (let i = 0; i < rules.length; i++) {
        const rule = rules[i];
        if (!rule.hooks.onResponse) {
            continue;
        }
        try {
            const out = rule.hooks.onResponse(current, args, ctx);
            if (isPromiseLike(out)) {
                return (async () => {
                    try {
                        const awaited = await out;
                        if (awaited !== undefined) {
                            current = awaited;
                        }
                    }
                    catch (error: unknown) {
                        logWarn(`ipc.intercept onResponse (${rule.owner}) rejected: ${errorMessage(error)}`);
                    }
                    for (let j = i + 1; j < rules.length; j++) {
                        const nextRule = rules[j];
                        if (!nextRule.hooks.onResponse) {
                            continue;
                        }
                        try {
                            const nextOut = await nextRule.hooks.onResponse(current, args, ctx);
                            if (nextOut !== undefined) {
                                current = nextOut;
                            }
                        }
                        catch (error: unknown) {
                            logWarn(`ipc.intercept onResponse (${nextRule.owner}) failed: ${errorMessage(error)}`);
                        }
                    }
                    return current;
                })();
            }
            if (out !== undefined) {
                current = out;
            }
        }
        catch (error: unknown) {
            logWarn(`ipc.intercept onResponse (${rule.owner}) failed: ${errorMessage(error)}`);
        }
    }
    return current;
}

function patchWebContentsSend(contents: WebContents): void {
    if (!contents || typeof contents.send !== "function" || patchedContents.has(contents)) {
        return;
    }
    patchedContents.add(contents);
    const origSend = contents.send.bind(contents);
    rawSendByContents.set(contents, origSend);

    const contentsId = typeof contents.id === "number"
        ? contents.id
        : 0;
    observeWebContentsLifecycle(contents, {
        onDestroyed: () => clearPendingCallsForWebContents(contentsId),
        onMainFrameNavigate: () => clearPendingCallsForWebContents(contentsId),
        onRenderProcessGone: () => clearPendingCallsForWebContents(contentsId),
    });

    contents.send = ((channel: string, ...sendArgs: unknown[]) => {
        if (interceptRules.length === 0 && pushRules.length === 0) {
            origSend(channel, ...sendArgs);
            return;
        }
        const parsed = parseDownPacket(channel, sendArgs);
        if (!parsed) {
            origSend(channel, ...sendArgs);
            return;
        }

        const webContentsId = typeof contents.id === "number"
            ? contents.id
            : 0;

        if (parsed.kind === "response" && parsed.callbackId) {
            const pendingKey = `${webContentsId}:${parsed.callbackId}`;
            const pending = pendingCalls.get(pendingKey);
            if (!pending) {
                origSend(channel, ...sendArgs);
                return;
            }
            pendingCalls.delete(pendingKey);

            const matching = interceptRules.filter(
                rule => rule.hooks.onResponse && matchesRule(rule, pending.command, pending.rawCommand, pending.windowKind),
            );
            if (matching.length === 0) {
                origSend(channel, ...sendArgs);
                return;
            }

            const ctx: CloverIpcContext = {
                command: pending.command,
                webContentsId: pending.webContentsId,
                windowKind: pending.windowKind,
                transport: pending.transport,
            };
            const transformed = runResponseHooks(matching, parsed.value, pending.args, ctx);
            if (isPromiseLike(transformed)) {
                void Promise.resolve(transformed).then(finalVal => {
                    if (!contents.isDestroyed?.()) {
                        origSend(channel, ...parsed.buildSendArgs(finalVal));
                    }
                });
                return;
            }
            origSend(channel, ...parsed.buildSendArgs(transformed));
            return;
        }

        if (parsed.kind === "push" && parsed.command && parsed.rawCommand) {
            const windowKind = getWindowKindForWebContents(webContentsId);
            const matching = pushRules.filter(
                rule => matchesRule(rule, parsed.command!, parsed.rawCommand!, windowKind),
            );
            if (matching.length === 0) {
                origSend(channel, ...sendArgs);
                return;
            }
            let cancelled = false;
            const pushCtx: CloverIpcPushContext = {
                command: parsed.command,
                webContentsId,
                windowKind,
                transport: parsed.transport,
                cancel: () => {
                    cancelled = true;
                },
                get cancelled() {
                    return cancelled;
                },
            };
            for (const rule of matching) {
                try {
                    rule.handler(parsed.value, pushCtx);
                }
                catch (error: unknown) {
                    logWarn(`ipc.onPush handler (${rule.owner}) failed: ${errorMessage(error)}`);
                }
                if (cancelled) {
                    return;
                }
            }
            origSend(channel, ...parsed.buildSendArgs(parsed.value));
            return;
        }

        origSend(channel, ...sendArgs);
    }) as WebContents["send"];
}

function sendSyntheticResponse(
    sender: WebContents | undefined,
    packet: ParsedRequestPacket,
    matching: InterceptRule[],
    ctxBase: CloverIpcContext,
    shortCircuitValue: unknown,
): void {
    if (!sender || !packet.callbackId) {
        return;
    }
    const responseHeader: Record<string, unknown> = {
        callbackId: packet.callbackId,
        promiseStatue: "full",
        type: "response",
        eventName: packet.eventName,
    };
    if (packet.peerId !== undefined) {
        responseHeader.peerId = packet.peerId;
    }
    const withResponse = matching.filter(rule => Boolean(rule.hooks.onResponse));
    if (withResponse.length === 0) {
        sendRawToContents(sender, packet.downChannel, responseHeader, shortCircuitValue);
        return;
    }
    const transformed = runResponseHooks(withResponse, shortCircuitValue, packet.args, ctxBase);
    if (isPromiseLike(transformed)) {
        void Promise.resolve(transformed).then(finalVal => {
            sendRawToContents(sender, packet.downChannel, responseHeader, finalVal);
        });
        return;
    }
    sendRawToContents(sender, packet.downChannel, responseHeader, transformed);
}

export function installNtIpcInterceptor(
    logger?: CloverLogger,
    electronOverride?: typeof import("electron"),
): void {
    activeLogger = logger;
    const electronMod = electronOverride ?? getElectron();
    if (installedOnModule === electronMod) {
        return;
    }
    installedOnModule = electronMod;

    if (typeof electronMod.webContents?.getAllWebContents === "function") {
        for (const contents of electronMod.webContents.getAllWebContents()) {
            patchWebContentsSend(contents);
        }
    }
    if (typeof electronMod.app?.on === "function") {
        electronMod.app.on("web-contents-created", (_event, contents) => {
            patchWebContentsSend(contents);
        });
    }

    const ipcMainObj = electronMod.ipcMain;
    if (!ipcMainObj || typeof ipcMainObj.emit !== "function") {
        return;
    }
    const origEmit = ipcMainObj.emit.bind(ipcMainObj);

    ipcMainObj.emit = ((channel: string | symbol, ...emitArgs: unknown[]): boolean => {
        if (typeof channel !== "string" || interceptRules.length === 0) {
            return origEmit(channel, ...emitArgs);
        }
        const event = emitArgs[0] as IpcMainEvent | undefined;
        const ipcPayloadArgs = emitArgs.slice(1);
        const packet = parseRequestPacket(channel, ipcPayloadArgs);
        if (!packet) {
            return origEmit(channel, ...emitArgs);
        }

        const sender = event?.sender;
        if (sender) {
            patchWebContentsSend(sender);
        }
        const webContentsId = typeof sender?.id === "number"
            ? sender.id
            : 0;
        const windowKind = getWindowKindForWebContents(webContentsId);

        const matching = interceptRules.filter(
            rule => matchesRule(rule, packet.command, packet.rawCommand, windowKind),
        );
        if (matching.length === 0) {
            return origEmit(channel, ...emitArgs);
        }

        const now = Date.now();
        sweepExpiredCalls(now);

        const baseCtx: CloverIpcContext = {
            command: packet.command,
            webContentsId,
            windowKind,
            transport: packet.transport,
        };

        let responded = false;
        let shortCircuitValue: unknown;
        const callCtx: CloverIpcCallContext = {
            ...baseCtx,
            respond(result: unknown) {
                responded = true;
                shortCircuitValue = result;
            },
        };

        const finalizeForward = (): boolean => {
            packet.writeArgs(packet.args);
            if (responded) {
                sendSyntheticResponse(sender, packet, matching, baseCtx, shortCircuitValue);
                return true;
            }
            if (packet.callbackId && matching.some(rule => Boolean(rule.hooks.onResponse))) {
                pendingCalls.set(`${webContentsId}:${packet.callbackId}`, {
                    command: packet.command,
                    rawCommand: packet.rawCommand,
                    args: packet.args,
                    webContentsId,
                    windowKind,
                    transport: packet.transport,
                    createdAt: now,
                });
            }
            return origEmit(channel, ...emitArgs);
        };

        for (let i = 0; i < matching.length; i++) {
            const rule = matching[i];
            if (!rule.hooks.onRequest) {
                continue;
            }
            try {
                const res = rule.hooks.onRequest(packet.args, callCtx);
                if (isPromiseLike(res)) {
                    void (async () => {
                        try {
                            await res;
                        }
                        catch (error: unknown) {
                            logWarn(`ipc.intercept onRequest (${rule.owner}) rejected: ${errorMessage(error)}`);
                        }
                        if (!responded) {
                            for (let j = i + 1; j < matching.length; j++) {
                                const nextRule = matching[j];
                                if (!nextRule.hooks.onRequest) {
                                    continue;
                                }
                                try {
                                    await nextRule.hooks.onRequest(packet.args, callCtx);
                                }
                                catch (error: unknown) {
                                    logWarn(`ipc.intercept onRequest (${nextRule.owner}) failed: ${errorMessage(error)}`);
                                }
                                if (responded) {
                                    break;
                                }
                            }
                        }
                        finalizeForward();
                    })();
                    return true;
                }
            }
            catch (error: unknown) {
                logWarn(`ipc.intercept onRequest (${rule.owner}) failed: ${errorMessage(error)}`);
            }
            if (responded) {
                break;
            }
        }

        return finalizeForward();
    }) as typeof ipcMainObj.emit;
}

const globalScopedIpcCache = new Map<string, CloverIpcApi>();

export function clearNtIpcOwner(ownerKey: string): void {
    globalScopedIpcCache.delete(ownerKey);
    for (let i = interceptRules.length - 1; i >= 0; i--) {
        if (interceptRules[i].owner === ownerKey) {
            interceptRules.splice(i, 1);
        }
    }
    for (let i = pushRules.length - 1; i >= 0; i--) {
        if (pushRules[i].owner === ownerKey) {
            pushRules.splice(i, 1);
        }
    }
    maybeClearOrphanedPendingCalls();
}

export function createScopedIpcApi(
    ownerKey: string,
    registerCleanup?: (fn: () => void) => boolean,
): CloverIpcApi {
    if (!registerCleanup) {
        const cached = globalScopedIpcCache.get(ownerKey);
        if (cached) {
            return cached;
        }
    }
    const api: CloverIpcApi = {
        intercept<TArgs extends unknown[] = unknown[], TResult = unknown>(
            command: CommandMatcher,
            hooks: CloverIpcCallHooks<TArgs, TResult>,
            options?: CloverIpcOptions,
        ): Cleanup {
            if (typeof command !== "string" && !(command instanceof RegExp)) {
                throw new TypeError("ipc.intercept: command must be a string or RegExp");
            }
            if (!hooks || typeof hooks !== "object") {
                throw new TypeError("ipc.intercept: hooks must be an object");
            }
            const rule: InterceptRule = {
                id: nextRuleId++,
                seq: nextSeq++,
                owner: ownerKey,
                matcher: command,
                hooks: hooks as unknown as CloverIpcCallHooks,
                priority: options?.priority ?? 0,
                windows: options?.windows,
            };
            insertSorted(interceptRules, rule);
            let active = true;
            const cleanup: Cleanup = () => {
                if (!active) {
                    return;
                }
                active = false;
                const idx = interceptRules.indexOf(rule);
                if (idx >= 0) {
                    interceptRules.splice(idx, 1);
                }
                maybeClearOrphanedPendingCalls();
            };
            if (registerCleanup && !registerCleanup(cleanup)) {
                cleanup();
            }
            return cleanup;
        },

        onPush<TPayload = unknown>(
            command: CommandMatcher,
            handler: CloverIpcPushHandler<TPayload>,
            options?: CloverIpcOptions,
        ): Cleanup {
            if (typeof command !== "string" && !(command instanceof RegExp)) {
                throw new TypeError("ipc.onPush: command must be a string or RegExp");
            }
            if (typeof handler !== "function") {
                throw new TypeError("ipc.onPush: handler must be a function");
            }
            const rule: PushRule = {
                id: nextRuleId++,
                seq: nextSeq++,
                owner: ownerKey,
                matcher: command,
                handler,
                priority: options?.priority ?? 0,
                windows: options?.windows,
            };
            insertSorted(pushRules, rule);
            let active = true;
            const cleanup: Cleanup = () => {
                if (!active) {
                    return;
                }
                active = false;
                const idx = pushRules.indexOf(rule);
                if (idx >= 0) {
                    pushRules.splice(idx, 1);
                }
            };
            if (registerCleanup && !registerCleanup(cleanup)) {
                cleanup();
            }
            return cleanup;
        },
    };
    if (!registerCleanup) {
        globalScopedIpcCache.set(ownerKey, api);
    }
    return api;
}
