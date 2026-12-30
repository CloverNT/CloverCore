import type { TestContext } from "./helpers/node-test.ts";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { cpSync, existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join, resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { test } from "./helpers/node-test.ts";

const require = createRequire(import.meta.url);

interface BuiltMessage {
    type?: string;
    uin?: number;
    msgId?: string;
    msgSeq?: number;
    id?: number;
    text?: string;
}

interface MessageBuilderInstance {
    reply: (msgId: string, msgSeq?: number | bigint) => MessageBuilderInstance;
    at: (uin: number, name?: string) => MessageBuilderInstance;
    text: (text: string) => MessageBuilderInstance;
    face: (id: number) => MessageBuilderInstance;
    image: (url: string, options?: { summary?: string }) => MessageBuilderInstance;
    build: () => BuiltMessage[];
}

type MessageBuilderCtor = new () => MessageBuilderInstance;

interface PeerInfo {
    chatType: number;
    peerUid: string;
}

interface PeersApi {
    group: (id: number) => PeerInfo;
}

interface EventPriorityMap {
    Monitor: number;
    Lowest: number;
    Low: number;
    Normal: number;
    High: number;
    Highest: number;
}

interface WireApi {
    struct: (fields: Record<string, unknown>) => unknown;
    u32: unknown;
    str: unknown;
}

type PluginDefiner = <T>(fn: T) => T;

interface SdkModule {
    definePlugin: PluginDefiner;
    definePreloadPlugin: PluginDefiner;
    defineRendererPlugin: PluginDefiner;
    EventPriority: EventPriorityMap;
    MessageBuilder: MessageBuilderCtor;
    Peers: PeersApi;
    ChatType: { Group: number };
    Wire: WireApi;
    encodeWire: (schema: unknown, value: unknown) => unknown;
    decodeWire: (schema: unknown, value: unknown) => unknown;
}

interface BuiltinPreloadModule {
    definePreloadPlugin: PluginDefiner;
}

interface BuiltinRendererModule {
    defineRendererPlugin: PluginDefiner;
}

interface BuiltinElectronModule {
    app: { isReady: () => boolean };
    BrowserWindow: { getAllWindows: () => unknown[] };
}

// definePlugin returns the init function unchanged; used to assert identity.
function setup(): void {
}

void test("published SDK resolves in a downstream plugin without exposing framework DTOs", async (t: TestContext) => {
    const root = resolve(import.meta.dirname, "..");
    const consumer = mkdtempSync(join(root, "node_modules", ".sdk-consumer-"));
    t.after(() => rmSync(consumer, { recursive: true, force: true }));
    const output = join(consumer, "node_modules", "@clovernt", "sdk");
    mkdirSync(dirname(output), { recursive: true });
    cpSync(join(root, "dist", "sdk"), output, { recursive: true });
    for (const f of ["README.md", "LICENSE", "package.json"]) {
        assert.ok(existsSync(join(output, f)), `${f} is shipped`);
    }

    const sdk = (await import(pathToFileURL(join(output, "index.js")).href)) as unknown as SdkModule;
    assert.deepEqual(Object.keys(sdk).sort(), [
        "ChatType",
        "EventPriority",
        "MessageBuilder",
        "Peers",
        "Wire",
        "WireError",
        "WireErrorCode",
        "WireFlags",
        "WireReader",
        "WireWriter",
        "arg",
        "clovernt",
        "cloverntPreload",
        "cloverntRenderer",
        "createCommandsFacade",
        "decodeWire",
        "decodeWireArgs",
        "definePlugin",
        "definePreloadPlugin",
        "defineRendererPlugin",
        "encodeWire",
        "encodeWireArgs",
        "encodeWireError",
        "encodeWireVoid",
        "fnv1a64",
        "formatDurationMs",
        "ir",
        "nt",
        "parseDurationDefault",
        "seg",
    ]);
    assert.equal(sdk.definePlugin(setup), setup);
    assert.equal(sdk.definePreloadPlugin(setup), setup);
    assert.equal(sdk.defineRendererPlugin(setup), setup);
    assert.equal(sdk.EventPriority.Monitor, -128);
    assert.ok(sdk.EventPriority.Monitor < sdk.EventPriority.Lowest);
    assert.ok(sdk.EventPriority.Lowest < sdk.EventPriority.Low);
    assert.ok(sdk.EventPriority.Low < sdk.EventPriority.Normal);
    assert.ok(sdk.EventPriority.Normal < sdk.EventPriority.High);
    assert.ok(sdk.EventPriority.High < sdk.EventPriority.Highest);

    const built = new sdk.MessageBuilder()
        .reply("7400000042", 88)
        .at(10001, "Alice")
        .text(" hello ")
        .face(14)
        .image("file:///demo.png", { summary: "[Demo]" })
        .build();
    assert.equal(built.length, 5);
    assert.equal(built[0].type, "reply");
    assert.equal(built[0].msgId, "7400000042");
    assert.equal(built[0].msgSeq, 88);
    assert.equal(built[1].type, "at");
    assert.equal(built[1].uin, 10001);
    assert.equal(built[2].text, " hello ");
    assert.equal(built[3].type, "face");
    assert.equal(built[3].id, 14);
    assert.equal(sdk.Peers.group(987654).chatType, sdk.ChatType.Group);
    assert.equal(sdk.Peers.group(987654).peerUid, "987654");

    const sampleSchema = sdk.Wire.struct({ seq: sdk.Wire.u32, tag: sdk.Wire.str });
    const encodedSample = sdk.encodeWire(sampleSchema, { seq: 7, tag: "sdk" });
    assert.deepEqual(sdk.decodeWire(sampleSchema, encodedSample), { seq: 7, tag: "sdk" });

    const builtinNt = (await import(pathToFileURL(join(output, "builtins", "nt.js")).href)) as unknown as Record<string, unknown>;
    const builtinEvents = (await import(pathToFileURL(join(output, "builtins", "events.js")).href)) as unknown as Record<string, unknown>;
    const builtinCommands = (await import(pathToFileURL(join(output, "builtins", "commands.js")).href)) as unknown as Record<string, unknown>;
    const builtinBridge = (await import(pathToFileURL(join(output, "builtins", "bridge.js")).href)) as unknown as Record<string, unknown>;
    const builtinStorage = (await import(pathToFileURL(join(output, "builtins", "storage.js")).href)) as unknown as Record<string, unknown>;
    const builtinPreload = (await import(pathToFileURL(join(output, "builtins", "preload.js")).href)) as unknown as Record<string, unknown> & BuiltinPreloadModule;
    const builtinRenderer = (await import(pathToFileURL(join(output, "builtins", "renderer.js")).href)) as unknown as Record<string, unknown> & BuiltinRendererModule;
    assert.equal(existsSync(join(output, "builtins", "electron-headless.js")), false, "headless electron shim is not published in @clovernt/sdk");
    assert.equal(existsSync(join(output, "sdk")), false, "dist/sdk is flattened without redundant sdk/sdk nesting");
    const builtinElectron = (await import(pathToFileURL(join(root, "dist", "framework", "electron-headless.js")).href)) as unknown as BuiltinElectronModule;
    assert.equal(typeof builtinNt.message, "object");
    assert.equal(typeof builtinNt.ocr, "object");
    assert.equal(typeof builtinNt.cache, "object");
    assert.equal(typeof builtinNt.auth, "object");
    assert.equal(typeof builtinNt.friend, "object");
    assert.equal(typeof builtinNt.user, "object");
    assert.equal(builtinNt.friends, undefined);
    assert.equal(builtinNt.profile, undefined);
    assert.equal(typeof builtinNt.vas, "object");
    assert.equal(typeof builtinNt.isReady, "function");
    assert.equal(typeof builtinEvents.on, "function");
    assert.equal(typeof builtinCommands.command, "function");
    assert.equal(typeof builtinCommands.arg, "object");
    assert.equal(typeof builtinCommands.execute, "function");
    assert.equal(typeof builtinCommands.effectiveChatMode, "function");
    assert.equal(typeof builtinCommands.isChatEnabled, "function");
    assert.equal(typeof builtinBridge.handle, "function");
    assert.equal(typeof builtinStorage.config, "function");
    assert.equal(typeof builtinStorage.storage, "function");
    assert.equal(typeof builtinStorage.sqlite, "function");
    assert.equal(typeof builtinPreload.bridge, "object");
    assert.equal(typeof builtinPreload.log, "function");
    assert.equal(typeof builtinPreload.invoke, "function");
    assert.equal(typeof builtinPreload.send, "function");
    assert.equal(typeof builtinPreload.on, "function");
    assert.equal(builtinPreload.definePreloadPlugin(setup), setup);
    assert.equal(builtinRenderer.defineRendererPlugin(setup), setup);
    for (const key of [
        "ui",
        "runtime",
        "fonts",
        "bridge",
        "page",
        "dom",
        "webpack",
        "stores",
        "vue",
        "chat",
    ]) {
        assert.equal(typeof builtinRenderer[key], "object", `clover:renderer exports ${key}`);
    }
    assert.equal(builtinRenderer.registerSettingsPage, undefined);
    assert.equal(builtinElectron.app.isReady(), false);
    assert.deepEqual(builtinElectron.BrowserWindow.getAllWindows(), []);

    writeFileSync(join(consumer, "consumer.ts"), [
        "import {ChatType, clovernt, decodeWire, definePlugin, encodeWire, EventPriority, MessageBuilder, nt, Peers, seg, Wire, type Bridge, type CloverBuiltinEventMap, type CloverContext, type CloverRendererBridgeApi, type HostEnvironment, type InferWire, type NtClientApi, type Packet, type PluginListing, type PreloadCleanup, type PreloadPluginHooks, type PreloadPluginSetup, type SettingsPageConfig, type SettingsPagePlacement} from \"@clovernt/sdk\";",
        "import {nt as subpathNt} from \"@clovernt/sdk/nt\";",
        "import {definePreloadPlugin as subpathDefinePreload} from \"@clovernt/sdk/plugin\";",
        "import {MessageBuilder as SubpathBuilder, seg as subpathSeg} from \"@clovernt/sdk/msg\";",
        "import {message as virtMsg, ocr as virtOcr, cache as virtCache, auth as virtAuth, friend as virtFriend, user as virtUser, isReady as virtReady} from \"clover:nt\";",
        "import {on as virtOn, EventPriority as VirtPrio} from \"clover:events\";",
        "import {arg as virtArg, command as virtCommand, effectiveChatMode as virtEffMode, execute as virtExecCmd, isChatEnabled as virtChatEnabled, softEnum as virtSoftEnum} from \"clover:commands\";",
        "import {arg as subpathArg, type CommandChatMode, type EffectiveCommandChatMode} from \"@clovernt/sdk/commands\";",
        "import {handle as virtHandle} from \"clover:bridge\";",
        "import {config as virtConfig, sqlite as virtSqlite, storage as virtStore} from \"clover:storage\";",
        "import {cloverntPreload as corePreload} from \"clover:core\";",
        "import {bridge as preloadBridge, definePreloadPlugin as virtDefPreload, invoke as preloadInvoke, log as preloadLog, on as preloadOn, send as preloadSend} from \"clover:preload\";",
        "import {page as virtPage, dom as virtDom, webpack as virtWebpack, stores as virtStores, vue as virtVue, chat as virtChat, ui as virtUi, defineRendererPlugin as virtDefRenderer} from \"clover:renderer\";",
        "import {cloverntPreload, cloverntRenderer, definePreloadPlugin, defineRendererPlugin, type Cleanup, type CloverFontSettings, type CloverPanelHandle, type CloverPluginInfo, type CloverPreloadContext, type CloverRendererContext, type CloverRuntimeInfo, type JsManifest, type ManifestLoadOrder, type ManifestStorageBackend, type PreloadCloverApi, type StorageBackendType, type TypedPluginStorage, type TypedSqliteDatabase, type TypedStorageCollection} from \"@clovernt/sdk\";",
        "void subpathNt; void SubpathBuilder; void subpathSeg; void virtMsg; void virtOcr; void virtCache; void virtAuth; void virtFriend; void virtUser; void virtReady; void virtOn; void VirtPrio; void virtArg; void virtCommand; void virtEffMode; void virtExecCmd; void virtChatEnabled; void virtSoftEnum; void subpathArg; void virtHandle; void virtConfig; void virtSqlite; void virtStore; void corePreload; void preloadBridge; void virtDefPreload; void preloadInvoke; void preloadLog; void preloadOn; void preloadSend; void virtPage; void virtDom; void virtWebpack; void virtStores; void virtVue; void virtChat; void virtUi; void virtDefRenderer; void cloverntPreload;",
        "definePreloadPlugin((ctx: CloverPreloadContext) => {",
        "    const apiCheck: PreloadCloverApi = ctx; void apiCheck;",
        "    const pluginName: string = ctx.name; ctx.logger.info(pluginName);",
        "    void ctx.bridge.plugin(\"Target\").call(\"ping\", 1);",
        "    void ctx.invoke(\"demo:get\"); ctx.send(\"demo:fire\", 1);",
        "    const off = ctx.on(\"demo:evt\", () => {}); off();",
        "    // @ts-expect-error Preload context does not expose main-process nt client.",
        "    void ctx.nt;",
        "    // @ts-expect-error Preload context does not expose main-world DOM hooks.",
        "    void ctx.dom;",
        "});",
        "defineRendererPlugin((ctx: CloverRendererContext) => {",
        "    const pluginName: string = ctx.name; ctx.logger.info(pluginName);",
        "    const offUnload: Cleanup = ctx.onUnload(() => {}); offUnload();",
        "    void ctx.ui; void ctx.page; void ctx.bridge.plugin(\"Target\");",
        "    // @ts-expect-error Renderer context does not expose main-process nt client.",
        "    void ctx.nt;",
        "});",
        "const SampleWire = Wire.struct({seq: Wire.u32, label: Wire.optional(Wire.str)});",
        "type SamplePayload = InferWire<typeof SampleWire>;",
        "const _wireRoundtrip: SamplePayload = decodeWire(SampleWire, encodeWire(SampleWire, {seq: 1, label: \"ok\"})); void _wireRoundtrip;",
        "const _checkBuiltinTopic: keyof CloverBuiltinEventMap = \"clovernt:packet-send\"; void _checkBuiltinTopic;",
        "const _checkGroupTopic: keyof CloverBuiltinEventMap = \"clovernt:group-message\"; void _checkGroupTopic;",
        "declare module \"@clovernt/sdk\" {",
        "    interface CloverEventMap {",
        "        \"demo:rpc\": [req: string, reply: (ok: boolean) => number];",
        "        \"demo:ping\": void;",
        "    }",
        "}",
        "definePlugin((ctx: CloverContext) => {",
        "    const pluginBridge: Bridge = ctx.bridge; void pluginBridge;",
        "    const env: HostEnvironment = ctx.env; const hasUI: boolean = env.hasUI; void hasUI;",
        "    const ntClient: NtClientApi = ctx.nt; const vasApi = ctx.nt.vas; void ntClient; void vasApi; void nt;",
        "    const offApp: Cleanup = ctx.app.on(\"browser-window-created\", () => {}); offApp();",
        "    const offIpcMain: Cleanup = ctx.ipcMain.on(\"demo\", () => {}); offIpcMain();",
        "    const offUnload: Cleanup = ctx.onUnload(() => {}); offUnload();",
        "    const offIpc: Cleanup = ctx.ipc.intercept(\"sendMsg\", { onRequest(args, c) { void args; void c.windowKind; } }, { priority: 0, windows: [\"main\", \"chat\"] }); offIpc();",
        "    const offWin: Cleanup = ctx.windows.onBeforeCreate(opts => { opts.width = 900; if (opts.webPreferences) opts.webPreferences.backgroundThrottling = false; }); offWin();",
        "    ctx.events.on(\"clovernt:vas-profile-change\", (ev) => { void ev.vasInfo.pendantId; });",
        "    ctx.events.on(\"clovernt:command-executed\", (ev) => { const dur: number = ev.durationMs; const ok: boolean = ev.succeeded; void dur; void ok; });",
        "    ctx.commands.command(\"status\", \"Status\").alias(\"stat\").execute(async (cmd) => { cmd.output.success(cmd.qualifiedName); });",
        "    ctx.commands.command(\"group\", \"Group\").scopes(\"group\").role(\"groupAdmin\").permission(\"demo.group\").subcommand(\"mute\", \"Mute\").overload({",
        "        target: virtArg.user(\"Target\").fallbackQuote(),",
        "        duration: virtArg.duration(\"Duration\").default(\"10m\"),",
        "        mode: virtArg.enum([\"soft\", \"hard\"] as const),",
        "        reason: virtArg.rest(\"Reason\").optional(),",
        "    }).flag(\"silent\", { short: \"s\" }).execute(async (cmd, args) => {",
        "        const uin: number = args.target.uin;",
        "        const secs: number = args.duration.seconds;",
        "        const mode: \"soft\" | \"hard\" = args.mode;",
        "        const reason: string | undefined = args.reason;",
        "        const silent: boolean = cmd.flags.silent;",
        "        void uin; void secs; void mode; void reason; void silent;",
        "        // @ts-expect-error args.duration is CommandDuration, not string.",
        "        const badDur: string = args.duration; void badDur;",
        "        // @ts-expect-error args.mode is narrowed to \"soft\" | \"hard\".",
        "        const badMode: \"other\" = args.mode; void badMode;",
        "        // @ts-expect-error args.reason is optional (string | undefined).",
        "        const badReason: string = args.reason; void badReason;",
        "    });",
        "    const se = ctx.commands.softEnum(\"targets\", [\"a\"]).add(\"b\"); void se.values();",
        "    const cfgChatMode: CommandChatMode = ctx.commands.config().chatMode;",
        "    const effChatMode: EffectiveCommandChatMode = ctx.commands.effectiveChatMode();",
        "    const chatEnabled: boolean = ctx.commands.isChatEnabled();",
        "    void cfgChatMode; void effChatMode; void chatEnabled;",
        "    const offMw: Cleanup = ctx.commands.use(async (mw, next) => { void mw.command.qualifiedName; await next(); }); offMw();",
        "    const offPerm: Cleanup = ctx.commands.setPermissionResolver((_origin, _cmd, node) => node.length > 0); offPerm();",
        "    void ctx.commands.execute(\"/status\");",
        "    ctx.storage.set(\"counter\", 1);",
        "    const countVal: number = ctx.storage.get(\"counter\", 0); const maybeCount: number | undefined = ctx.storage.get<number>(\"counter\"); void countVal; void maybeCount;",
        "    const backendKind: StorageBackendType = ctx.storage.backend; const manifestBackend: ManifestStorageBackend = backendKind; void manifestBackend;",
        "    const loadOrderHint: ManifestLoadOrder = \"last\"; const sampleManifest: JsManifest = { name: \"Demo\", type: \"js\", entry: \"main.js\", loadOrder: loadOrderHint }; void sampleManifest;",
        "    // @ts-expect-error ManifestLoadOrder rejects unknown order hints.",
        "    const badLoadOrder: ManifestLoadOrder = \"earliest\"; void badLoadOrder;",
        "    interface TodoDoc { title: string; points: number; tags?: string[] }",
        "    const todos: TypedStorageCollection<TodoDoc> = ctx.storage.collection<TodoDoc>(\"todos\");",
        "    const todoId: string = todos.insert({ title: \"Write tests\", points: 5, tags: [\"sdk\"] });",
        "    const oneTodo = todos.findOne({ points: { $gte: 3 }, \"meta.active\": true }); void oneTodo?._id; void oneTodo?.title;",
        "    const manyTodos = todos.find({ $or: [{ title: { $contains: \"Write\" } }, { points: 5 }] }, { sort: { points: \"desc\" }, limit: 10, offset: 0 }); void manyTodos;",
        "    todos.updateById(todoId, { $inc: { points: 1 }, $push: { tags: \"sqlite\" }, $set: { title: \"Done\" } });",
        "    todos.ensureIndex(\"points\", { unique: false });",
        "    // @ts-expect-error TypedStorageCollection rejects unknown top-level filter field.",
        "    todos.find({ unknownField: 123 });",
        "    // @ts-expect-error TypedStorageCollection $inc only accepts numeric fields of T.",
        "    todos.updateById(todoId, { $inc: { title: 1 } });",
        "    const txCount: number = ctx.storage.transaction(() => todos.count(), \"immediate\"); void txCount;",
        "    const rawDb: TypedSqliteDatabase | null = ctx.storage.sqlite();",
        "    const row = rawDb?.queryOne<{ cnt: number }>(\"SELECT COUNT(*) AS cnt FROM kv WHERE k = ?\", [\"counter\"]); void row?.cnt;",
        "    const altStore: TypedPluginStorage = ctx.openStorage({ backend: \"json\", autoMigrate: false }); void altStore;",
        "    const customDb: TypedSqliteDatabase = ctx.sqlite(\"analytics.db\", { readOnly: false }); customDb.run(\"INSERT INTO t VALUES (:x)\", { x: 1 });",
        "    void clovernt.storage({ backend: \"sqlite\" }); void clovernt.storage(\"OtherPlugin\", { backend: \"json\" }); void clovernt.sqlite();",
        "    const cfg = ctx.config({ prefix: \"!\", enabled: true });",
        "    const prefix: string = cfg.get(\"prefix\"); cfg.set(\"enabled\", false); void prefix;",
        "    ctx.onReady((readyEv) => { void readyEv?.uin; });",
        "    ctx.logger.info(ctx.name);",
        "    ctx.events.once(\"ready\", () => {}, EventPriority.Normal);",
        "    ctx.events.on(\"clovernt:group-message\", async (msg, ev) => {",
        "        const gId: bigint = msg.groupId; void gId; void msg.vasInfo?.pendantId;",
        "        if (ev.canCancel && msg.rawText === \"block\") ev.cancel();",
        "        await msg.reply(new MessageBuilder().at(msg.senderUin).text(\" pong \").add(seg.face(14)));",
        "        await msg.react(66);",
        "        await msg.recall();",
        "        await ctx.nt.message.sendMessage(Peers.group(Number(msg.groupId)), [seg.text(\"ok\"), seg.dice(6)]);",
        "        void ChatType.Group;",
        "    });",
        "    ctx.events.on(\"clovernt:ready\", (_ready, ev) => {",
        "        // @ts-expect-error clovernt:ready is non-cancellable.",
        "        ev.cancel();",
        "    });",
        "    const offSend = ctx.events.on(\"clovernt:packet-send\", (pkt, ev) => {",
        "        pkt.body = new Uint8Array([1, 2, 3]);",
        "        if (ev.canCancel) ev.cancel();",
        "    }, EventPriority.High);",
        "    ctx.events.off(offSend);",
        "    ctx.events.on(\"clovernt:dll-load\", (info, ev) => {",
        "        const base: number | bigint = info.baseAddress; void base;",
        "        // @ts-expect-error clovernt:dll-load is non-cancellable.",
        "        ev.cancel();",
        "    });",
        "    ctx.events.on(\"clovernt:credential\", (_cred, ev) => {",
        "        // @ts-expect-error clovernt:credential is non-cancellable.",
        "        ev.cancel();",
        "    });",
        "    ctx.events.monitor(\"clovernt:packet-send\", (pkt, ev) => {",
        "        void pkt.command; void ev.cancelled;",
        "        // @ts-expect-error Monitor listeners receive readonly payloads.",
        "        pkt.body = new Uint8Array(0);",
        "        // @ts-expect-error Monitor listeners cannot cancel events.",
        "        ev.cancel();",
        "    });",
        "    ctx.events.on(\"clovernt:packet-send\", (pkt, ev) => {",
        "        void pkt.command; void ev.cancelled;",
        "        // @ts-expect-error Monitor priority on() listeners receive readonly payloads.",
        "        pkt.body = new Uint8Array(0);",
        "        // @ts-expect-error Monitor priority on() listeners cannot cancel events.",
        "        ev.cancel();",
        "    }, EventPriority.Monitor);",
        "    ctx.events.once(\"clovernt:packet-send\", (pkt, ev) => {",
        "        void pkt.command; void ev.cancelled;",
        "        // @ts-expect-error Monitor priority once() listeners receive readonly payloads.",
        "        pkt.body = new Uint8Array(0);",
        "        // @ts-expect-error Monitor priority once() listeners cannot cancel events.",
        "        ev.cancel();",
        "    }, EventPriority.Monitor);",
        "    ctx.events.on(\"demo:rpc\", (req, reply, ev) => {",
        "        const n: number = reply(req.length > 0); void n; void ev.sourcePlugin;",
        "    });",
        "    const cancelledRpc: boolean = ctx.events.emit(\"demo:rpc\", \"hello\", (ok) => (ok ? 1 : 0)); void cancelledRpc;",
        "    ctx.events.emit(\"demo:ping\");",
        "    // @ts-expect-error Wrong argument types for typed CloverEventMap topic.",
        "    ctx.events.emit(\"demo:rpc\", 123);",
        "    // @ts-expect-error Plugins cannot spoof clovernt:* kernel topics.",
        "    ctx.events.emit(\"clovernt:packet-send\", {} as Packet);",
        "    // @ts-expect-error Plugins cannot spoof clovernt:group-message kernel topics.",
        "    ctx.events.emit(\"clovernt:group-message\", {} as any);",
        "    // @ts-expect-error Plugins cannot emit arbitrary clovernt:* reserved namespace topics.",
        "    ctx.events.emit(\"clovernt:fake-kernel-event\", 1);",
        "});",
        "const plugins: PluginListing[] = clovernt.plugins; const queued: number = clovernt.rescan(); const isDis: boolean = clovernt.isPluginDisabled(\"Demo\"); void plugins; void queued; void isDis; void clovernt.enablePlugin; void clovernt.disablePlugin;",
        "const pg: [boolean, number, boolean, boolean, boolean] = [clovernt.packet.guardAvailable(), clovernt.packet.patchGuardState(), clovernt.packet.patchGuardActive(), clovernt.packet.patchGuardEnabledNext(), clovernt.packet.patchGuardRestartPending()]; void pg;",
        "const recv = clovernt.packet.receive(\"cmd\", 100); const injected: boolean | undefined = recv?.injected; void injected;",
        "const page: SettingsPageConfig = {id: \"p\", title: \"P\", render: host => host};",
        "declare const rendererHostEl: HTMLElement;",
        "if (typeof document !== \"undefined\") {",
        "    const unregister: Cleanup = cloverntRenderer.ui.registerSettingsPage(page); unregister();",
        "    const placement: SettingsPagePlacement = \"sidebar\"; cloverntRenderer.ui.registerSettingsPage({...page, id: \"s\", placement})();",
        "    // @ts-expect-error Pages are placed in the panel or the sidebar only.",
        "    cloverntRenderer.ui.registerSettingsPage({...page, placement: \"toolbar\"});",
        "    const panel: CloverPanelHandle = cloverntRenderer.ui.mount(rendererHostEl, {route: \"plugins\"}); panel.onChange(() => void panel.title)(); panel.navigate(\"fonts\"); panel.dispose();",
        "    cloverntRenderer.ui.setHost({open: (target: string) => void target}, {about: false}); cloverntRenderer.ui.setHost(null);",
        "    const offPages: () => void = cloverntRenderer.ui.onSettingsPagesChange((pages) => void pages.length); offPages(); const dev: boolean = cloverntRenderer.ui.isDeveloperMode(); void dev;",
        "    const listed: Promise<CloverPluginInfo[]> = cloverntRenderer.runtime.plugins(); const runtimeInfo: Promise<CloverRuntimeInfo> = cloverntRenderer.runtime.info(); void listed; void runtimeInfo;",
        "    void cloverntRenderer.runtime.reloadPlugin(\"cloverjs:Greeting\"); void cloverntRenderer.runtime.enablePlugin(\"cloverjs:Greeting\"); void cloverntRenderer.runtime.disablePlugin(\"cloverjs:Greeting\"); void cloverntRenderer.runtime.openFolder({plugin: \"Greeting\"});",
        "    const chosen: Promise<CloverFontSettings> = cloverntRenderer.fonts.set(\"mono\", {family: \"Cascadia Code\"}); void chosen;",
        "    cloverntRenderer.ui.toast(\"Saved\", \"success\");",
        "    const toggleEl: HTMLElement = cloverntRenderer.ui.components.toggle({checked: true, onChange: (v: boolean) => void v}); void toggleEl;",
        "    const selectEl: HTMLElement = cloverntRenderer.ui.components.select({value: \"a\", options: [{value: \"a\", label: \"A\"}], onChange: (v: \"a\") => void v}); void selectEl;",
        "    void cloverntRenderer.page.whenReady(); void cloverntRenderer.webpack.patchProto; void cloverntRenderer.vue.onComponent; void cloverntRenderer.chat.onMessage;",
        "}",
        "// @ts-expect-error Guard controls stay on CloverNT's developer page.",
        "void cloverntRenderer.runtime.setGuard;",
        "// @ts-expect-error The fonts are \"ui\" and \"mono\".",
        "void cloverntRenderer.fonts.set(\"emoji\", {family: \"x\"});",
        "const subpathEntry: PreloadPluginSetup = subpathDefinePreload((ctx: CloverPreloadContext): PreloadCleanup => () => void ctx.invoke(\"x\")); void subpathEntry;",
        "const preloadEntry: PreloadPluginSetup = definePreloadPlugin((ctx) => () => void ctx.send(\"bye\")); void preloadEntry;",
        "const preloadBridgeApi: CloverPreloadContext = {} as CloverPreloadContext; void preloadBridgeApi.bridge;",
        "const preloadHooks: PreloadPluginHooks = definePreloadPlugin({onLoad: (ctx) => void ctx.log(\"p\").info(\"up\"), onUnload: () => {}}); void preloadHooks;",
        "// @ts-expect-error Preload entries receive CloverPreloadContext, not CloverContext.",
        "definePreloadPlugin((ctx: CloverContext) => {});",
        "// @ts-expect-error The preload cleanup takes no preload context.",
        "definePreloadPlugin({onLoad: () => {}, onUnload: (ctx: PreloadCloverApi) => ctx});",
        "const voiceSeg = seg.voice(\"demo.silk\", 3); void voiceSeg;",
        "// @ts-expect-error Framework UI channels are not SDK exports.",
        "import type {Channel} from \"@clovernt/sdk\";",
        "// @ts-expect-error Framework IPC DTOs are not SDK exports.",
        "import type {PluginItem} from \"@clovernt/sdk\";",
    ].join("\n"));
    writeFileSync(join(consumer, "tsconfig.json"), JSON.stringify({
        compilerOptions: {
            target: "ES2024",
            module: "ESNext",
            moduleResolution: "Bundler",
            strict: true,
            noEmit: true,
            types: ["node"],
            skipLibCheck: true,
        },
        files: ["consumer.ts"],
    }));
    const tsc = join(dirname(require.resolve("typescript/package.json")), "bin", "tsc");
    execFileSync(process.execPath, [tsc, "-p", consumer], { stdio: "inherit" });
});
