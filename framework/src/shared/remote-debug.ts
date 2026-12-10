export const DEFAULT_REMOTE_DEBUG_HOST = "127.0.0.1";
export const DEFAULT_REMOTE_DEBUG_PORT = 19850;
export const REMOTE_DEBUG_PROTOCOL_VERSION = 1;

export interface RemoteDebugConfig {
    enabled: boolean;
    host: string;
    port: number;
    token: string;
}

export interface RemoteDebugConfigPatch {
    enabled?: boolean;
    host?: string;
    port?: number;
    token?: string;
}

export interface RemoteDebugState {
    config: RemoteDebugConfig;
    configPath: string;
    running: boolean;
    listeningHost?: string;
    listeningPort?: number;
    url?: string;
    clientCount: number;
    error?: string;
    isLoopback: boolean;
}

export function isLoopbackHost(host: string): boolean {
    const normalized = host.trim().toLowerCase().replaceAll(/^\[|\]$/g, "");
    if (normalized === "localhost" || normalized === "::1") {
        return true;
    }
    if (/^127(?:\.\d{1,3}){3}$/.test(normalized)) {
        return normalized.split(".").every(part => Number(part) <= 255);
    }
    return false;
}

export function formatDebugWsUrl(host: string, port: number): string {
    const cleanHost = host.trim();
    const formattedHost = cleanHost.includes(":") && !cleanHost.startsWith("[")
        ? `[${cleanHost}]`
        : cleanHost;
    return `ws://${formattedHost}:${port}`;
}
