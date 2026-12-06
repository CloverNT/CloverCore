import { existsSync, readFileSync, realpathSync } from "node:fs";
import { dirname, extname, isAbsolute, join, relative, resolve } from "node:path";

import { type Node, parse } from "acorn";

export type ModuleFormat = "esm" | "cjs";

export function isPathInside(childPath: string, parentDir: string): boolean {
    const rel = relative(resolve(parentDir), resolve(childPath));
    return rel.length > 0 && !rel.startsWith("..") && !isAbsolute(rel);
}

export function safeRealpathWithin(candidatePath: string, rootDir: string): string | null {
    try {
        const realRoot = realpathSync(rootDir);
        const realTarget = realpathSync(candidatePath);
        if (realTarget === realRoot || !isPathInside(realTarget, realRoot)) {
            return null;
        }
        return realTarget;
    }
    catch {
        return null;
    }
}

export function locateSdkDir(coreDir: string): string | null {
    if (!coreDir) {
        return null;
    }
    const candidates = [
        join(coreDir, "framework", "sdk"),
        join(coreDir, "framework", "dist", "sdk"),
        join(dirname(coreDir), "framework", "dist", "sdk"),
        join(dirname(dirname(coreDir)), "framework", "dist", "sdk"),
        join(dirname(dirname(dirname(coreDir))), "framework", "dist", "sdk"),
    ];
    for (const candidate of candidates) {
        if (existsSync(join(candidate, "sdk", "index.js"))) {
            return resolve(candidate);
        }
    }
    return null;
}

export function resolveBuiltinSdkSubpath(specifier: string): string | null {
    if (specifier === "@clovernt/sdk") {
        return "sdk/index.js";
    }
    if (specifier.startsWith("@clovernt/sdk/")) {
        let sub = specifier.slice("@clovernt/sdk/".length);
        if (!sub || sub.includes("..") || sub.includes("\\")) {
            return null;
        }
        if (!sub.endsWith(".js")) {
            sub += ".js";
        }
        return sub.startsWith("shared/")
            ? sub
            : `sdk/${sub}`;
    }
    switch (specifier) {
        case "clover:core":
            return "sdk/builtins/core.js";
        case "clover:nt":
            return "sdk/builtins/nt.js";
        case "clover:events":
            return "sdk/builtins/events.js";
        case "clover:bridge":
            return "sdk/builtins/bridge.js";
        case "clover:packet":
            return "sdk/builtins/packet.js";
        case "clover:storage":
            return "sdk/builtins/storage.js";
        case "clover:renderer":
            return "sdk/builtins/renderer.js";
        case "clover:settings":
            return "sdk/settings.js";
        default:
            return null;
    }
}

export function resolveBuiltinSdkFile(sdkDir: string | null, specifier: string): string | null {
    if (!sdkDir) {
        return null;
    }
    const rel = resolveBuiltinSdkSubpath(specifier);
    if (!rel) {
        return null;
    }
    return safeRealpathWithin(join(sdkDir, rel), sdkDir);
}

function findNearestPackageType(filePath: string, stopDir?: string): ModuleFormat | null {
    let cur = dirname(resolve(filePath));
    const boundary = stopDir
        ? resolve(stopDir)
        : "";
    while (true) {
        const pkgFile = join(cur, "package.json");
        if (existsSync(pkgFile)) {
            try {
                const raw = JSON.parse(readFileSync(pkgFile, "utf8")) as { type?: unknown };
                if (raw && typeof raw === "object") {
                    if (raw.type === "module") {
                        return "esm";
                    }
                    if (raw.type === "commonjs") {
                        return "cjs";
                    }
                }
            }
            catch {
                // Ignore malformed package.json and continue walking up.
            }
        }
        if (boundary && cur === boundary) {
            break;
        }
        const parent = dirname(cur);
        if (parent === cur) {
            break;
        }
        cur = parent;
    }
    return null;
}

function astContainsModuleSyntax(root: Node): boolean {
    let found = false;
    const stack: Node[] = [root];
    while (stack.length > 0) {
        const node = stack.pop()!;
        const type = node.type;
        if (
            type === "ImportDeclaration"
            || type === "ExportNamedDeclaration"
            || type === "ExportDefaultDeclaration"
            || type === "ExportAllDeclaration"
            || type === "MetaProperty"
        ) {
            const meta = node as unknown as { meta?: { name?: string }; property?: { name?: string } };
            if (type !== "MetaProperty" || meta.meta?.name === "import" && meta.property?.name === "meta") {
                found = true;
                break;
            }
        }
        if (
            type === "FunctionDeclaration"
            || type === "FunctionExpression"
            || type === "ArrowFunctionExpression"
        ) {
            // Top-level await only applies outside nested functions, but import.meta can appear inside functions.
            const record = node as unknown as Record<string, unknown>;
            for (const val of Object.values(record)) {
                if (Array.isArray(val)) {
                    for (const item of val) {
                        if (item && typeof item === "object" && "type" in item && containsImportMeta(item as Node)) {
                            return true;
                        }
                    }
                }
                else if (val && typeof val === "object" && "type" in val && containsImportMeta(val as Node)) {
                    return true;
                }
            }
            continue;
        }
        if (type === "AwaitExpression") {
            found = true;
            break;
        }
        if (type === "ForOfStatement" && (node as unknown as { await?: boolean }).await === true) {
            found = true;
            break;
        }
        const record = node as unknown as Record<string, unknown>;
        for (const val of Object.values(record)) {
            if (Array.isArray(val)) {
                for (const item of val) {
                    if (item && typeof item === "object" && "type" in item) {
                        stack.push(item as Node);
                    }
                }
            }
            else if (val && typeof val === "object" && "type" in val) {
                stack.push(val as Node);
            }
        }
    }
    return found;
}

function containsImportMeta(root: Node): boolean {
    const stack: Node[] = [root];
    while (stack.length > 0) {
        const node = stack.pop()!;
        if (node.type === "MetaProperty") {
            const meta = node as unknown as { meta?: { name?: string }; property?: { name?: string } };
            if (meta.meta?.name === "import" && meta.property?.name === "meta") {
                return true;
            }
        }
        const record = node as unknown as Record<string, unknown>;
        for (const val of Object.values(record)) {
            if (Array.isArray(val)) {
                for (const item of val) {
                    if (item && typeof item === "object" && "type" in item) {
                        stack.push(item as Node);
                    }
                }
            }
            else if (val && typeof val === "object" && "type" in val) {
                stack.push(val as Node);
            }
        }
    }
    return false;
}

export function detectSourceFormat(source: string): ModuleFormat {
    try {
        const ast = parse(source, {
            ecmaVersion: "latest",
            sourceType: "module",
        });
        return astContainsModuleSyntax(ast)
            ? "esm"
            : "cjs";
    }
    catch {
        return "cjs";
    }
}

export function detectFileFormat(
    filePath: string,
    source: string,
    options: { pluginDir?: string; manifestFormat?: ModuleFormat } = {},
): ModuleFormat {
    const ext = extname(filePath).toLowerCase();
    if (ext === ".mjs") {
        return "esm";
    }
    if (ext === ".cjs" || ext === ".json") {
        return "cjs";
    }
    const pkgType = findNearestPackageType(filePath, options.pluginDir);
    if (pkgType) {
        return pkgType;
    }
    if (options.manifestFormat === "esm" || options.manifestFormat === "cjs") {
        return options.manifestFormat;
    }
    return detectSourceFormat(source);
}
