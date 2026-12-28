import type { CloverBinding, DebugLogRecord } from "../../main/src/binding";
import type { Events, HostEnvironment, PacketApi } from "../../protocol/src/clovernt.gen";
import type { CloverCommands } from "../../sdk/src/commands";
import type { CloverJsHook } from "../../sdk/src/jshook";
import type { CloverLogger } from "../../sdk/src/shared/log";
import type { WsConnection } from "./ws-server";

export interface DebugWindowInfo {
    id: number;
    kind: string;
    name: string;
    route: string;
    url: string;
}

export type DebugCommandsApi = Pick<
    CloverCommands,
    | "list"
    | "execute"
    | "executeSegments"
    | "complete"
    | "listSoftEnums"
    | "config"
    | "setConfig"
    | "effectiveChatMode"
    | "isChatEnabled"
>;

export interface DebugCloverGlobal {
    readonly env: HostEnvironment;
    readonly events: Events;
    readonly commands?: DebugCommandsApi;
    readonly jsHook?: CloverJsHook;
    readonly packet: PacketApi;
    readonly nt: Record<string, unknown>;
    readonly log: (scope: string) => CloverLogger;
}

export interface BridgeStreamSubscriptionHandle {
    subId: number;
    unsubscribe: () => void;
}

export interface DebugHostAdapter {
    readonly mode: "desktop" | "headless";
    readonly hasUI: boolean;
    readonly binding: CloverBinding;
    readonly cloverGlobal: DebugCloverGlobal;
    readonly logger: CloverLogger;
    listWindows: () => DebugWindowInfo[];
    reloadWindows: (filter?: { windowId?: number; kind?: string }) => number;
    evalInRenderer: (windowId: number, code: string, awaitPromise: boolean, timeoutMs: number) => Promise<unknown>;
    subscribeBridgeStream: (
        targetPlugin: string,
        name: string,
        onBatch: (batch: unknown[]) => void,
    ) => BridgeStreamSubscriptionHandle;
    onPluginsChanged?: () => void;
    onCommandConfigChanged?: () => void;
}

export interface LogSubscriptionFilter {
    minLevel: number;
    titles?: Set<string>;
}

export interface DebugSessionHub {
    readonly adapter: DebugHostAdapter;
    subscribeLogs: (conn: WsConnection, filter: LogSubscriptionFilter) => number;
    unsubscribeLogs: (conn: WsConnection, subId: number) => boolean;
    subscribePlugins: (conn: WsConnection) => number;
    unsubscribePlugins: (conn: WsConnection, subId: number) => boolean;
    notifyPluginsChanged: (reason?: string) => void;
    getRecentLogs: (limit: number) => DebugLogRecord[];
}
