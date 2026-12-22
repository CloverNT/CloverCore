import { randomBytes } from "node:crypto";
import { chmodSync, mkdirSync, readFileSync, renameSync, unlinkSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import process from "node:process";
import {
    DEFAULT_REMOTE_DEBUG_HOST,
    DEFAULT_REMOTE_DEBUG_PORT,
    isLoopbackHost,
    type RemoteDebugConfig,
    type RemoteDebugConfigPatch,
} from "../../protocol/src/remote-debug";

export function generateDebugToken(): string {
    return randomBytes(24).toString("hex");
}

export function remoteDebugConfigFile(coreConfigDir: string): string {
    return join(coreConfigDir, "remote-debug.json");
}

export function normalizeHost(raw: unknown): string {
    if (typeof raw !== "string") {
        return DEFAULT_REMOTE_DEBUG_HOST;
    }
    const trimmed = raw.trim();
    if (trimmed.length === 0 || /\s/.test(trimmed)) {
        return DEFAULT_REMOTE_DEBUG_HOST;
    }
    return trimmed;
}

export function normalizePort(raw: unknown): number {
    let num = Number.NaN;
    if (typeof raw === "number") {
        num = raw;
    }
    else if (typeof raw === "string" && raw.trim().length > 0) {
        num = Number(raw.trim());
    }
    if (!Number.isInteger(num) || num < 1 || num > 65535) {
        return DEFAULT_REMOTE_DEBUG_PORT;
    }
    return num;
}

export function validateRemoteDebugConfig(config: RemoteDebugConfig): void {
    const host = config.host.trim();
    if (host.length === 0 || /\s/.test(host)) {
        throw new Error("监听地址不能为空，且不能包含空白字符");
    }
    if (!Number.isInteger(config.port) || config.port < 1 || config.port > 65535) {
        throw new Error("监听端口必须为 1 到 65535 之间的整数");
    }
    if (config.token.trim().length === 0) {
        throw new Error(isLoopbackHost(host)
            ? "访问令牌不能为空"
            : "监听非本机地址时必须设置非空访问令牌");
    }
}

export function readRemoteDebugConfig(filePath: string): { config: RemoteDebugConfig; created: boolean } {
    let raw: Record<string, unknown> | undefined;
    try {
        const text = readFileSync(filePath, "utf8");
        const parsed: unknown = JSON.parse(text);
        if (parsed !== null && typeof parsed === "object" && !Array.isArray(parsed)) {
            raw = parsed as Record<string, unknown>;
        }
    }
    catch (error) {
        if ((error as NodeJS.ErrnoException).code !== "ENOENT") {
            // Fall back to defaults on corrupted config instead of crashing startup.
        }
    }

    const tokenRaw = typeof raw?.token === "string"
        ? raw.token.trim()
        : "";
    const hadToken = tokenRaw.length > 0;
    const config: RemoteDebugConfig = {
        enabled: Boolean(raw?.enabled),
        host: normalizeHost(raw?.host),
        port: normalizePort(raw?.port),
        token: hadToken
            ? tokenRaw
            : generateDebugToken(),
    };
    return { config, created: !raw || !hadToken };
}

export function writeRemoteDebugConfig(filePath: string, config: RemoteDebugConfig): RemoteDebugConfig {
    const clean: RemoteDebugConfig = {
        enabled: Boolean(config.enabled),
        host: config.host.trim(),
        port: config.port,
        token: config.token.trim(),
    };
    validateRemoteDebugConfig(clean);
    mkdirSync(dirname(filePath), { recursive: true });
    const temporary = `${filePath}.${process.pid}.${randomBytes(6).toString("hex")}.tmp`;
    try {
        writeFileSync(temporary, `${JSON.stringify(clean, null, 4)}\n`, { encoding: "utf8", mode: 0o600 });
        if (process.platform !== "win32") {
            try {
                chmodSync(temporary, 0o600);
            }
            catch {
                // Best-effort permission hardening on POSIX.
            }
        }
        renameSync(temporary, filePath);
    }
    catch (error) {
        try {
            unlinkSync(temporary);
        }
        catch {
        }
        throw error;
    }
    return clean;
}

export function mergeRemoteDebugPatch(current: RemoteDebugConfig, patch: RemoteDebugConfigPatch): RemoteDebugConfig {
    const nextHost = patch.host === undefined
        ? current.host
        : patch.host.trim();
    const nextPort = patch.port === undefined
        ? current.port
        : patch.port;
    const nextToken = patch.token === undefined
        ? current.token
        : patch.token.trim();
    const nextEnabled = patch.enabled === undefined
        ? current.enabled
        : Boolean(patch.enabled);
    const merged: RemoteDebugConfig = {
        enabled: nextEnabled,
        host: nextHost,
        port: nextPort,
        token: nextToken,
    };
    validateRemoteDebugConfig(merged);
    return merged;
}
