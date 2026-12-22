import { webContents } from "electron";
import { RpcError, RpcErrorCode } from "../../debug/src/codec";
import { listWindows } from "./windows";

function buildRendererEvalScript(code: string, awaitPromise: boolean): string {
    return String.raw`(() => {
        const __code = ${JSON.stringify(code)};
        const __await = ${awaitPromise ? "true" : "false"};
        const __run = async () => {
            let __fn;
            try {
                __fn = new Function("return (" + __code + ")");
            } catch {
                __fn = __await
                    ? new Function("return (async () => {\n" + __code + "\n})()")
                    : new Function(__code);
            }
            const __res = __fn();
            return __await ? await __res : __res;
        };
        const __toCloneable = (v, depth = 0, seen = new WeakSet()) => {
            if (v === null || typeof v === "boolean" || typeof v === "string") return v;
            if (typeof v === "number") return Number.isFinite(v) ? v : { $type: "number", value: String(v) };
            if (typeof v === "undefined") return { $type: "undefined" };
            if (typeof v === "bigint") return { $type: "bigint", value: v.toString() };
            if (typeof v === "symbol") return { $type: "symbol", description: v.description ?? "" };
            if (typeof v === "function") return { $type: "function", name: v.name || "anonymous" };
            if (v instanceof Error) return { $type: "error", name: v.name, message: v.message, stack: v.stack };
            if (v instanceof Date) return { $type: "date", value: Number.isNaN(v.getTime()) ? "Invalid Date" : v.toISOString() };
            if (v instanceof RegExp) return { $type: "regexp", source: v.source, flags: v.flags };
            if (v instanceof Uint8Array) return v;
            if (ArrayBuffer.isView(v)) return new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
            if (v instanceof ArrayBuffer) return new Uint8Array(v);
            if (typeof v !== "object") return String(v);
            if (typeof Node !== "undefined" && v instanceof Node) return { $type: "domNode", nodeName: v.nodeName };
            if (seen.has(v)) return { $type: "circular" };
            if (depth >= 6) return { $type: "maxDepth", tag: Object.prototype.toString.call(v) };
            seen.add(v);
            try {
                if (Array.isArray(v)) return v.slice(0, 200).map(item => __toCloneable(item, depth + 1, seen));
                const out = {};
                for (const k of Object.keys(v).slice(0, 100)) {
                    try { out[k] = __toCloneable(v[k], depth + 1, seen); }
                    catch (e) { out[k] = { $type: "getterError", message: String(e) }; }
                }
                return out;
            } finally { seen.delete(v); }
        };
        return __run().then(
            value => ({ ok: true, value: __toCloneable(value) }),
            error => ({ ok: false, error: __toCloneable(error) }),
        );
    })()`;
}

export async function evalInRendererWindow(
    windowId: number,
    code: string,
    awaitPromise: boolean,
    timeoutMs: number,
): Promise<unknown> {
    if (!listWindows().some(win => win.id === windowId)) {
        throw new RpcError(RpcErrorCode.ActionFailed, `Window ${windowId} not found or not trusted`);
    }
    const contents = webContents.fromId(windowId);
    if (!contents || contents.isDestroyed()) {
        throw new RpcError(RpcErrorCode.ActionFailed, `Window ${windowId} is already destroyed`);
    }
    const execPromise = contents.executeJavaScript(buildRendererEvalScript(code, awaitPromise), true) as Promise<{
        ok: boolean;
        value?: unknown;
        error?: unknown;
    }>;
    const outcome = await (timeoutMs > 0
        ? new Promise<{ ok: boolean; value?: unknown; error?: unknown }>((resolve, reject) => {
                const timer = setTimeout(() => {
                    reject(new RpcError(RpcErrorCode.Timeout, `eval.run(renderer:${windowId}) timed out after ${timeoutMs}ms`));
                }, timeoutMs);
                timer.unref();
                execPromise.then(
                    res => {
                        clearTimeout(timer);
                        resolve(res);
                    },
                    (err: unknown) => {
                        clearTimeout(timer);
                        reject(err);
                    },
                );
            })
        : execPromise);
    if (!outcome.ok) {
        const errObj = outcome.error as { message?: unknown } | undefined;
        const msg = typeof errObj?.message === "string"
            ? errObj.message
            : "Renderer eval threw an error";
        throw new RpcError(RpcErrorCode.ActionFailed, msg, outcome.error);
    }
    return outcome.value;
}
