import type { DebugLogRecord } from "../main/binding";
import type { DebugHostAdapter, DebugSessionHub, LogSubscriptionFilter } from "./types";
import { errorMessage } from "../sdk/shared/errors";
import {
    formatDebugWsUrl,
    isLoopbackHost,
    type RemoteDebugConfig,
    type RemoteDebugConfigPatch,
    type RemoteDebugState,
} from "../shared/remote-debug";
import { makeNotification } from "./codec";
import {
    generateDebugToken,
    mergeRemoteDebugPatch,
    readRemoteDebugConfig,
    remoteDebugConfigFile,
    writeRemoteDebugConfig,
} from "./config";
import { attachJsonRpcSession, type ClientSession, createMethodHandlers } from "./handlers";
import { RemoteWsServer, type WsConnection } from "./ws-server";

interface LogSubscriber {
    id: number;
    conn: WsConnection;
    filter: LogSubscriptionFilter;
}

interface PluginSubscriber {
    id: number;
    conn: WsConnection;
}

export class RemoteDebugController {
    readonly configPath: string;
    private readonly adapter: DebugHostAdapter;
    private readonly stateListeners = new Set<(state: RemoteDebugState) => void>();
    private readonly sessions = new Set<ClientSession>();
    private readonly logSubscribers = new Map<number, LogSubscriber>();
    private readonly pluginSubscribers = new Map<number, PluginSubscriber>();
    private readonly handlers: ReturnType<typeof createMethodHandlers>;
    private readonly hub: DebugSessionHub;
    private config: RemoteDebugConfig;
    private wsServer: RemoteWsServer | undefined;
    private lastError: string | undefined;
    private logSinkAttached = false;
    private nextSubId = 1;
    private transitionQueue: Promise<void> = Promise.resolve();

    constructor(adapter: DebugHostAdapter, coreConfigDir: string) {
        this.adapter = adapter;
        this.configPath = remoteDebugConfigFile(coreConfigDir);
        const { config, created } = readRemoteDebugConfig(this.configPath);
        this.config = config;
        if (created) {
            try {
                this.config = writeRemoteDebugConfig(this.configPath, config);
            }
            catch (error) {
                this.adapter.logger?.warn(`failed to persist initial remote-debug.json: ${errorMessage(error)}`);
            }
        }

        this.hub = {
            adapter,
            subscribeLogs: (conn, filter) => this.subscribeLogs(conn, filter),
            unsubscribeLogs: (conn, subId) => this.unsubscribeLogs(conn, subId),
            subscribePlugins: conn => this.subscribePlugins(conn),
            unsubscribePlugins: (conn, subId) => this.unsubscribePlugins(conn, subId),
            notifyPluginsChanged: reason => this.notifyPluginsChanged(reason),
            getRecentLogs: limit => this.adapter.binding.getRecentLogs?.(limit) ?? [],
        };
        this.handlers = createMethodHandlers(this.hub);
    }

    getState(): RemoteDebugState {
        const addr = this.wsServer?.address;
        const running = addr !== undefined;
        const listeningHost = addr?.host;
        const listeningPort = addr?.port;
        return {
            config: { ...this.config },
            configPath: this.configPath,
            running,
            ...listeningHost
                ? { listeningHost }
                : {},
            ...listeningPort
                ? { listeningPort }
                : {},
            ...running && listeningHost && listeningPort
                ? {
                        url: formatDebugWsUrl(listeningHost, listeningPort),
                    }
                : {},
            clientCount: this.wsServer?.clientCount ?? 0,
            ...this.lastError
                ? { error: this.lastError }
                : {},
            isLoopback: isLoopbackHost(this.config.host),
        };
    }

    onStateChange(listener: (state: RemoteDebugState) => void): () => void {
        this.stateListeners.add(listener);
        return () => void this.stateListeners.delete(listener);
    }

    init(): Promise<RemoteDebugState> {
        if (!this.config.enabled) {
            return Promise.resolve(this.getState());
        }
        return this.enqueue(async () => {
            await this.startServerLocked();
            return this.getState();
        });
    }

    updateConfig(patch: RemoteDebugConfigPatch): Promise<RemoteDebugState> {
        return this.enqueue(async () => {
            const previous = this.config;
            const next = mergeRemoteDebugPatch(previous, patch);
            this.config = writeRemoteDebugConfig(this.configPath, next);

            const needRestart = this.wsServer !== undefined && (
                !next.enabled
                || next.host !== previous.host
                || next.port !== previous.port
                || next.token !== previous.token
            );

            if (needRestart) {
                await this.stopServerLocked();
            }
            if (next.enabled) {
                if (!this.wsServer) {
                    await this.startServerLocked();
                }
            }
            else {
                this.lastError = undefined;
            }
            const state = this.getState();
            this.emitState(state);
            return state;
        });
    }

    regenerateToken(): Promise<RemoteDebugState> {
        return this.updateConfig({
            token: generateDebugToken(),
        });
    }

    disconnectAllClients(): RemoteDebugState {
        this.wsServer?.disconnectAll(1001, "disconnected by user");
        const state = this.getState();
        this.emitState(state);
        return state;
    }

    notifyPluginsChanged(reason = "changed"): void {
        this.adapter.onPluginsChanged?.();
        if (this.pluginSubscribers.size === 0) {
            return;
        }
        const payload = makeNotification("plugins.changed", {
            reason,
            timestampMs: Date.now(),
        });
        for (const sub of [
            ...this.pluginSubscribers.values(),
        ]) {
            if (sub.conn.open) {
                sub.conn.sendJson(payload);
            }
        }
    }

    async shutdown(): Promise<void> {
        await this.enqueue(async () => {
            await this.stopServerLocked();
        });
    }

    private enqueue<T>(task: () => Promise<T>): Promise<T> {
        const next = this.transitionQueue.then(task, task);
        this.transitionQueue = next.then(() => {}, () => {});
        return next;
    }

    private emitState(state = this.getState()): void {
        for (const listener of [...this.stateListeners]) {
            try {
                listener(state);
            }
            catch {
                // Ignore UI listener errors.
            }
        }
    }

    private async startServerLocked(): Promise<void> {
        if (this.wsServer) {
            return;
        }
        const server = new RemoteWsServer({
            host: this.config.host,
            port: this.config.port,
            token: this.config.token,
            onConnection: conn => {
                const session = attachJsonRpcSession(conn, this.hub, this.handlers);
                this.sessions.add(session);
                conn.onClose(() => {
                    this.sessions.delete(session);
                });
            },
            onClientCountChange: () => {
                this.emitState();
            },
        });
        try {
            const addr = await server.start();
            this.wsServer = server;
            this.lastError = undefined;
            this.adapter.logger?.info(`remote debug WebSocket listening on ${formatDebugWsUrl(addr.host, addr.port)}`);
        }
        catch (error: unknown) {
            this.lastError = errorMessage(error);
            this.adapter.logger?.error(`failed to start remote debug WebSocket on ${this.config.host}:${this.config.port}: ${this.lastError}`);
        }
        this.emitState();
    }

    private async stopServerLocked(): Promise<void> {
        const server = this.wsServer;
        this.wsServer = undefined;
        for (const session of [...this.sessions]) {
            session.dispose();
        }
        this.sessions.clear();
        this.logSubscribers.clear();
        this.pluginSubscribers.clear();
        this.syncLogSink();
        if (server) {
            await server.stop();
            this.adapter.logger?.info("remote debug WebSocket stopped");
        }
    }

    private subscribeLogs(conn: WsConnection, filter: LogSubscriptionFilter): number {
        const id = this.nextSubId++;
        this.logSubscribers.set(id, { id, conn, filter });
        this.syncLogSink();
        return id;
    }

    private unsubscribeLogs(conn: WsConnection, subId: number): boolean {
        const entry = this.logSubscribers.get(subId);
        if (!entry || entry.conn !== conn) {
            return false;
        }
        this.logSubscribers.delete(subId);
        this.syncLogSink();
        return true;
    }

    private subscribePlugins(conn: WsConnection): number {
        const id = this.nextSubId++;
        this.pluginSubscribers.set(id, { id, conn });
        return id;
    }

    private unsubscribePlugins(conn: WsConnection, subId: number): boolean {
        const entry = this.pluginSubscribers.get(subId);
        if (!entry || entry.conn !== conn) {
            return false;
        }
        this.pluginSubscribers.delete(subId);
        return true;
    }

    private syncLogSink(): void {
        const setLogSink = this.adapter.binding.setLogSink;
        if (!setLogSink) {
            return;
        }
        const needSink = this.logSubscribers.size > 0;
        if (needSink && !this.logSinkAttached) {
            setLogSink((entry: DebugLogRecord) => this.dispatchLogEntry(entry));
            this.logSinkAttached = true;
        }
        else if (!needSink && this.logSinkAttached) {
            setLogSink(null);
            this.logSinkAttached = false;
        }
    }

    private dispatchLogEntry(entry: DebugLogRecord): void {
        if (this.logSubscribers.size === 0) {
            return;
        }
        for (const sub of [
            ...this.logSubscribers.values(),
        ]) {
            if (!sub.conn.open) {
                continue;
            }
            if (entry.level < sub.filter.minLevel) {
                continue;
            }
            if (sub.filter.titles && sub.filter.titles.size > 0 && !sub.filter.titles.has(entry.title)) {
                continue;
            }
            sub.conn.sendJson(makeNotification("logs.entry", {
                subscriptionId: sub.id,
                entry,
            }));
        }
    }
}
