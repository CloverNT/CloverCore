import { existsSync, readFileSync, realpathSync, statSync } from "node:fs";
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

function isRegularFile(filePath: string): boolean {
    try {
        return statSync(filePath).isFile();
    }
    catch {
        return false;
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

function sanitizeBuiltinSubpath(raw: string): string | null {
    if (!raw || raw.startsWith("/") || raw.endsWith("/")) {
        return null;
    }
    for (let i = 0; i < raw.length; i += 1) {
        const code = raw.charCodeAt(i);
        const ch = raw[i];
        if (code <= 0x1F || ch === "\\" || ch === ":" || ch === "?" || ch === "#" || ch === "%") {
            return null;
        }
    }
    for (const seg of raw.split("/")) {
        if (!seg || seg === "." || seg === "..") {
            return null;
        }
    }
    if (raw.endsWith(".d") || raw.endsWith(".d.js") || raw.endsWith(".d.mjs") || raw.endsWith(".d.ts")) {
        return null;
    }
    return raw;
}

function appendBuiltinSubpathCandidates(out: string[], prefix: string, subpath: string): void {
    const base = `${prefix}${subpath}`;
    if (subpath.endsWith(".js") || subpath.endsWith(".mjs") || subpath.endsWith(".cjs")) {
        out.push(base);
        return;
    }
    out.push(`${base}.js`, `${base}/index.js`);
}

export function resolveBuiltinSdkCandidates(specifier: string, isHeadless = false): string[] {
    if (isHeadless && specifier === "electron") {
        return ["sdk/builtins/electron-headless.js"];
    }
    if (specifier === "@clovernt/sdk") {
        return ["sdk/index.js"];
    }
    if (specifier.startsWith("@clovernt/sdk/")) {
        const sub = sanitizeBuiltinSubpath(specifier.slice("@clovernt/sdk/".length));
        if (!sub) {
            return [];
        }
        const candidates: string[] = [];
        appendBuiltinSubpathCandidates(candidates, "sdk/", sub);
        appendBuiltinSubpathCandidates(candidates, "", sub);
        return candidates;
    }
    if (specifier.startsWith("clover:")) {
        const sub = sanitizeBuiltinSubpath(specifier.slice("clover:".length));
        if (!sub) {
            return [];
        }
        const candidates: string[] = [];
        appendBuiltinSubpathCandidates(candidates, "sdk/builtins/", sub);
        appendBuiltinSubpathCandidates(candidates, "sdk/", sub);
        return candidates;
    }
    return [];
}

export function resolveBuiltinSdkSubpath(specifier: string, sdkDir?: string | null, isHeadless = false): string | null {
    const candidates = resolveBuiltinSdkCandidates(specifier, isHeadless);
    if (candidates.length === 0) {
        return null;
    }
    if (!sdkDir) {
        return candidates[0];
    }
    for (const rel of candidates) {
        const resolved = safeRealpathWithin(join(sdkDir, rel), sdkDir);
        if (resolved && isRegularFile(resolved)) {
            return rel;
        }
    }
    return null;
}

export function resolveBuiltinSdkFile(sdkDir: string | null, specifier: string, isHeadless = false): string | null {
    if (!sdkDir) {
        return null;
    }
    for (const rel of resolveBuiltinSdkCandidates(specifier, isHeadless)) {
        const resolved = safeRealpathWithin(join(sdkDir, rel), sdkDir);
        if (resolved && isRegularFile(resolved)) {
            return resolved;
        }
    }
    return null;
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
