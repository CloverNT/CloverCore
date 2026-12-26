import type {
    CommandConfig,
    CommandExecutionResult,
    CommandOverloadInput,
    NativeCommands,
} from "../packages/sdk/src/clovernt.gen";
import type { CommandUserTarget } from "../packages/sdk/src/commands";
import assert from "node:assert/strict";
import { arg, createCommandsFacade, formatDurationMs, parseDurationDefault } from "../packages/sdk/src/commands.ts";
import { test } from "./helpers/node-test.ts";

interface MockNode {
    id: number;
    parentId: number;
    name: string;
    description: string;
    aliases: string[];
    scopes: string[];
    role: string;
    permission: string;
    prefixMode: string;
    customPrefixes: string[];
    priority: number;
    hidden: boolean;
    requireMention: boolean;
    replyOnError?: boolean;
    guards: Array<(...args: any[]) => unknown>;
    overloads: CommandOverloadInput[];
    subcommands: MockNode[];
}

function createMockNativeCommands() {
    let nextId = 1;
    const nodes = new Map<number, MockNode>();
    const roots: MockNode[] = [];
    const softEnums = new Map<string, string[]>();
    const middlewares = new Map<number, { priority: number; fn: (...args: any[]) => unknown }>();
    const permResolvers = new Map<number, { priority: number; fn: (...args: any[]) => unknown }>();
    let currentConfig: CommandConfig = {
        chatMode: "auto",
        prefixes: ["/"],
        triggerOnMention: true,
        allowSelfMessages: true,
        botAdmins: [],
        enableBuiltinHelp: true,
        quoteReplyInGroup: true,
        quoteReplyInPrivate: false,
        replyOnError: {
            parseError: true,
            permissionDenied: true,
            unknownCommand: false,
            conflict: true,
        },
        caseSensitive: false,
    };

    const native: NativeCommands = {
        registerCommand(name, description = "") {
            const id = nextId++;
            const node: MockNode = {
                id,
                parentId: 0,
                name,
                description,
                aliases: [],
                scopes: ["all"],
                role: "any",
                permission: "",
                prefixMode: "default",
                customPrefixes: [],
                priority: 0,
                hidden: false,
                requireMention: false,
                replyOnError: undefined,
                guards: [],
                overloads: [],
                subcommands: [],
            };
            nodes.set(id, node);
            roots.push(node);
            return id;
        },
        unregisterCommand(nameOrQualified) {
            const idx = roots.findIndex(r => r.name === nameOrQualified || `Demo:${r.name}` === nameOrQualified);
            if (idx === -1) {
                return false;
            }
            const [removed] = roots.splice(idx, 1);
            nodes.delete(removed.id);
            return true;
        },
        unregisterCommandById(id) {
            const node = nodes.get(id);
            if (!node) {
                return false;
            }
            nodes.delete(id);
            const idx = roots.indexOf(node);
            if (idx !== -1) {
                roots.splice(idx, 1);
            }
            return true;
        },
        addAlias(nodeId, alias) {
            nodes.get(nodeId)?.aliases.push(alias);
        },
        setDescription(nodeId, description) {
            const node = nodes.get(nodeId);
            if (node) {
                node.description = description;
            }
        },
        setScopes(nodeId, scopes) {
            const node = nodes.get(nodeId);
            if (node) {
                node.scopes = [...scopes];
            }
        },
        setRole(nodeId, role) {
            const node = nodes.get(nodeId);
            if (node) {
                node.role = role;
            }
        },
        setPermission(nodeId, permission) {
            const node = nodes.get(nodeId);
            if (node) {
                node.permission = permission;
            }
        },
        setPrefixMode(nodeId, mode) {
            const node = nodes.get(nodeId);
            if (node) {
                node.prefixMode = mode;
            }
        },
        setCustomPrefixes(nodeId, prefixes) {
            const node = nodes.get(nodeId);
            if (node) {
                node.customPrefixes = [...prefixes];
                node.prefixMode = prefixes.length > 0
                    ? "custom"
                    : "none";
            }
        },
        setPriority(nodeId, priority) {
            const node = nodes.get(nodeId);
            if (node) {
                node.priority = priority;
            }
        },
        setHidden(nodeId, hidden) {
            const node = nodes.get(nodeId);
            if (node) {
                node.hidden = hidden;
            }
        },
        setRequireMention(nodeId, requireMention) {
            const node = nodes.get(nodeId);
            if (node) {
                node.requireMention = requireMention;
            }
        },
        setReplyOnError(nodeId, replyOnError) {
            const node = nodes.get(nodeId);
            if (node) {
                node.replyOnError = replyOnError;
            }
        },
        setGuard(nodeId, guard) {
            nodes.get(nodeId)?.guards.push(guard);
        },
        createSubcommand(parentId, name, description = "") {
            const parent = nodes.get(parentId);
            if (!parent) {
                throw new Error("parent not found");
            }
            const id = nextId++;
            const sub: MockNode = {
                id,
                parentId,
                name,
                description,
                aliases: [],
                scopes: [...parent.scopes],
                role: parent.role,
                permission: parent.permission,
                prefixMode: "default",
                customPrefixes: [],
                priority: 0,
                hidden: parent.hidden,
                requireMention: parent.requireMention,
                replyOnError: parent.replyOnError,
                guards: [...parent.guards],
                overloads: [],
                subcommands: [],
            };
            nodes.set(id, sub);
            parent.subcommands.push(sub);
            return id;
        },
        addOverload(nodeId, spec) {
            nodes.get(nodeId)?.overloads.push(spec);
        },
        getQualifiedName(nodeId) {
            const node = nodes.get(nodeId);
            if (!node) {
                return "";
            }
            if (node.parentId === 0) {
                return `Demo:${node.name}`;
            }
            const parent = nodes.get(node.parentId);
            return parent
                ? `Demo:${parent.name} ${node.name}`
                : `Demo:${node.name}`;
        },
        getMeta(nodeId) {
            const r = nodes.get(nodeId);
            if (!r) {
                return;
            }
            return {
                name: r.name,
                pluginName: "Demo",
                qualifiedName: `Demo:${r.name}`,
                description: r.description,
                aliases: r.aliases,
                scopes: r.scopes,
                minRole: r.role,
                permission: r.permission,
                prefixMode: r.prefixMode,
                customPrefixes: r.customPrefixes,
                priority: r.priority,
                hidden: r.hidden,
                requireMention: r.requireMention,
                replyOnError: r.replyOnError,
                overloads: [],
                subcommands: [],
            };
        },
        registerSoftEnum(name, initialValues = []) {
            softEnums.set(name, [...initialValues]);
        },
        setSoftEnum(name, values) {
            softEnums.set(name, [...values]);
        },
        addSoftEnum(name, values) {
            const cur = new Set(softEnums.get(name) ?? []);
            for (const v of values) {
                cur.add(v);
            }
            softEnums.set(name, [...cur]);
        },
        removeSoftEnum(name, values) {
            const drop = new Set(values);
            const existing = softEnums.get(name) ?? [];
            softEnums.set(name, existing.filter(v => !drop.has(v)));
        },
        getSoftEnum(name) {
            const existing = softEnums.get(name) ?? [];
            return [...existing];
        },
        listSoftEnums() {
            return Object.fromEntries(softEnums.entries());
        },
        use(middleware, priority = 0) {
            const id = nextId++;
            middlewares.set(id, { priority, fn: middleware });
            return id;
        },
        removeMiddleware(id) {
            return middlewares.delete(id);
        },
        setPermissionResolver(resolver, priority = 0) {
            const id = nextId++;
            permResolvers.set(id, { priority, fn: resolver });
            return id;
        },
        removePermissionResolver(id) {
            return permResolvers.delete(id);
        },
        async execute(line): Promise<CommandExecutionResult> {
            return {
                status: "ok",
                ok: true,
                matchedCommand: line,
                qualifiedName: `Demo:${line}`,
                subcommandPath: "",
                plainText: `exec:${line}`,
                segments: [],
                entries: [],
                data: undefined,
                error: undefined,
                durationMs: 1,
            };
        },
        async executeSegments(segments): Promise<CommandExecutionResult> {
            return {
                status: "ok",
                ok: true,
                matchedCommand: "segments",
                qualifiedName: "Demo:segments",
                subcommandPath: "",
                plainText: `segments:${segments.length}`,
                segments,
                entries: [],
                data: undefined,
                error: undefined,
                durationMs: 1,
            };
        },
        complete(line) {
            return [
                {
                    value: `${line}complete`,
                    display: `${line}complete`,
                    description: "mock",
                    kind: "command",
                },
            ];
        },
        list() {
            return roots.map(r => ({
                name: r.name,
                pluginName: "Demo",
                qualifiedName: `Demo:${r.name}`,
                description: r.description,
                aliases: r.aliases,
                scopes: r.scopes,
                minRole: r.role,
                permission: r.permission,
                prefixMode: r.prefixMode,
                customPrefixes: r.customPrefixes,
                priority: r.priority,
                hidden: r.hidden,
                requireMention: r.requireMention,
                replyOnError: r.replyOnError,
                overloads: [],
                subcommands: [],
            }));
        },
        find(nameOrQualified) {
            const r = roots.find(n => n.name === nameOrQualified || `Demo:${n.name}` === nameOrQualified);
            return r
                ? native.getMeta(r.id)
                : undefined;
        },
        config() {
            return currentConfig;
        },
        setConfig(cfg) {
            currentConfig = cfg;
        },
        reloadConfig() {
            return currentConfig;
        },
        effectiveChatMode() {
            return currentConfig.chatMode === "auto"
                ? "off"
                : currentConfig.chatMode;
        },
        isChatEnabled() {
            const eff = currentConfig.chatMode === "auto"
                ? "off"
                : currentConfig.chatMode;
            return eff !== "off";
        },
    };

    return {
        native,
        nodes,
        roots,
        softEnums,
        middlewares,
        permResolvers,
    };
}

void test("parseDurationDefault and formatDurationMs support compound and Chinese durations", () => {
    assert.deepEqual(parseDurationDefault("10m"), { ms: 600_000, seconds: 600, text: "10m" });
    assert.deepEqual(parseDurationDefault("1h30m"), { ms: 5_400_000, seconds: 5400, text: "1h30m" });
    assert.deepEqual(parseDurationDefault("2小时15分钟"), { ms: 8_100_000, seconds: 8100, text: "2h15m" });
    assert.deepEqual(parseDurationDefault("45"), { ms: 45_000, seconds: 45, text: "45s" });
    assert.equal(formatDurationMs(0), "0s");
    assert.equal(formatDurationMs(500), "500ms");
    assert.throws(() => parseDurationDefault("10lightyears"));
});

void test("createCommandsFacade wires schemas, defaults, flags, custom parsers, and cleanup", async () => {
    const mock = createMockNativeCommands();
    const commands = createCommandsFacade(mock.native);
    assert.equal(createCommandsFacade(commands), commands, "createCommandsFacade is idempotent");

    const targets = commands.softEnum("targets", ["alpha", "beta"]).add("gamma").remove("beta");
    assert.deepEqual(targets.values(), ["alpha", "gamma"]);
    assert.deepEqual(commands.listSoftEnums(), {
        targets: ["alpha", "gamma"],
    });

    let captured: {
        target: CommandUserTarget;
        durationSeconds: number;
        reason?: string;
        customPort: number;
        silent: boolean;
        hasSilent: boolean;
    } | null = null;

    const group = commands
        .command("group", "Group moderation")
        .alias("g", "群管")
        .scopes("group")
        .role("groupAdmin")
        .permission("demo.group.manage");

    const mute = group
        .subcommand("mute", "Mute member")
        .overload({
            target: arg.user("Target member").fallbackQuote(),
            duration: arg.duration("Duration").default("10m"),
            port: arg.custom(raw => Number.parseInt(raw, 10) * 2, "port", "Doubled port"),
            reason: arg.rest("Reason").optional(),
        }, "Mute a member with duration")
        .flag("silent", { short: "s", description: "Silent mode" })
        .execute(async (cmd, args) => {
            captured = {
                target: args.target,
                durationSeconds: args.duration.seconds,
                reason: args.reason,
                customPort: args.port,
                silent: cmd.flags.silent,
                hasSilent: cmd.hasFlag("silent"),
            };
        });

    assert.equal(mute.qualifiedName, "Demo:group mute");
    const muteNode = mock.nodes.get(mute.id);
    assert.ok(muteNode);
    assert.equal(muteNode.overloads.length, 1);
    const ov = muteNode.overloads[0];
    assert.equal(ov.params.length, 4);
    assert.equal(ov.params[0].kind, "user");
    assert.equal(ov.params[0].fallbackQuote, true);
    assert.equal(ov.params[1].kind, "duration");
    assert.equal(ov.params[1].hasDefault, true);
    assert.equal(ov.params[1].defaultDisplay, "10m");
    assert.equal(ov.params[2].kind, "custom");
    assert.equal(ov.params[2].typeName, "port");
    assert.equal(ov.params[3].kind, "rest");
    assert.equal(ov.params[3].optional, true);
    assert.equal(ov.flags?.[0].name, "silent");
    assert.equal(ov.flags?.[0].shortName, "s");

    const fakeTarget: CommandUserTarget = {
        uin: 123456,
        uid: "u_123",
        name: "Alice",
        display: "Alice",
        fromMention: true,
        fromQuote: false,
    };

    await ov.execute(
        {
            origin: { kind: "group" },
            output: {},
            commandName: "group",
            qualifiedName: "Demo:group mute",
            pluginName: "Demo",
            subcommandPath: "mute",
            flags: {},
            reply: async () => ({}),
        },
        [fakeTarget, null, "40", undefined],
        {},
    );

    assert.deepEqual(captured, {
        target: fakeTarget,
        durationSeconds: 600,
        reason: undefined,
        customPort: 80,
        silent: false,
        hasSilent: false,
    });

    // Middleware & permission resolver return working Cleanup handles.
    const offMw = commands.use(async (_mw, next) => {
        await next();
    }, 10);
    assert.equal(mock.middlewares.size, 1);
    offMw();
    assert.equal(mock.middlewares.size, 0);

    const offPerm = commands.setPermissionResolver(() => true, 5);
    assert.equal(mock.permResolvers.size, 1);
    offPerm();
    assert.equal(mock.permResolvers.size, 0);

    // Execution, completion, and chatMode status/hot-toggle proxies.
    assert.equal(commands.config().chatMode, "auto");
    assert.equal(commands.effectiveChatMode(), "off");
    assert.equal(commands.isChatEnabled(), false);
    commands.setConfig({
        ...commands.config(),
        chatMode: "selfOnly",
    }, false);
    assert.equal(commands.effectiveChatMode(), "selfOnly");
    assert.equal(commands.isChatEnabled(), true);

    const res = await commands.execute("/status");
    assert.equal(res.ok, true);
    assert.equal(res.plainText, "exec:/status");
    assert.equal(commands.complete("/st")[0].value, "/stcomplete");

    const quietCmd = commands.command("quiet", "Silent mention-only command")
        .requireMention()
        .silentOnError()
        .execute(() => {});
    const quietMeta = quietCmd.meta();
    assert.ok(quietMeta);
    assert.equal(quietMeta.requireMention, true);
    assert.equal(quietMeta.replyOnError, false);
    assert.equal(commands.find("quiet")?.qualifiedName, "Demo:quiet");
    assert.equal(commands.find("nonexistent"), undefined);
});
