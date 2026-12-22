import type {
    ArrayPattern,
    ArrowFunctionExpression,
    AssignmentPattern,
    BlockStatement,
    CallExpression,
    CatchClause,
    ClassDeclaration,
    ClassExpression,
    ExportNamedDeclaration,
    ForInStatement,
    ForOfStatement,
    ForStatement,
    FunctionDeclaration,
    FunctionExpression,
    Identifier,
    ImportExpression,
    LabeledStatement,
    Literal,
    MemberExpression,
    MetaProperty,
    MethodDefinition,
    Node,
    ObjectPattern,
    Program,
    Property,
    PropertyDefinition,
    RestElement,
    VariableDeclaration,
    VariableDeclarator,
} from "acorn";
import { existsSync, readFileSync, statSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, extname, join, posix, relative, resolve } from "node:path";

import { parse } from "acorn";

import {
    detectFileFormat,
    isPathInside,
    locateSdkDir,
    type ModuleFormat,
    resolveBuiltinSdkFile,
    safeRealpathWithin,
} from "./module-format";

const SANDBOX_BUILTINS = new Set([
    "electron",
    "events",
    "node:events",
    "timers",
    "node:timers",
    "url",
    "node:url",
    "util",
    "node:util",
]);

interface Patch {
    start: number;
    end: number;
    text: string;
}

interface ImportedBinding {
    nsVar: string;
    imported: string;
}

type DependencyResolution =
    | { external: true; specifier: string }
    | { external: false; filePath: string };

interface DiscoveredModule {
    id: string;
    filePath: string;
    rawSource: string;
    ast: Program | null;
    format: ModuleFormat | "json";
    resolved: Map<string, DependencyResolution>;
    async: boolean;
}

interface CachedPreloadBundle {
    bundle: string;
    stamps: Array<{ filePath: string; mtimeMs: number; size: number }>;
}

type ResolveDependency = (specifier: string, mode: "sync" | "async" | "dynamic") => string;

export interface CompilePreloadOptions {
    ownerKey: string;
    pluginDir: string;
    entryPath: string;
    coreDir: string;
    epoch: number;
    manifestFormat?: ModuleFormat;
}

const bundleCache = new Map<string, CachedPreloadBundle>();

function isCachedBundleFresh(entry: CachedPreloadBundle): boolean {
    for (const stamp of entry.stamps) {
        try {
            const st = statSync(stamp.filePath);
            if (st.mtimeMs !== stamp.mtimeMs || st.size !== stamp.size) {
                return false;
            }
        }
        catch {
            return false;
        }
    }
    return true;
}

export function clearPreloadCompilerCache(ownerKey?: string): void {
    if (!ownerKey) {
        bundleCache.clear();
        return;
    }
    const prefix = `${ownerKey}::`;
    for (const key of bundleCache.keys()) {
        if (key.startsWith(prefix)) {
            bundleCache.delete(key);
        }
    }
}

function isSandboxBuiltin(specifier: string): boolean {
    return SANDBOX_BUILTINS.has(specifier);
}

function probeLocalFile(baseCandidate: string, boundaryDir: string): string | null {
    const candidates = [
        baseCandidate,
        `${baseCandidate}.js`,
        `${baseCandidate}.mjs`,
        `${baseCandidate}.cjs`,
        `${baseCandidate}.json`,
        join(baseCandidate, "index.js"),
        join(baseCandidate, "index.mjs"),
        join(baseCandidate, "index.cjs"),
    ];
    for (const c of candidates) {
        try {
            if (existsSync(c) && statSync(c).isFile()) {
                return safeRealpathWithin(c, boundaryDir);
            }
        }
        catch {
            // Continue probing next extension.
        }
    }
    return null;
}

function resolveImportSpecifier(
    specifier: string,
    fromFile: string,
    pluginDir: string,
    sdkDir: string | null,
): { external: true; specifier: string } | { external: false; filePath: string } {
    if (isSandboxBuiltin(specifier)) {
        return { external: true, specifier };
    }
    const builtinHit = resolveBuiltinSdkFile(sdkDir, specifier);
    if (builtinHit) {
        return { external: false, filePath: builtinHit };
    }
    const inSdk = sdkDir !== null && (fromFile === sdkDir || isPathInside(fromFile, sdkDir));
    const boundaryDir = inSdk
        ? sdkDir
        : pluginDir;

    if (specifier.startsWith("./") || specifier.startsWith("../")) {
        const resolved = probeLocalFile(resolve(dirname(fromFile), specifier), boundaryDir);
        if (!resolved) {
            throw new Error(`Cannot resolve preload import "${specifier}" from "${fromFile}"`);
        }
        return { external: false, filePath: resolved };
    }

    try {
        const req = createRequire(fromFile);
        const resolved = req.resolve(specifier);
        const safePlugin = safeRealpathWithin(resolved, pluginDir);
        if (safePlugin) {
            return { external: false, filePath: safePlugin };
        }
        if (sdkDir) {
            const safeSdk = safeRealpathWithin(resolved, sdkDir);
            if (safeSdk) {
                return { external: false, filePath: safeSdk };
            }
        }
    }
    catch {
        // Fall through to descriptive error.
    }

    throw new Error(
        `Preload module "${fromFile}" cannot import "${specifier}" inside Electron sandbox (allowed builtins: electron, events, timers, url, util)`,
    );
}

function moduleExportName(node: Identifier | Literal): string {
    return node.type === "Identifier"
        ? node.name
        : String(node.value);
}

function collectPatternNames(pattern: Node | null | undefined, out: Set<string>): void {
    if (!pattern) {
        return;
    }
    switch (pattern.type) {
        case "Identifier":
            out.add((pattern as Identifier).name);
            break;
        case "RestElement":
            collectPatternNames((pattern as RestElement).argument, out);
            break;
        case "AssignmentPattern":
            collectPatternNames((pattern as AssignmentPattern).left, out);
            break;
        case "ArrayPattern":
            for (const elem of (pattern as ArrayPattern).elements) {
                collectPatternNames(elem, out);
            }
            break;
        case "ObjectPattern":
            for (const prop of (pattern as ObjectPattern).properties) {
                if (prop.type === "RestElement") {
                    collectPatternNames(prop, out);
                }
                else {
                    collectPatternNames(prop.value, out);
                }
            }
            break;
    }
}

function collectDeclarationNames(decl: Node, out: Set<string>): void {
    if (decl.type === "FunctionDeclaration" || decl.type === "ClassDeclaration") {
        const id = (decl as FunctionDeclaration | ClassDeclaration).id;
        if (id?.name) {
            out.add(id.name);
        }
        return;
    }
    if (decl.type === "VariableDeclaration") {
        for (const item of (decl as VariableDeclaration).declarations) {
            collectPatternNames(item.id, out);
        }
    }
}

function collectFunctionVarHoisted(body: Node, out: Set<string>): void {
    const stack: Node[] = [body];
    while (stack.length > 0) {
        const node = stack.pop()!;
        if (
            node !== body
            && (node.type === "FunctionDeclaration" || node.type === "FunctionExpression" || node.type === "ArrowFunctionExpression")
        ) {
            if (node.type === "FunctionDeclaration") {
                const id = (node as FunctionDeclaration).id;
                if (id?.name) {
                    out.add(id.name);
                }
            }
            continue;
        }
        if (node.type === "VariableDeclaration" && (node as VariableDeclaration).kind === "var") {
            collectDeclarationNames(node, out);
        }
        const rec = node as unknown as Record<string, unknown>;
        for (const val of Object.values(rec)) {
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
}

function collectBlockLexicals(blockStatements: Node[], out: Set<string>): void {
    for (const stmt of blockStatements) {
        if (stmt.type === "VariableDeclaration" && (stmt as VariableDeclaration).kind !== "var") {
            collectDeclarationNames(stmt, out);
        }
        else if (stmt.type === "FunctionDeclaration" || stmt.type === "ClassDeclaration") {
            collectDeclarationNames(stmt, out);
        }
    }
}

function applyPatches(source: string, patches: Patch[]): string {
    const sorted = [...patches].sort((a, b) => b.start - a.start || b.end - a.end);
    let out = source;
    for (const patch of sorted) {
        out = out.slice(0, patch.start) + patch.text + out.slice(patch.end);
    }
    return out;
}

function computeMetaUrl(ownerKey: string, pluginDir: string, sdkDir: string | null, filePath: string): string {
    if (sdkDir && isPathInside(filePath, sdkDir)) {
        const rel = relative(sdkDir, filePath).replaceAll("\\", "/");
        return `clover://sdk/${rel}`;
    }
    const rel = relative(pluginDir, filePath).replaceAll("\\", "/");
    return `clover://plugin/${encodeURIComponent(ownerKey)}/${posix.normalize(rel)}`;
}

function isNonReferenceIdentifier(node: Identifier, parent: Node | null): boolean {
    if (!parent) {
        return false;
    }
    if (parent.type === "MemberExpression") {
        const mem = parent as MemberExpression;
        return !mem.computed && mem.property === node;
    }
    if (parent.type === "Property" || parent.type === "PropertyDefinition" || parent.type === "MethodDefinition") {
        const prop = parent as Property | PropertyDefinition | MethodDefinition;
        return !prop.computed && prop.key === node;
    }
    if (
        parent.type === "FunctionDeclaration"
        || parent.type === "FunctionExpression"
        || parent.type === "ClassDeclaration"
        || parent.type === "ClassExpression"
    ) {
        const fnOrCls = parent as FunctionDeclaration | FunctionExpression | ClassDeclaration | ClassExpression;
        return fnOrCls.id === node;
    }
    if (parent.type === "LabeledStatement" || parent.type === "BreakStatement" || parent.type === "ContinueStatement") {
        return (parent as LabeledStatement).label === node;
    }
    return false;
}

function nodeChildren(node: Node): Node[] {
    const out: Node[] = [];
    const record = node as unknown as Record<string, unknown>;
    for (const val of Object.values(record)) {
        if (Array.isArray(val)) {
            for (const item of val) {
                if (item && typeof item === "object" && "type" in item) {
                    out.push(item as Node);
                }
            }
        }
        else if (val && typeof val === "object" && "type" in val) {
            out.push(val as Node);
        }
    }
    return out;
}

function moduleSourceValue(node: Node): string | null {
    const source = (node as { source?: Node | null }).source;
    if (!source || source.type !== "Literal") {
        return null;
    }
    const value = (source as Literal).value;
    return typeof value === "string"
        ? value
        : null;
}

function collectEsmDependencies(ast: Node): string[] {
    const out: string[] = [];
    const stack: Node[] = [ast];
    while (stack.length > 0) {
        const node = stack.pop()!;
        if (
            node.type === "ImportDeclaration"
            || node.type === "ExportNamedDeclaration"
            || node.type === "ExportAllDeclaration"
        ) {
            const value = moduleSourceValue(node);
            if (value !== null) {
                out.push(value);
            }
        }
        else if (node.type === "ImportExpression") {
            const source = (node as ImportExpression).source;
            if (source.type === "Literal" && typeof source.value === "string") {
                out.push(source.value);
            }
        }
        for (const child of nodeChildren(node)) {
            stack.push(child);
        }
    }
    return out;
}

function collectCjsDependencies(ast: Node): string[] {
    const out: string[] = [];
    const stack: Node[] = [ast];
    while (stack.length > 0) {
        const node = stack.pop()!;
        if (node.type === "CallExpression") {
            const call = node as CallExpression;
            const arg = call.arguments[0];
            if (
                call.callee.type === "Identifier"
                && call.callee.name === "require"
                && call.arguments.length === 1
                && arg?.type === "Literal"
                && typeof arg.value === "string"
            ) {
                out.push(arg.value);
            }
        }
        for (const child of nodeChildren(node)) {
            stack.push(child);
        }
    }
    return out;
}

function esmHasTopLevelAwait(ast: Node): boolean {
    const stack: Node[] = [ast];
    while (stack.length > 0) {
        const node = stack.pop()!;
        if (
            node.type === "FunctionDeclaration"
            || node.type === "FunctionExpression"
            || node.type === "ArrowFunctionExpression"
        ) {
            continue;
        }
        if (node.type === "AwaitExpression") {
            return true;
        }
        if (node.type === "ForOfStatement" && (node as ForOfStatement).await === true) {
            return true;
        }
        for (const child of nodeChildren(node)) {
            stack.push(child);
        }
    }
    return false;
}

function analyzeEsmSource(source: string): { ast: Program; deps: string[]; hasTla: boolean } {
    const ast = parse(source, {
        ecmaVersion: "latest",
        sourceType: "module",
    });
    return {
        ast,
        deps: collectEsmDependencies(ast),
        hasTla: esmHasTopLevelAwait(ast),
    };
}

function analyzeCjsSource(source: string): { ast: Program | null; deps: string[] } {
    try {
        const ast = parse(source, {
            ecmaVersion: "latest",
            sourceType: "script",
            allowReturnOutsideFunction: true,
        });
        return {
            ast,
            deps: collectCjsDependencies(ast),
        };
    }
    catch {
        return { ast: null, deps: [] };
    }
}

function transformEsmModule(
    source: string,
    ast: Program,
    filePath: string,
    metaUrl: string,
    resolveDep: ResolveDependency,
    asyncMode: boolean,
): string {
    const patches: Patch[] = [];
    const exportDefs: string[] = [];
    const starExports: string[] = [];
    const importedBindings = new Map<string, ImportedBinding>();
    let helperCounter = 0;
    let hasTopLevelAwait = false;

    for (const stmt of ast.body) {
        if (stmt.type === "ImportDeclaration") {
            const imp = stmt;
            const spec = String(imp.source.value);
            const reqExpr = resolveDep(spec, asyncMode ? "async" : "sync");
            if (imp.specifiers.length === 0) {
                patches.push({ start: imp.start, end: imp.end, text: `${reqExpr};` });
                continue;
            }
            const nsVar = `__imp_${helperCounter++}`;
            const lines = [`const ${nsVar} = __toESM(${reqExpr});`];
            for (const sp of imp.specifiers) {
                if (sp.type === "ImportNamespaceSpecifier") {
                    lines.push(`const ${sp.local.name} = ${nsVar};`);
                }
                else if (sp.type === "ImportDefaultSpecifier") {
                    importedBindings.set(sp.local.name, { nsVar, imported: "default" });
                }
                else if (sp.type === "ImportSpecifier") {
                    importedBindings.set(sp.local.name, {
                        nsVar,
                        imported: moduleExportName(sp.imported),
                    });
                }
            }
            patches.push({
                start: imp.start,
                end: imp.end,
                text: lines.join(" "),
            });
        }
        else if (stmt.type === "ExportNamedDeclaration") {
            const exp = stmt;
            if (exp.source) {
                const reqExpr = resolveDep(String(exp.source.value), asyncMode ? "async" : "sync");
                const reVar = `__re_${helperCounter++}`;
                const lines = [`const ${reVar} = __toESM(${reqExpr});`];
                for (const sp of exp.specifiers) {
                    const localName = moduleExportName(sp.local);
                    const exportedName = moduleExportName(sp.exported);
                    exportDefs.push(`__defExport(__exports, ${JSON.stringify(exportedName)}, () => ${reVar}[${JSON.stringify(localName)}]);`);
                }
                patches.push({
                    start: exp.start,
                    end: exp.end,
                    text: lines.join(" "),
                });
            }
            else if (exp.declaration) {
                const decl = exp.declaration;
                patches.push({ start: exp.start, end: decl.start, text: "" });
                const names = new Set<string>();
                collectDeclarationNames(decl, names);
                for (const name of names) {
                    exportDefs.push(`__defExport(__exports, ${JSON.stringify(name)}, () => ${name});`);
                }
            }
            else {
                for (const sp of exp.specifiers) {
                    const localName = moduleExportName(sp.local);
                    const exportedName = moduleExportName(sp.exported);
                    const bound = importedBindings.get(localName);
                    const getterBody = bound
                        ? `${bound.nsVar}[${JSON.stringify(bound.imported)}]`
                        : localName;
                    exportDefs.push(`__defExport(__exports, ${JSON.stringify(exportedName)}, () => ${getterBody});`);
                }
                patches.push({ start: exp.start, end: exp.end, text: "" });
            }
        }
        else if (stmt.type === "ExportDefaultDeclaration") {
            const expDef = stmt;
            const decl = expDef.declaration;
            if ((decl.type === "FunctionDeclaration" || decl.type === "ClassDeclaration") && decl.id?.name) {
                patches.push({ start: expDef.start, end: decl.start, text: "" });
                exportDefs.push(`__defExport(__exports, "default", () => ${decl.id.name});`);
            }
            else {
                const defVar = `__default_${helperCounter++}`;
                patches.push({ start: expDef.start, end: decl.start, text: `const ${defVar} = ` });
                exportDefs.push(`__defExport(__exports, "default", () => ${defVar});`);
            }
        }
        else if (stmt.type === "ExportAllDeclaration") {
            const expAll = stmt;
            const reqExpr = resolveDep(String(expAll.source.value), asyncMode ? "async" : "sync");
            if (expAll.exported) {
                const nsVar = `__ns_${helperCounter++}`;
                const exportedName = moduleExportName(expAll.exported);
                patches.push({ start: expAll.start, end: expAll.end, text: `const ${nsVar} = __toESM(${reqExpr});` });
                exportDefs.push(`__defExport(__exports, ${JSON.stringify(exportedName)}, () => ${nsVar});`);
            }
            else {
                const starVar = `__star_${helperCounter++}`;
                patches.push({ start: expAll.start, end: expAll.end, text: `const ${starVar} = ${reqExpr};` });
                starExports.push(`__exportStar(__exports, ${starVar});`);
            }
        }
    }

    const walk = (node: Node, parent: Node | null, shadowed: Set<string>, inFunction: boolean, inPattern: boolean): void => {
        if (node.type === "ImportDeclaration" || node.type === "ExportAllDeclaration") {
            return;
        }
        if (node.type === "ExportNamedDeclaration" && !(node as ExportNamedDeclaration).declaration) {
            return;
        }
        if (!inFunction && (node.type === "AwaitExpression" || node.type === "ForOfStatement" && (node as ForOfStatement).await)) {
            hasTopLevelAwait = true;
        }
        if (node.type === "MetaProperty") {
            const meta = node as MetaProperty;
            if (meta.meta.name === "import" && meta.property.name === "meta") {
                patches.push({ start: node.start, end: node.end, text: "__importMeta" });
                return;
            }
        }
        if (node.type === "ImportExpression") {
            const impExpr = node as ImportExpression;
            if (impExpr.source.type === "Literal") {
                const lit = impExpr.source;
                if (typeof lit.value === "string") {
                    const reqExpr = resolveDep(lit.value, "dynamic");
                    patches.push({
                        start: node.start,
                        end: node.end,
                        text: `${reqExpr}.then(__toESM)`,
                    });
                    return;
                }
            }
        }

        if (node.type === "Identifier" && !inPattern) {
            const ident = node as Identifier;
            const name = ident.name;
            const binding = importedBindings.get(name);
            if (binding && !shadowed.has(name) && !isNonReferenceIdentifier(ident, parent)) {
                const memberAccess = `${binding.nsVar}[${JSON.stringify(binding.imported)}]`;
                if (parent && parent.type === "Property") {
                    const prop = parent as Property;
                    if (prop.shorthand && prop.value === node) {
                        patches.push({
                            start: parent.start,
                            end: parent.end,
                            text: `${name}: ${memberAccess}`,
                        });
                        return;
                    }
                }
                const replacement = parent && parent.type === "CallExpression" && (parent as CallExpression).callee === node
                    ? `(0, ${memberAccess})`
                    : memberAccess;
                patches.push({ start: node.start, end: node.end, text: replacement });
            }
            return;
        }

        if (
            node.type === "FunctionDeclaration"
            || node.type === "FunctionExpression"
            || node.type === "ArrowFunctionExpression"
        ) {
            const fnNode = node as FunctionDeclaration | FunctionExpression | ArrowFunctionExpression;
            const nextShadowed = new Set(shadowed);
            if (fnNode.id?.name) {
                nextShadowed.add(fnNode.id.name);
            }
            for (const param of fnNode.params) {
                collectPatternNames(param, nextShadowed);
                walk(param, node, nextShadowed, true, true);
            }
            if (fnNode.body.type === "BlockStatement") {
                collectFunctionVarHoisted(fnNode.body, nextShadowed);
                collectBlockLexicals(fnNode.body.body, nextShadowed);
            }
            walk(fnNode.body, node, nextShadowed, true, false);
            return;
        }

        if (node.type === "BlockStatement") {
            const block = node as BlockStatement;
            const nextShadowed = new Set(shadowed);
            collectBlockLexicals(block.body, nextShadowed);
            for (const stmt of block.body) {
                walk(stmt, node, nextShadowed, inFunction, false);
            }
            return;
        }

        if (node.type === "CatchClause") {
            const clause = node as CatchClause;
            const nextShadowed = new Set(shadowed);
            if (clause.param) {
                collectPatternNames(clause.param, nextShadowed);
                walk(clause.param, node, nextShadowed, inFunction, true);
            }
            walk(clause.body, node, nextShadowed, inFunction, false);
            return;
        }

        if (node.type === "ForStatement") {
            const forStmt = node as ForStatement;
            const nextShadowed = new Set(shadowed);
            if (forStmt.init && forStmt.init.type === "VariableDeclaration" && forStmt.init.kind !== "var") {
                collectDeclarationNames(forStmt.init, nextShadowed);
            }
            if (forStmt.init)
                walk(forStmt.init, node, nextShadowed, inFunction, false);
            if (forStmt.test)
                walk(forStmt.test, node, nextShadowed, inFunction, false);
            if (forStmt.update)
                walk(forStmt.update, node, nextShadowed, inFunction, false);
            walk(forStmt.body, node, nextShadowed, inFunction, false);
            return;
        }

        if (node.type === "ForInStatement" || node.type === "ForOfStatement") {
            const forLoop = node as ForInStatement | ForOfStatement;
            const nextShadowed = new Set(shadowed);
            if (forLoop.left.type === "VariableDeclaration" && forLoop.left.kind !== "var") {
                collectDeclarationNames(forLoop.left, nextShadowed);
            }
            walk(forLoop.left, node, nextShadowed, inFunction, forLoop.left.type !== "VariableDeclaration");
            walk(forLoop.right, node, nextShadowed, inFunction, false);
            walk(forLoop.body, node, nextShadowed, inFunction, false);
            return;
        }

        if (node.type === "VariableDeclarator") {
            const decl = node as VariableDeclarator;
            walk(decl.id, node, shadowed, inFunction, true);
            if (decl.init) {
                walk(decl.init, node, shadowed, inFunction, false);
            }
            return;
        }

        if (node.type === "AssignmentPattern") {
            const assign = node as AssignmentPattern;
            walk(assign.left, node, shadowed, inFunction, true);
            walk(assign.right, node, shadowed, inFunction, false);
            return;
        }

        if (node.type === "ObjectPattern") {
            for (const prop of (node as ObjectPattern).properties) {
                if (prop.type === "RestElement") {
                    walk(prop, node, shadowed, inFunction, true);
                }
                else {
                    if (prop.computed) {
                        walk(prop.key, prop, shadowed, inFunction, false);
                    }
                    walk(prop.value, prop, shadowed, inFunction, true);
                }
            }
            return;
        }

        if (node.type === "ArrayPattern") {
            for (const elem of (node as ArrayPattern).elements) {
                if (elem) {
                    walk(elem, node, shadowed, inFunction, true);
                }
            }
            return;
        }

        if (node.type === "RestElement") {
            walk((node as RestElement).argument, node, shadowed, inFunction, true);
            return;
        }

        const rec = node as unknown as Record<string, unknown>;
        for (const val of Object.values(rec)) {
            if (Array.isArray(val)) {
                for (const item of val) {
                    if (item && typeof item === "object" && "type" in item) {
                        walk(item as Node, node, shadowed, inFunction, inPattern);
                    }
                }
            }
            else if (val && typeof val === "object" && "type" in val) {
                walk(val as Node, node, shadowed, inFunction, inPattern);
            }
        }
    };

    const programNode = ast;
    const rootShadowed = new Set<string>();
    collectFunctionVarHoisted(programNode, rootShadowed);
    collectBlockLexicals(programNode.body, rootShadowed);
    for (const stmt of programNode.body) {
        walk(stmt, programNode, rootShadowed, false, false);
    }

    const transformedBody = applyPatches(source, patches);
    const metaJson = JSON.stringify({
        url: metaUrl,
        filename: filePath,
        dirname: dirname(filePath),
    });
    const header = [
        "Object.defineProperty(__exports, \"__esModule\", { value: true });",
        `const __importMeta = ${metaJson};`,
    ].join("\n");
    const exportsBody = exportDefs.join("\n");
    const footer = [
        ...starExports,
        `//# sourceURL=${metaUrl}`,
    ].join("\n");

    if (asyncMode || hasTopLevelAwait) {
        // Export getters must be defined inside the async closure: they capture the module bindings, which live there.
        // They run before the body so circular imports can read live bindings while this module is still awaiting.
        return `function(__module, __exports, __req, __sandboxReq, __defExport, __toESM, __exportStar) {\n${header}\nreturn (async () => {\n${exportsBody}\n${transformedBody}\n${footer}\n})();\n}`;
    }
    return `function(__module, __exports, __req, __sandboxReq, __defExport, __toESM, __exportStar) {\n${header}\n${exportsBody}\n${transformedBody}\n${footer}\n}`;
}

function transformCjsModule(
    source: string,
    ast: Program | null,
    filePath: string,
    metaUrl: string,
    resolveDep: (specifier: string) => string,
): string {
    let body = source;
    if (ast !== null) {
        const patches: Patch[] = [];
        const stack: Node[] = [ast];
        while (stack.length > 0) {
            const node = stack.pop()!;
            if (node.type === "CallExpression") {
                const call = node as CallExpression;
                if (
                    call.callee.type === "Identifier"
                    && call.callee.name === "require"
                    && call.arguments.length === 1
                    && call.arguments[0].type === "Literal"
                ) {
                    const argLit = call.arguments[0];
                    if (typeof argLit.value === "string") {
                        patches.push({
                            start: node.start,
                            end: node.end,
                            text: resolveDep(argLit.value),
                        });
                        continue;
                    }
                }
            }
            const rec = node as unknown as Record<string, unknown>;
            for (const val of Object.values(rec)) {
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
        body = applyPatches(source, patches);
    }
    return `function(__module, __exports, __req, __sandboxReq) {\nconst module = __module, exports = __exports, require = __sandboxReq, __filename = ${JSON.stringify(filePath)}, __dirname = ${JSON.stringify(dirname(filePath))};\n${body}\n//# sourceURL=${metaUrl}\n}`;
}

export function compilePreloadBundle(options: CompilePreloadOptions): string {
    const cacheKey = `${options.ownerKey}::${options.entryPath}`;
    const cached = bundleCache.get(cacheKey);
    if (cached !== undefined && isCachedBundleFresh(cached)) {
        return cached.bundle;
    }

    const sdkDir = locateSdkDir(options.coreDir);
    const entryReal = safeRealpathWithin(options.entryPath, options.pluginDir);
    if (!entryReal) {
        throw new Error(`Preload entry resolves outside plugin directory: ${options.entryPath}`);
    }

    const modules = new Map<string, DiscoveredModule>();
    const idByPath = new Map<string, string>();
    const stamps: Array<{ filePath: string; mtimeMs: number; size: number }> = [];
    let nextId = 0;

    const discover = (filePath: string): string => {
        const existing = idByPath.get(filePath);
        if (existing !== undefined) {
            return existing;
        }
        const id = `m${nextId++}`;
        idByPath.set(filePath, id);

        const ext = extname(filePath).toLowerCase();
        const st = statSync(filePath);
        stamps.push({ filePath, mtimeMs: st.mtimeMs, size: st.size });
        const rawSource = readFileSync(filePath, "utf8");
        const inSdk = sdkDir !== null && isPathInside(filePath, sdkDir);
        let format: DiscoveredModule["format"];
        if (ext === ".json") {
            format = "json";
        }
        else if (inSdk) {
            format = "esm";
        }
        else {
            format = detectFileFormat(filePath, rawSource, {
                pluginDir: options.pluginDir,
                manifestFormat: options.manifestFormat,
            });
        }

        let ast: Program | null = null;
        let analyzed: { deps: string[]; hasTla: boolean };
        if (format === "esm") {
            const esm = analyzeEsmSource(rawSource);
            ast = esm.ast;
            analyzed = { deps: esm.deps, hasTla: esm.hasTla };
        }
        else if (format === "cjs") {
            const cjs = analyzeCjsSource(rawSource);
            ast = cjs.ast;
            analyzed = {
                deps: cjs.deps,
                hasTla: false,
            };
        }
        else {
            analyzed = { deps: [], hasTla: false };
        }

        const record: DiscoveredModule = {
            id,
            filePath,
            rawSource,
            ast,
            format,
            resolved: new Map(),
            async: analyzed.hasTla,
        };
        modules.set(id, record);

        for (const specifier of analyzed.deps) {
            if (record.resolved.has(specifier)) {
                continue;
            }
            const target = resolveImportSpecifier(specifier, filePath, options.pluginDir, sdkDir);
            record.resolved.set(specifier, target);
            if (!target.external) {
                discover(target.filePath);
            }
        }
        return id;
    };

    const entryId = discover(entryReal);

    let propagated = true;
    while (propagated) {
        propagated = false;
        for (const record of modules.values()) {
            if (record.async) {
                continue;
            }
            for (const target of record.resolved.values()) {
                if (target.external) {
                    continue;
                }
                const childId = idByPath.get(target.filePath);
                const child = childId
                    ? modules.get(childId)
                    : undefined;
                if (child?.async) {
                    record.async = true;
                    propagated = true;
                    break;
                }
            }
        }
    }

    // Async modules await each other's completion, so a cycle would deadlock instead of settling.
    const cycleStack: string[] = [];
    const visited = new Set<string>();
    const findCycle = (id: string): string[] | null => {
        if (visited.has(id)) {
            return null;
        }
        const record = modules.get(id);
        if (!record?.async) {
            return null;
        }
        const cycleStart = cycleStack.indexOf(id);
        if (cycleStart !== -1) {
            return [
                ...cycleStack.slice(cycleStart),
                id,
            ];
        }
        cycleStack.push(id);
        for (const target of record.resolved.values()) {
            if (target.external) {
                continue;
            }
            const childId = idByPath.get(target.filePath);
            const cycle = childId
                ? findCycle(childId)
                : null;
            if (cycle) {
                return cycle;
            }
        }
        cycleStack.pop();
        visited.add(id);
        return null;
    };
    let asyncCycle: string[] | null = null;
    for (const id of modules.keys()) {
        asyncCycle = findCycle(id);
        if (asyncCycle) {
            break;
        }
    }
    if (asyncCycle) {
        const chain = asyncCycle.map(id => modules.get(id)!.filePath).join(" -> ");
        throw new Error(`Preload top-level-await modules form a cycle: ${chain}`);
    }

    for (const record of modules.values()) {
        if (record.format !== "cjs") {
            continue;
        }
        for (const [specifier, target] of record.resolved) {
            if (target.external) {
                continue;
            }
            const childId = idByPath.get(target.filePath);
            const child = childId
                ? modules.get(childId)
                : undefined;
            if (child?.async) {
                throw new Error(
                    `Preload CommonJS module "${record.filePath}" cannot require top-level-await module "${specifier}"`,
                );
            }
        }
    }

    const entryRecord = modules.get(entryId)!;

    const resolveDep = (record: DiscoveredModule): ResolveDependency => (specifier, mode) => {
        const target = record.resolved.get(specifier);
        if (!target) {
            throw new Error(`Unresolved preload import "${specifier}" from "${record.filePath}"`);
        }
        if (target.external) {
            return `__sandboxReq(${JSON.stringify(target.specifier)})`;
        }
        const childId = idByPath.get(target.filePath);
        if (!childId) {
            throw new Error(`Unresolved preload module "${target.filePath}"`);
        }
        const ref = `__req(${JSON.stringify(childId)})`;
        if (mode === "sync") {
            return ref;
        }
        const asyncRef = `__reqAsync(${JSON.stringify(childId)})`;
        return mode === "dynamic"
            ? asyncRef
            : `await ${asyncRef}`;
    };

    const registryEntries = [
        ...modules.values(),
    ]
        .map(record => {
            if (record.format === "json") {
                return `${JSON.stringify(record.id)}: function(__module) { __module.exports = ${record.rawSource}; }`;
            }
            const metaUrl = computeMetaUrl(options.ownerKey, options.pluginDir, sdkDir, record.filePath);
            const dep = resolveDep(record);
            const code = record.format === "esm"
                ? transformEsmModule(record.rawSource, record.ast!, record.filePath, metaUrl, dep, record.async)
                : transformCjsModule(record.rawSource, record.ast, record.filePath, metaUrl, spec => dep(spec, "sync"));
            return `${JSON.stringify(record.id)}: ${code}`;
        })
        .join(",\n");

    const bundle = [
        entryRecord.async
            ? "(async function(__hostRequire, __cloverContext) {"
            : "(function(__hostRequire, __cloverContext) {",
        "  const __cache = Object.create(null);",
        "  const __hasOwn = Object.prototype.hasOwnProperty;",
        "  function __sandboxReq(spec) {",
        "    if (typeof spec === \"string\" && spec.startsWith(\"node:\")) {",
        "      try { return __hostRequire(spec); } catch { return __hostRequire(spec.slice(5)); }",
        "    }",
        "    return __hostRequire(spec);",
        "  }",
        "  function __defExport(target, name, getter) {",
        "    if (!__hasOwn.call(target, name)) {",
        "      Object.defineProperty(target, name, { enumerable: true, configurable: true, get: getter });",
        "    }",
        "  }",
        "  function __toESM(mod) {",
        "    if (mod && mod.__esModule) return mod;",
        "    const out = Object.create(null);",
        "    Object.defineProperty(out, \"__esModule\", { value: true });",
        "    if (mod != null && (typeof mod === \"object\" || typeof mod === \"function\")) {",
        "      for (const k of Object.keys(mod)) {",
        "        if (k !== \"default\") __defExport(out, k, () => mod[k]);",
        "      }",
        "    }",
        "    out.default = mod;",
        "    return out;",
        "  }",
        "  function __exportStar(target, from) {",
        "    if (from != null && (typeof from === \"object\" || typeof from === \"function\")) {",
        "      for (const k of Object.keys(from)) {",
        "        if (k !== \"default\" && k !== \"__esModule\") __defExport(target, k, () => from[k]);",
        "      }",
        "    }",
        "    return target;",
        "  }",
        `  const __modules = {\n${registryEntries}\n  };`,
        "  function __req(id) {",
        "    if (__cache[id]) return __cache[id].exports;",
        "    const mod = __cache[id] = { id, loaded: false, exports: {}, pending: null };",
        "    const ret = __modules[id](mod, mod.exports, __req, __sandboxReq, __defExport, __toESM, __exportStar);",
        "    if (ret && typeof ret.then === \"function\") mod.pending = ret;",
        "    mod.loaded = true;",
        "    return mod.exports;",
        "  }",
        "  function __reqAsync(id) {",
        "    const exports = __req(id);",
        "    const mod = __cache[id];",
        "    return mod.pending ? mod.pending.then(() => mod.exports) : Promise.resolve(exports);",
        "  }",
        "  function __run(__exports) {",
        "    const __cand = (__exports && typeof __exports === \"object\" && \"default\" in __exports) ? __exports.default : __exports;",
        "    if (typeof __cand === \"function\") return __cand(__cloverContext);",
        "    const __owner = (__cand && typeof __cand === \"object\" && typeof __cand.onLoad === \"function\")",
        "      ? __cand",
        "      : (__exports && typeof __exports === \"object\" && typeof __exports.onLoad === \"function\") ? __exports : null;",
        "    if (!__owner) return undefined;",
        "    const __cleanup = __owner.onLoad(__cloverContext);",
        "    if (typeof __owner.onUnload !== \"function\") return __cleanup;",
        "    return async () => {",
        "      const __fn = await __cleanup;",
        "      if (typeof __fn === \"function\") await __fn();",
        "      await __owner.onUnload();",
        "    };",
        "  }",
        entryRecord.async
            ? `  const __entryExports = await __reqAsync(${JSON.stringify(entryId)});`
            : `  const __entryExports = __req(${JSON.stringify(entryId)});`,
        "  return __run(__entryExports);",
        "})",
    ].join("\n");

    clearPreloadCompilerCache(options.ownerKey);
    bundleCache.set(cacheKey, { bundle, stamps });
    return bundle;
}
