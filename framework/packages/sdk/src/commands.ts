import type {
    CommandCompletion,
    CommandErrorReplyConfig,
    CommandExecutionResult,
    CommandFlagSchema,
    CommandOriginInput,
    CommandOutputEntry,
    CommandOverloadMeta,
    CommandParamSchema,
    ForwardNode,
    MessageRecord,
    MessageSegment,
    CommandConfig as NativeCommandConfig,
    CommandMeta as NativeCommandMeta,
    CommandOutput as NativeCommandOutput,
    NativeCommands,
    Peer,
    QuotedMessage,
    SendMessageResult,
} from "./clovernt.gen";
import type { Sendable } from "./msg";
import type { Cleanup } from "./shared/hooks";

export type {
    CommandCompletion,
    CommandErrorReplyConfig,
    CommandFlagSchema,
    CommandOriginInput,
    CommandOutputEntry,
    CommandOverloadMeta,
    CommandParamSchema,
    NativeCommands,
};

export type CommandChatMode = "auto" | "off" | "selfOnly" | "all";

export type EffectiveCommandChatMode = "off" | "selfOnly" | "all";

export interface CommandConfig extends Omit<NativeCommandConfig, "chatMode"> {
    chatMode: CommandChatMode;
}

export type CommandScopeName =
    | "none"
    | "group"
    | "private"
    | "temp"
    | "self"
    | "console"
    | "programmatic"
    | "remoteDebug"
    | "chat"
    | "chatWithSelf"
    | "system"
    | "all";

export type CommandRoleName =
    | "any"
    | "groupAdmin"
    | "groupOwner"
    | "botAdmin"
    | "self"
    | "system";

export type CommandOriginKind =
    | "group"
    | "private"
    | "temp"
    | "self"
    | "console"
    | "programmatic"
    | "remoteDebug";

export type CommandPrefixMode = "default" | "custom" | "none";

export type CommandStatus =
    | "ok"
    | "notMatched"
    | "unknownCommand"
    | "parseError"
    | "permissionDenied"
    | "scopeMismatch"
    | "conflict"
    | "guardRejected"
    | "handlerError"
    | "cancelled";

export type CommandOutputLevel = "info" | "success" | "warn" | "error";

export interface CommandUserTarget {
    readonly uin: number;
    readonly uid: string;
    readonly name: string;
    readonly display: string;
    readonly fromMention: boolean;
    readonly fromQuote: boolean;
}

export interface CommandImageArg {
    readonly file: string;
    readonly url: string;
    readonly path: string;
    readonly md5: string;
    readonly fileUuid: string;
    readonly width: number;
    readonly height: number;
    readonly size: number;
    readonly subType: number;
    readonly summary: string;
    readonly fromQuote: boolean;
    readonly segment?: MessageSegment;
}

export interface CommandDuration {
    readonly ms: number;
    readonly seconds: number;
    readonly text: string;
}

export interface CommandOrigin {
    readonly kind: CommandOriginKind;
    readonly senderUin: number;
    readonly senderUid: string;
    readonly senderName: string;
    readonly senderCard: string;
    readonly senderRole: string;
    readonly groupId: number;
    readonly groupName: string;
    readonly chatType: number;
    readonly peerUid: string;
    readonly peerUin: number;
    readonly selfUin: number;
    readonly selfUid: string;
    readonly msgId: string;
    readonly msgSeq: number;
    readonly timestamp: number;
    readonly rawLine: string;
    readonly prefix: string;
    readonly commandName: string;
    readonly sourcePlugin: string;
    readonly triggeredByMention: boolean;
    readonly hasQuote: boolean;
    readonly isChat: boolean;
    readonly isGroup: boolean;
    readonly isPrivate: boolean;
    readonly isSelf: boolean;
    readonly isSystem: boolean;
    readonly peer: Peer;
    readonly rawSegments: MessageSegment[];
    readonly quote?: QuotedMessage;
    readonly quotedSegments: MessageSegment[];
}

export interface CommandOutput extends Omit<NativeCommandOutput, "send"> {
    send: (content: Sendable, level?: CommandOutputLevel) => void;
}

export interface CommandMeta extends Omit<NativeCommandMeta, "subcommands"> {
    readonly subcommands: CommandMeta[];
}

export interface CommandContext<TFlags extends Record<string, unknown> = Record<string, unknown>> {
    readonly origin: CommandOrigin;
    readonly output: CommandOutput;
    readonly commandName: string;
    readonly qualifiedName: string;
    readonly pluginName: string;
    readonly subcommandPath: string;
    readonly flags: Readonly<TFlags>;
    readonly hasFlag: (name: string) => boolean;
    readonly reply: (content: Sendable, quote?: boolean) => Promise<SendMessageResult>;
    readonly replyForward: (
        nodes: readonly ForwardNode[],
        prompt?: string,
        summary?: string,
        source?: string,
    ) => Promise<SendMessageResult>;
    readonly react: (emojiId: string | number, preferQuote?: boolean, set?: boolean) => Promise<void>;
    readonly fetchQuotedMessage: () => Promise<MessageRecord | undefined>;
}

export interface CommandMiddlewareContext {
    readonly context: CommandContext;
    readonly command: CommandMeta;
    readonly cancel: (reason?: string) => void;
}

export type CommandMiddleware = (
    mw: CommandMiddlewareContext,
    next: () => Promise<void>,
) => void | Promise<void>;

export type CommandPermissionResolver = (
    origin: CommandOrigin,
    command: CommandMeta,
    permissionNode: string,
) => boolean;

export type CommandGuard = (origin: CommandOrigin) => boolean | string | void;

export type CommandResult = CommandExecutionResult;

export type Prettify<T> = {
    [K in keyof T]: T[K];
} & {};

export type CustomArgParser<TOut> = (raw: string, ctx: CommandContext) => TOut | Promise<TOut>;

interface ArgConfig<TValue> {
    kind: string;
    typeName?: string;
    description?: string;
    optional?: boolean;
    hasDefault?: boolean;
    defaultDisplay?: string;
    defaultFactory?: () => TValue;
    fallbackQuote?: boolean;
    minValue?: number;
    maxValue?: number;
    minLength?: number;
    maxLength?: number;
    pattern?: string;
    enumValues?: string[];
    softEnumName?: string;
    customParse?: CustomArgParser<TValue>;
}

const ARG_CONFIG_SYM: unique symbol = Symbol.for("clovernt.command.argConfig");
const FACADE_SYM: unique symbol = Symbol.for("clovernt.command.facade");

export interface ArgDef<TValue, TOptional extends boolean = false> {
    readonly [ARG_CONFIG_SYM]: ArgConfig<TValue>;
    readonly _valueType?: TValue;
    readonly _optionalType?: TOptional;
    describe: (description: string) => ArgDef<TValue, TOptional>;
    optional: () => ArgDef<TValue, true>;
    default: (value: TValue | (() => TValue), display?: string) => ArgDef<TValue, false>;
}

export interface NumericArgDef<TValue extends number | bigint, TOptional extends boolean = false>
    extends ArgDef<TValue, TOptional> {
    describe: (description: string) => NumericArgDef<TValue, TOptional>;
    optional: () => NumericArgDef<TValue, true>;
    default: (value: TValue | (() => TValue), display?: string) => NumericArgDef<TValue, false>;
    min: (value: number) => NumericArgDef<TValue, TOptional>;
    max: (value: number) => NumericArgDef<TValue, TOptional>;
}

export interface StringArgDef<TOptional extends boolean = false>
    extends ArgDef<string, TOptional> {
    describe: (description: string) => StringArgDef<TOptional>;
    optional: () => StringArgDef<true>;
    default: (value: string | (() => string), display?: string) => StringArgDef<false>;
    minLength: (length: number) => StringArgDef<TOptional>;
    maxLength: (length: number) => StringArgDef<TOptional>;
    pattern: (regex: RegExp | string) => StringArgDef<TOptional>;
}

export interface QuoteFallbackArgDef<TValue, TOptional extends boolean = false>
    extends ArgDef<TValue, TOptional> {
    describe: (description: string) => QuoteFallbackArgDef<TValue, TOptional>;
    optional: () => QuoteFallbackArgDef<TValue, true>;
    default: (value: TValue | (() => TValue), display?: string) => QuoteFallbackArgDef<TValue, false>;
    fallbackQuote: (enabled?: boolean) => QuoteFallbackArgDef<TValue, TOptional>;
}

export interface DurationArgDef<TOptional extends boolean = false>
    extends Omit<ArgDef<CommandDuration, TOptional>, "describe" | "optional" | "default"> {
    describe: (description: string) => DurationArgDef<TOptional>;
    optional: () => DurationArgDef<true>;
    default: (
        value: CommandDuration | string | number | (() => CommandDuration),
        display?: string,
    ) => DurationArgDef<false>;
    minMs: (ms: number) => DurationArgDef<TOptional>;
    maxMs: (ms: number) => DurationArgDef<TOptional>;
}

export type ArgSchemaMap = Record<string, ArgDef<any, boolean>>;

export type InferArgsMap<TSchema extends ArgSchemaMap> = Prettify<
    {
        [K in keyof TSchema as TSchema[K] extends ArgDef<any, true> ? never : K]:
        TSchema[K] extends ArgDef<infer V, any> ? V : never;
    } & {
        [K in keyof TSchema as TSchema[K] extends ArgDef<any, true> ? K : never]?:
        TSchema[K] extends ArgDef<infer V, any> ? V : never;
    }
>;

export interface BoolFlagOptions {
    short?: string;
    description?: string;
}

export interface ValueFlagOptions<TValue> {
    short?: string;
    description?: string;
    type: ArgDef<TValue, any>;
}

export interface OverloadBuilder<
    TArgs extends Record<string, unknown> = Record<string, never>,
    TFlags extends Record<string, unknown> = Record<string, unknown>,
> {
    describe: (description: string) => OverloadBuilder<TArgs, TFlags>;
    flag: {
        <TName extends string>(
            name: TName,
            options?: BoolFlagOptions,
        ): OverloadBuilder<TArgs, Prettify<TFlags & Record<TName, boolean>>>;
        <TName extends string, TValue>(
            name: TName,
            options: ValueFlagOptions<TValue>,
        ): OverloadBuilder<TArgs, Prettify<TFlags & Partial<Record<TName, TValue>>>>;
    };
    execute: (
        handler: (cmd: CommandContext<TFlags>, args: TArgs) => void | Promise<void>,
    ) => CommandBuilder;
}

export interface CommandBuilder {
    readonly id: number;
    readonly qualifiedName: string;
    alias: (...names: string[]) => CommandBuilder;
    description: (text: string) => CommandBuilder;
    scopes: (...scopes: CommandScopeName[]) => CommandBuilder;
    role: (role: CommandRoleName) => CommandBuilder;
    permission: (node: string) => CommandBuilder;
    prefixMode: (mode: CommandPrefixMode) => CommandBuilder;
    prefixes: (...prefixes: string[]) => CommandBuilder;
    noPrefix: () => CommandBuilder;
    priority: (value: number) => CommandBuilder;
    hidden: (value?: boolean) => CommandBuilder;
    requireMention: (value?: boolean) => CommandBuilder;
    replyOnError: (value?: boolean) => CommandBuilder;
    silentOnError: () => CommandBuilder;
    guard: (fn: CommandGuard) => CommandBuilder;
    meta: () => CommandMeta | undefined;
    subcommand: (name: string, description?: string) => CommandBuilder;
    overload: {
        (description?: string): OverloadBuilder<Record<string, never>, Record<string, never>>;
        <TSchema extends ArgSchemaMap>(
            schema: TSchema,
            description?: string,
        ): OverloadBuilder<InferArgsMap<TSchema>, Record<string, never>>;
    };
    execute: (handler: (cmd: CommandContext<Record<string, never>>) => void | Promise<void>) => CommandBuilder;
    unregister: () => boolean;
}

export interface SoftEnumHandle {
    readonly name: string;
    set: (values: readonly string[]) => SoftEnumHandle;
    add: (...values: string[]) => SoftEnumHandle;
    remove: (...values: string[]) => SoftEnumHandle;
    values: () => string[];
}

export interface CloverCommands {
    readonly arg: typeof arg;
    command: (name: string, description?: string) => CommandBuilder;
    unregister: (nameOrQualified: string) => boolean;
    softEnum: (name: string, initialValues?: readonly string[]) => SoftEnumHandle;
    listSoftEnums: () => Record<string, string[]>;
    use: (middleware: CommandMiddleware, priority?: number) => Cleanup;
    setPermissionResolver: (resolver: CommandPermissionResolver, priority?: number) => Cleanup;
    execute: (line: string, origin?: CommandOriginInput) => Promise<CommandExecutionResult>;
    executeSegments: (segments: MessageSegment[], origin?: CommandOriginInput) => Promise<CommandExecutionResult>;
    complete: (line: string, cursor?: number, origin?: CommandOriginInput) => CommandCompletion[];
    list: (filterOrigin?: CommandOriginInput) => CommandMeta[];
    find: (nameOrQualified: string, filterOrigin?: CommandOriginInput) => CommandMeta | undefined;
    config: () => CommandConfig;
    setConfig: (config: CommandConfig, persist?: boolean) => void;
    reloadConfig: () => CommandConfig;
    effectiveChatMode: () => EffectiveCommandChatMode;
    isChatEnabled: () => boolean;
}

const DURATION_UNITS_MS: Record<string, number> = {
    ms: 1,
    msec: 1,
    毫秒: 1,
    s: 1000,
    sec: 1000,
    secs: 1000,
    second: 1000,
    seconds: 1000,
    秒: 1000,
    秒钟: 1000,
    m: 60_000,
    min: 60_000,
    mins: 60_000,
    minute: 60_000,
    minutes: 60_000,
    分: 60_000,
    分钟: 60_000,
    h: 3_600_000,
    hr: 3_600_000,
    hrs: 3_600_000,
    hour: 3_600_000,
    hours: 3_600_000,
    时: 3_600_000,
    小时: 3_600_000,
    d: 86_400_000,
    day: 86_400_000,
    days: 86_400_000,
    天: 86_400_000,
    日: 86_400_000,
    w: 604_800_000,
    wk: 604_800_000,
    week: 604_800_000,
    weeks: 604_800_000,
    周: 604_800_000,
    星期: 604_800_000,
};

export function formatDurationMs(ms: number): string {
    let rem = Math.trunc(ms);
    if (rem === 0) {
        return "0s";
    }
    let out = "";
    if (rem < 0) {
        out = "-";
        rem = -rem;
    }
    const days = Math.floor(rem / 86_400_000);
    if (days > 0) {
        out += `${days}d`;
        rem %= 86_400_000;
    }
    const hours = Math.floor(rem / 3_600_000);
    if (hours > 0) {
        out += `${hours}h`;
        rem %= 3_600_000;
    }
    const mins = Math.floor(rem / 60_000);
    if (mins > 0) {
        out += `${mins}m`;
        rem %= 60_000;
    }
    const secs = Math.floor(rem / 1000);
    if (secs > 0) {
        out += `${secs}s`;
        rem %= 1000;
    }
    if (rem > 0) {
        out += `${rem}ms`;
    }
    return out;
}

export function parseDurationDefault(input: CommandDuration | string | number): CommandDuration {
    if (typeof input === "object" && input !== null) {
        return input;
    }
    if (typeof input === "number") {
        const ms = Math.max(0, Math.trunc(input));
        return {
            ms,
            seconds: Math.floor(ms / 1000),
            text: formatDurationMs(ms),
        };
    }
    const trimmed = input.trim();
    if (/^\d+$/.test(trimmed)) {
        const secs = Number(trimmed);
        const ms = secs * 1000;
        return {
            ms,
            seconds: secs,
            text: formatDurationMs(ms),
        };
    }
    let totalMs = 0;
    let matchedAny = false;
    const partRe = /(\d+)\s*([^\d\s]+)/g;
    let lastIndex = 0;
    let match = partRe.exec(trimmed);
    while (match !== null) {
        if (trimmed.slice(lastIndex, match.index).trim().length > 0) {
            throw new Error(`Invalid duration default '${input}'`);
        }
        const amount = Number(match[1]);
        const unit = match[2].toLowerCase();
        const mult = DURATION_UNITS_MS[unit] ?? DURATION_UNITS_MS[match[2]];
        if (mult === undefined) {
            throw new Error(`Unknown duration unit '${match[2]}' in '${input}'`);
        }
        totalMs += amount * mult;
        matchedAny = true;
        lastIndex = partRe.lastIndex;
        match = partRe.exec(trimmed);
    }
    if (!matchedAny || trimmed.slice(lastIndex).trim().length > 0) {
        throw new Error(`Invalid duration default '${input}'`);
    }
    return {
        ms: totalMs,
        seconds: Math.floor(totalMs / 1000),
        text: formatDurationMs(totalMs),
    };
}

function formatDurationDefaultLabel(value: CommandDuration | string | number | (() => CommandDuration)): string {
    if (typeof value === "string") {
        return value;
    }
    if (typeof value === "number") {
        return formatDurationMs(value);
    }
    if (typeof value === "function") {
        return "default";
    }
    return value.text;
}

function makeBaseArg<TValue, TOptional extends boolean>(config: ArgConfig<TValue>): ArgDef<TValue, TOptional> {
    const def: ArgDef<TValue, TOptional> = {
        [ARG_CONFIG_SYM]: config,
        describe(description: string) {
            return makeBaseArg<TValue, TOptional>({ ...config, description });
        },
        optional() {
            return makeBaseArg<TValue, true>({ ...config, optional: true });
        },
        default(value, display) {
            const factory = typeof value === "function"
                ? value as () => TValue
                : () => value;
            const fallbackLabel = typeof value === "function"
                ? "default"
                : String(value);
            return makeBaseArg<TValue, false>({
                ...config,
                optional: true,
                hasDefault: true,
                defaultDisplay: display ?? fallbackLabel,
                defaultFactory: factory,
            });
        },
    };
    return def;
}

function makeNumericArg<TValue extends number | bigint, TOptional extends boolean>(
    config: ArgConfig<TValue>,
): NumericArgDef<TValue, TOptional> {
    return {
        [ARG_CONFIG_SYM]: config,
        describe(description) {
            return makeNumericArg<TValue, TOptional>({ ...config, description });
        },
        optional() {
            return makeNumericArg<TValue, true>({ ...config, optional: true });
        },
        default(value, display) {
            const factory = typeof value === "function"
                ? value
                : () => value;
            const fallbackLabel = typeof value === "function"
                ? "default"
                : String(value);
            return makeNumericArg<TValue, false>({
                ...config,
                optional: true,
                hasDefault: true,
                defaultDisplay: display ?? fallbackLabel,
                defaultFactory: factory,
            });
        },
        min(value) {
            return makeNumericArg<TValue, TOptional>({ ...config, minValue: value });
        },
        max(value) {
            return makeNumericArg<TValue, TOptional>({ ...config, maxValue: value });
        },
    };
}

function makeStringArg<TOptional extends boolean>(
    config: ArgConfig<string>,
): StringArgDef<TOptional> {
    return {
        [ARG_CONFIG_SYM]: config,
        describe(description) {
            return makeStringArg<TOptional>({ ...config, description });
        },
        optional() {
            return makeStringArg<true>({ ...config, optional: true });
        },
        default(value, display) {
            const factory = typeof value === "function"
                ? value
                : () => value;
            const fallbackLabel = typeof value === "function"
                ? "default"
                : value;
            return makeStringArg<false>({
                ...config,
                optional: true,
                hasDefault: true,
                defaultDisplay: display ?? fallbackLabel,
                defaultFactory: factory,
            });
        },
        minLength(length) {
            return makeStringArg<TOptional>({ ...config, minLength: length });
        },
        maxLength(length) {
            return makeStringArg<TOptional>({ ...config, maxLength: length });
        },
        pattern(regex) {
            return makeStringArg<TOptional>({
                ...config,
                pattern: typeof regex === "string"
                    ? regex
                    : regex.source,
            });
        },
    };
}

function makeQuoteFallbackArg<TValue, TOptional extends boolean>(
    config: ArgConfig<TValue>,
): QuoteFallbackArgDef<TValue, TOptional> {
    return {
        [ARG_CONFIG_SYM]: config,
        describe(description) {
            return makeQuoteFallbackArg<TValue, TOptional>({ ...config, description });
        },
        optional() {
            return makeQuoteFallbackArg<TValue, true>({ ...config, optional: true });
        },
        default(value, display = "default") {
            const factory = typeof value === "function"
                ? value as () => TValue
                : () => value;
            return makeQuoteFallbackArg<TValue, false>({
                ...config,
                optional: true,
                hasDefault: true,
                defaultDisplay: display,
                defaultFactory: factory,
            });
        },
        fallbackQuote(enabled = true) {
            return makeQuoteFallbackArg<TValue, TOptional>({ ...config, fallbackQuote: enabled });
        },
    };
}

function makeDurationArg<TOptional extends boolean>(
    config: ArgConfig<CommandDuration>,
): DurationArgDef<TOptional> {
    return {
        [ARG_CONFIG_SYM]: config,
        describe(description) {
            return makeDurationArg<TOptional>({ ...config, description });
        },
        optional() {
            return makeDurationArg<true>({ ...config, optional: true });
        },
        default(value, display) {
            const factory = typeof value === "function"
                ? value
                : () => parseDurationDefault(value);
            return makeDurationArg<false>({
                ...config,
                optional: true,
                hasDefault: true,
                defaultDisplay: display ?? formatDurationDefaultLabel(value),
                defaultFactory: factory,
            });
        },
        minMs(ms) {
            return makeDurationArg<TOptional>({ ...config, minValue: ms });
        },
        maxMs(ms) {
            return makeDurationArg<TOptional>({ ...config, maxValue: ms });
        },
    };
}

export const arg = {
    int(description?: string): NumericArgDef<number, false> {
        return makeNumericArg<number, false>({ kind: "int", typeName: "int", description });
    },
    int64(description?: string): NumericArgDef<number | bigint, false> {
        return makeNumericArg<number | bigint, false>({ kind: "int64", typeName: "int64", description });
    },
    number(description?: string): NumericArgDef<number, false> {
        return makeNumericArg<number, false>({ kind: "number", typeName: "number", description });
    },
    bool(description?: string): ArgDef<boolean, false> {
        return makeBaseArg<boolean, false>({ kind: "bool", typeName: "bool", description });
    },
    string(description?: string): StringArgDef<false> {
        return makeStringArg<false>({ kind: "string", typeName: "string", description });
    },
    rest(description?: string): StringArgDef<false> {
        return makeStringArg<false>({ kind: "rest", typeName: "rest", description });
    },
    segments(description?: string): ArgDef<MessageSegment[], false> {
        return makeBaseArg<MessageSegment[], false>({ kind: "segments", typeName: "segments", description });
    },
    enum<const TValues extends readonly string[]>(
        values: TValues,
        description?: string,
    ): ArgDef<TValues[number], false> {
        return makeBaseArg<TValues[number], false>({
            kind: "enum",
            typeName: values.join("|"),
            description,
            enumValues: [...values],
        });
    },
    softEnum(enumName: string, description?: string): ArgDef<string, false> {
        return makeBaseArg<string, false>({
            kind: "softEnum",
            typeName: enumName,
            description,
            softEnumName: enumName,
        });
    },
    user(description?: string): QuoteFallbackArgDef<CommandUserTarget, false> {
        return makeQuoteFallbackArg<CommandUserTarget, false>({ kind: "user", typeName: "user", description });
    },
    image(description?: string): QuoteFallbackArgDef<CommandImageArg, false> {
        return makeQuoteFallbackArg<CommandImageArg, false>({ kind: "image", typeName: "image", description });
    },
    duration(description?: string): DurationArgDef<false> {
        return makeDurationArg<false>({ kind: "duration", typeName: "duration", description });
    },
    custom<TOut>(
        parse: CustomArgParser<TOut>,
        typeNameOrDescription?: string,
        description?: string,
    ): ArgDef<TOut, false> {
        const hasTypeName = description !== undefined;
        return makeBaseArg<TOut, false>({
            kind: "custom",
            typeName: hasTypeName
                ? typeNameOrDescription
                : "custom",
            description: hasTypeName
                ? description
                : typeNameOrDescription,
            customParse: parse,
        });
    },
};

function toParamSchema(name: string, cfg: ArgConfig<unknown>): CommandParamSchema {
    return {
        name,
        description: cfg.description,
        kind: cfg.kind,
        typeName: cfg.typeName,
        optional: cfg.optional,
        hasDefault: cfg.hasDefault,
        defaultDisplay: cfg.defaultDisplay,
        fallbackQuote: cfg.fallbackQuote,
        minValue: cfg.minValue,
        maxValue: cfg.maxValue,
        minLength: cfg.minLength,
        maxLength: cfg.maxLength,
        pattern: cfg.pattern,
        enumValues: cfg.enumValues,
        softEnumName: cfg.softEnumName,
    };
}

function decorateCommandContext<TFlags extends Record<string, unknown>>(
    rawCtx: Record<string, unknown>,
    flags: TFlags,
): CommandContext<TFlags> {
    const base = rawCtx as unknown as CommandContext<TFlags>;
    return {
        origin: base.origin,
        output: base.output,
        commandName: base.commandName,
        qualifiedName: base.qualifiedName,
        pluginName: base.pluginName,
        subcommandPath: base.subcommandPath,
        flags,
        hasFlag(name: string): boolean {
            const val = flags[name];
            if (typeof val === "boolean") {
                return val;
            }
            return val !== undefined && val !== null;
        },
        reply: base.reply,
        replyForward: base.replyForward,
        react: base.react,
        fetchQuotedMessage: base.fetchQuotedMessage,
    };
}

interface InternalFlagSpec {
    schema: CommandFlagSchema;
    isBool: boolean;
    customParse?: CustomArgParser<unknown>;
}

function createOverloadBuilder<
    TArgs extends Record<string, unknown>,
    TFlags extends Record<string, unknown>,
>(
    native: NativeCommands,
    parentBuilder: CommandBuilder,
    nodeId: number,
    schemaEntries: Array<[string, ArgConfig<unknown>]>,
    initialDescription?: string,
): OverloadBuilder<TArgs, TFlags> {
    let overloadDesc = initialDescription;
    const flagSpecs: InternalFlagSpec[] = [];

    const builder: OverloadBuilder<TArgs, TFlags> = {
        describe(description: string) {
            overloadDesc = description;
            return builder;
        },
        flag(name: string, options?: BoolFlagOptions | ValueFlagOptions<unknown>): any {
            if (options && "type" in options && options.type) {
                const cfg = options.type[ARG_CONFIG_SYM];
                flagSpecs.push({
                    schema: {
                        name,
                        shortName: options.short,
                        description: options.description ?? cfg.description,
                        kind: cfg.kind,
                        typeName: cfg.typeName,
                        enumValues: cfg.enumValues,
                        softEnumName: cfg.softEnumName,
                    },
                    isBool: cfg.kind === "bool",
                    customParse: cfg.customParse,
                });
            }
            else {
                const boolOpts = options;
                flagSpecs.push({
                    schema: {
                        name,
                        shortName: boolOpts?.short,
                        description: boolOpts?.description,
                        kind: "bool",
                        typeName: "bool",
                    },
                    isBool: true,
                });
            }
            return builder;
        },
        execute(handler) {
            const params = schemaEntries.map(([paramName, cfg]) => toParamSchema(paramName, cfg));
            const flags = flagSpecs.map(f => f.schema);

            native.addOverload(nodeId, {
                params,
                flags: flags.length > 0
                    ? flags
                    : undefined,
                description: overloadDesc,
                execute: async (
                    rawCtx: Record<string, unknown>,
                    rawArgs: unknown[],
                    rawFlags: Record<string, unknown>,
                ) => {
                    const resolvedFlags: Record<string, unknown> = { ...rawFlags };
                    for (const spec of flagSpecs) {
                        if (spec.isBool && resolvedFlags[spec.schema.name] === undefined) {
                            resolvedFlags[spec.schema.name] = false;
                        }
                    }

                    const ctx = decorateCommandContext<TFlags>(rawCtx, resolvedFlags as TFlags);

                    for (const spec of flagSpecs) {
                        const rawVal = resolvedFlags[spec.schema.name];
                        if (spec.customParse && typeof rawVal === "string") {
                            resolvedFlags[spec.schema.name] = await spec.customParse(rawVal, ctx);
                        }
                    }

                    const parsedArgs: Record<string, unknown> = {};
                    for (const [index, [paramName, cfg]] of schemaEntries.entries()) {
                        const rawVal = rawArgs[index];
                        if (rawVal === undefined || rawVal === null) {
                            if (cfg.hasDefault && cfg.defaultFactory) {
                                parsedArgs[paramName] = cfg.defaultFactory();
                            }
                            else {
                                parsedArgs[paramName] = undefined;
                            }
                        }
                        else if (cfg.customParse && typeof rawVal === "string") {
                            parsedArgs[paramName] = await cfg.customParse(rawVal, ctx);
                        }
                        else {
                            parsedArgs[paramName] = rawVal;
                        }
                    }

                    await handler(ctx, parsedArgs as TArgs);
                },
            });
            return parentBuilder;
        },
    };

    return builder;
}

function createCommandBuilder(native: NativeCommands, nodeId: number): CommandBuilder {
    const builder: CommandBuilder = {
        get id(): number {
            return nodeId;
        },
        get qualifiedName(): string {
            return native.getQualifiedName(nodeId);
        },
        alias(...names: string[]) {
            for (const item of names) {
                native.addAlias(nodeId, item);
            }
            return builder;
        },
        description(text: string) {
            native.setDescription(nodeId, text);
            return builder;
        },
        scopes(...scopes: CommandScopeName[]) {
            native.setScopes(nodeId, scopes);
            return builder;
        },
        role(role: CommandRoleName) {
            native.setRole(nodeId, role);
            return builder;
        },
        permission(node: string) {
            native.setPermission(nodeId, node);
            return builder;
        },
        prefixMode(mode: CommandPrefixMode) {
            native.setPrefixMode(nodeId, mode);
            return builder;
        },
        prefixes(...prefixes: string[]) {
            native.setCustomPrefixes(nodeId, prefixes);
            return builder;
        },
        noPrefix() {
            native.setPrefixMode(nodeId, "none");
            return builder;
        },
        priority(value: number) {
            native.setPriority(nodeId, value);
            return builder;
        },
        hidden(value = true) {
            native.setHidden(nodeId, value);
            return builder;
        },
        requireMention(value = true) {
            native.setRequireMention(nodeId, value);
            return builder;
        },
        replyOnError(value?: boolean) {
            native.setReplyOnError(nodeId, value);
            return builder;
        },
        silentOnError() {
            native.setReplyOnError(nodeId, false);
            return builder;
        },
        guard(fn: CommandGuard) {
            native.setGuard(nodeId, fn);
            return builder;
        },
        meta() {
            return native.getMeta(nodeId);
        },
        subcommand(name: string, description?: string) {
            const subId = native.createSubcommand(nodeId, name, description);
            return createCommandBuilder(native, subId);
        },
        overload(schemaOrDesc?: ArgSchemaMap | string, maybeDesc?: string): any {
            if (schemaOrDesc === undefined || typeof schemaOrDesc === "string") {
                return createOverloadBuilder<Record<string, never>, Record<string, never>>(
                    native,
                    builder,
                    nodeId,
                    [],
                    schemaOrDesc,
                );
            }
            const entries: Array<[string, ArgConfig<unknown>]> = [];
            for (const [key, def] of Object.entries(schemaOrDesc)) {
                entries.push([key, def[ARG_CONFIG_SYM]]);
            }
            return createOverloadBuilder(native, builder, nodeId, entries, maybeDesc);
        },
        execute(handler) {
            return builder.overload().execute(ctx => handler(ctx));
        },
        unregister() {
            return native.unregisterCommandById(nodeId);
        },
    };
    return builder;
}

export function createCommandsFacade(native: NativeCommands | CloverCommands): CloverCommands {
    if (native !== null && typeof native === "object" && FACADE_SYM in native) {
        return native as CloverCommands;
    }
    const raw = native as NativeCommands;

    const facade: CloverCommands & { readonly [FACADE_SYM]: true } = {
        [FACADE_SYM]: true,
        arg,
        command(name: string, description?: string): CommandBuilder {
            const id = raw.registerCommand(name, description);
            return createCommandBuilder(raw, id);
        },
        unregister(nameOrQualified: string): boolean {
            return raw.unregisterCommand(nameOrQualified);
        },
        softEnum(name: string, initialValues?: readonly string[]): SoftEnumHandle {
            raw.registerSoftEnum(name, initialValues
                ? [...initialValues]
                : undefined);
            const handle: SoftEnumHandle = {
                name,
                set(values) {
                    raw.setSoftEnum(name, [...values]);
                    return handle;
                },
                add(...values) {
                    raw.addSoftEnum(name, values);
                    return handle;
                },
                remove(...values) {
                    raw.removeSoftEnum(name, values);
                    return handle;
                },
                values() {
                    return raw.getSoftEnum(name);
                },
            };
            return handle;
        },
        listSoftEnums(): Record<string, string[]> {
            const enums: unknown = raw.listSoftEnums();
            return enums as Record<string, string[]>;
        },
        use(middleware: CommandMiddleware, priority?: number): Cleanup {
            const id = raw.use(
                (rawMw: Record<string, unknown>, next: () => Promise<void>) => {
                    const rawCtx = rawMw.context as Record<string, unknown>;
                    const rawFlags = (rawCtx.flags ?? {}) as Record<string, unknown>;
                    const wrappedMw: CommandMiddlewareContext = {
                        context: decorateCommandContext(rawCtx, rawFlags),
                        command: rawMw.command as CommandMeta,
                        cancel: rawMw.cancel as (reason?: string) => void,
                    };
                    return middleware(wrappedMw, next);
                },
                priority,
            );
            return () => {
                raw.removeMiddleware(id);
            };
        },
        setPermissionResolver(resolver: CommandPermissionResolver, priority?: number): Cleanup {
            const id = raw.setPermissionResolver(resolver, priority);
            return () => {
                raw.removePermissionResolver(id);
            };
        },
        execute(line: string, origin?: CommandOriginInput): Promise<CommandExecutionResult> {
            return raw.execute(line, origin);
        },
        executeSegments(segments: MessageSegment[], origin?: CommandOriginInput): Promise<CommandExecutionResult> {
            return raw.executeSegments(segments, origin);
        },
        complete(line: string, cursor?: number, origin?: CommandOriginInput): CommandCompletion[] {
            return raw.complete(line, cursor, origin);
        },
        list(filterOrigin?: CommandOriginInput): CommandMeta[] {
            return raw.list(filterOrigin);
        },
        find(nameOrQualified: string, filterOrigin?: CommandOriginInput): CommandMeta | undefined {
            return raw.find(nameOrQualified, filterOrigin);
        },
        config(): CommandConfig {
            return raw.config() as CommandConfig;
        },
        setConfig(config: CommandConfig, persist = true): void {
            raw.setConfig(config, persist);
        },
        reloadConfig(): CommandConfig {
            return raw.reloadConfig() as CommandConfig;
        },
        effectiveChatMode(): EffectiveCommandChatMode {
            return raw.effectiveChatMode() as EffectiveCommandChatMode;
        },
        isChatEnabled(): boolean {
            return raw.isChatEnabled();
        },
    };

    return facade;
}
