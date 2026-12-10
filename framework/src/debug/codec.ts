import { Buffer } from "node:buffer";

export const RpcErrorCode = {
    ParseError: -32700,
    InvalidRequest: -32600,
    MethodNotFound: -32601,
    InvalidParams: -32602,
    InternalError: -32603,
    Unavailable: -32001,
    Unauthorized: -32002,
    Timeout: -32003,
    GuardLocked: -32004,
    ActionFailed: -32005,
} as const;

export type JsonRpcId = string | number | null;

export interface JsonRpcRequest {
    jsonrpc: "2.0";
    id?: JsonRpcId;
    method: string;
    params?: unknown;
}

export interface JsonRpcResponse {
    jsonrpc: "2.0";
    id: JsonRpcId;
    result?: unknown;
    error?: {
        code: number;
        message: string;
        data?: unknown;
    };
}

export interface JsonRpcNotification {
    jsonrpc: "2.0";
    method: string;
    params?: unknown;
}

export class RpcError extends Error {
    readonly code: number;
    readonly data?: unknown;

    constructor(code: number, message: string, data?: unknown) {
        super(message);
        this.name = "RpcError";
        this.code = code;
        this.data = data;
    }
}

export interface SerializeOptions {
    maxDepth?: number;
    maxArrayLength?: number;
    maxObjectKeys?: number;
    maxStringLength?: number;
    maxBytesLength?: number;
}

const DEFAULT_SERIALIZE: Required<SerializeOptions> = {
    maxDepth: 8,
    maxArrayLength: 500,
    maxObjectKeys: 200,
    maxStringLength: 65536,
    maxBytesLength: 1024 * 1024,
};

function truncateString(value: string, maxLen: number): string {
    if (value.length <= maxLen) {
        return value;
    }
    return `${value.slice(0, maxLen)}...[truncated ${value.length - maxLen} chars]`;
}

function encodeBytes(view: Uint8Array, maxBytes: number): Record<string, unknown> {
    const truncated = view.byteLength > maxBytes;
    const slice = truncated
        ? view.subarray(0, maxBytes)
        : view;
    return {
        $type: "bytes",
        encoding: "base64",
        byteLength: view.byteLength,
        ...truncated
            ? { truncated: true }
            : {},
        data: Buffer.from(slice.buffer, slice.byteOffset, slice.byteLength).toString("base64"),
    };
}

export function serializeValue(value: unknown, options: SerializeOptions = {}): unknown {
    const opts = {
        ...DEFAULT_SERIALIZE,
        ...options,
    };
    const seen = new WeakSet<object>();

    const walk = (val: unknown, depth: number): unknown => {
        if (val === null || typeof val === "boolean") {
            return val;
        }
        if (typeof val === "number") {
            if (Number.isFinite(val)) {
                return val;
            }
            return {
                $type: "number",
                value: String(val),
            };
        }
        if (typeof val === "string") {
            return truncateString(val, opts.maxStringLength);
        }
        if (typeof val === "undefined") {
            return { $type: "undefined" };
        }
        if (typeof val === "bigint") {
            return {
                $type: "bigint",
                value: val.toString(),
            };
        }
        if (typeof val === "symbol") {
            return { $type: "symbol", description: val.description ?? "" };
        }
        if (typeof val === "function") {
            return { $type: "function", name: val.name || "anonymous" };
        }
        if (typeof val !== "object") {
            return String(val);
        }
        if (val instanceof Uint8Array) {
            return encodeBytes(val, opts.maxBytesLength);
        }
        if (val instanceof ArrayBuffer) {
            return encodeBytes(new Uint8Array(val), opts.maxBytesLength);
        }
        if (ArrayBuffer.isView(val)) {
            return encodeBytes(new Uint8Array(val.buffer, val.byteOffset, val.byteLength), opts.maxBytesLength);
        }
        if (val instanceof Date) {
            return {
                $type: "date",
                value: Number.isNaN(val.getTime())
                    ? "Invalid Date"
                    : val.toISOString(),
            };
        }
        if (val instanceof RegExp) {
            return { $type: "regexp", source: val.source, flags: val.flags };
        }
        if (val instanceof Error) {
            return {
                $type: "error",
                name: val.name,
                message: truncateString(val.message, opts.maxStringLength),
                ...val.stack
                    ? {
                            stack: truncateString(val.stack, opts.maxStringLength),
                        }
                    : {},
            };
        }
        if (seen.has(val)) {
            return { $type: "circular" };
        }
        if (depth >= opts.maxDepth) {
            return {
                $type: "maxDepth",
                tag: Object.prototype.toString.call(val),
            };
        }
        seen.add(val);
        try {
            if (Array.isArray(val)) {
                const limit = Math.min(val.length, opts.maxArrayLength);
                const out: unknown[] = [];
                for (let i = 0; i < limit; i++) {
                    out.push(walk(val[i], depth + 1));
                }
                if (val.length > limit) {
                    out.push({ $type: "truncated", omitted: val.length - limit });
                }
                return out;
            }
            if (val instanceof Map) {
                const entries: unknown[] = [];
                let count = 0;
                for (const [k, v] of val.entries()) {
                    if (count >= opts.maxObjectKeys) {
                        break;
                    }
                    entries.push([
                        walk(k, depth + 1),
                        walk(v, depth + 1),
                    ]);
                    count++;
                }
                return { $type: "map", size: val.size, entries };
            }
            if (val instanceof Set) {
                const items: unknown[] = [];
                let count = 0;
                for (const v of val.values()) {
                    if (count >= opts.maxArrayLength) {
                        break;
                    }
                    items.push(walk(v, depth + 1));
                    count++;
                }
                return { $type: "set", size: val.size, values: items };
            }

            const record = val as Record<string, unknown>;
            const out: Record<string, unknown> = {};
            const keys = collectSerializableKeys(record);
            const limit = Math.min(keys.length, opts.maxObjectKeys);
            for (let i = 0; i < limit; i++) {
                const key = keys[i];
                try {
                    const propVal = record[key];
                    if (typeof propVal === "function") {
                        continue;
                    }
                    out[key] = walk(propVal, depth + 1);
                }
                catch (error) {
                    out[key] = {
                        $type: "getterError",
                        message: error instanceof Error
                            ? error.message
                            : String(error),
                    };
                }
            }
            if (keys.length > limit) {
                out.$truncatedKeys = keys.length - limit;
            }
            return out;
        }
        finally {
            seen.delete(val);
        }
    };

    return walk(value, 0);
}

function collectSerializableKeys(obj: object): string[] {
    const keys = new Set<string>(Object.keys(obj));
    // Native Alka/V8 wrapper objects often expose properties as prototype getters.
    const proto = Object.getPrototypeOf(obj) as object | null;
    if (proto && proto !== Object.prototype) {
        for (const name of Object.getOwnPropertyNames(proto)) {
            if (name === "constructor" || name.startsWith("_")) {
                continue;
            }
            const desc = Object.getOwnPropertyDescriptor(proto, name);
            if (desc && typeof desc.get === "function") {
                keys.add(name);
            }
        }
    }
    return [...keys];
}

export function deserializeValue(value: unknown, depth = 0): unknown {
    if (depth > 16 || value === null || typeof value !== "object") {
        return value;
    }
    if (Array.isArray(value)) {
        return value.map(item => deserializeValue(item, depth + 1));
    }
    const obj = value as Record<string, unknown>;
    if (obj.$type === "bigint" && (typeof obj.value === "string" || typeof obj.value === "number")) {
        return BigInt(obj.value);
    }
    if (obj.$type === "bytes" && typeof obj.data === "string") {
        const encoding = obj.encoding === "hex"
            ? "hex"
            : "base64";
        return new Uint8Array(Buffer.from(obj.data, encoding));
    }
    if (obj.$type === "undefined") {
        return undefined;
    }
    if (obj.$type === "date" && typeof obj.value === "string") {
        return new Date(obj.value);
    }
    const out: Record<string, unknown> = {};
    for (const [k, v] of Object.entries(obj)) {
        out[k] = deserializeValue(v, depth + 1);
    }
    return out;
}

export function parseJsonRpcMessage(rawText: string): { request?: JsonRpcRequest; errorResponse?: JsonRpcResponse } {
    let parsed: unknown;
    try {
        parsed = JSON.parse(rawText);
    }
    catch (error) {
        return {
            errorResponse: makeErrorResponse(
                null,
                RpcErrorCode.ParseError,
                `Invalid JSON: ${error instanceof Error
                    ? error.message
                    : String(error)}`,
            ),
        };
    }

    if (parsed === null || typeof parsed !== "object" || Array.isArray(parsed)) {
        return {
            errorResponse: makeErrorResponse(null, RpcErrorCode.InvalidRequest, "Request must be a JSON object"),
        };
    }

    const obj = parsed as Record<string, unknown>;
    const hasId = Object.hasOwn(obj, "id");
    let id: JsonRpcId | undefined;
    if (hasId) {
        id = typeof obj.id === "string" || typeof obj.id === "number" || obj.id === null
            ? obj.id
            : null;
    }

    if (obj.jsonrpc !== "2.0" || typeof obj.method !== "string" || obj.method.length === 0) {
        return {
            errorResponse: makeErrorResponse(
                id ?? null,
                RpcErrorCode.InvalidRequest,
                "Invalid JSON-RPC 2.0 request (expected jsonrpc='2.0' and non-empty string method)",
            ),
        };
    }
    if (hasId && typeof obj.id !== "string" && typeof obj.id !== "number" && obj.id !== null) {
        return {
            errorResponse: makeErrorResponse(null, RpcErrorCode.InvalidRequest, "JSON-RPC id must be string, number, or null"),
        };
    }

    return {
        request: {
            jsonrpc: "2.0",
            ...hasId
                ? { id }
                : {},
            method: obj.method,
            params: obj.params,
        },
    };
}

export function makeResultResponse(id: JsonRpcId, result: unknown): JsonRpcResponse {
    return {
        jsonrpc: "2.0",
        id,
        result: result === undefined
            ? null
            : serializeValue(result),
    };
}

export function makeErrorResponse(id: JsonRpcId, code: number, message: string, data?: unknown): JsonRpcResponse {
    return {
        jsonrpc: "2.0",
        id,
        error: {
            code,
            message,
            ...data === undefined
                ? {}
                : {
                        data: serializeValue(data),
                    },
        },
    };
}

export function makeNotification(method: string, params?: unknown): JsonRpcNotification {
    return {
        jsonrpc: "2.0",
        method,
        ...params === undefined
            ? {}
            : {
                    params: serializeValue(params),
                },
    };
}
