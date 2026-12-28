import type {
    JsHookFunctionInfo,
    JsHookHandle,
    JsHookInspectReport,
    JsHookOptions,
    JsHookStatus,
} from "./clovernt.gen";

export type JsHookIrKind =
    | "Any"
    | "LoadConstString"
    | "LoadConstNumber"
    | "LoadLiteral"
    | "GetProp"
    | "SetProp"
    | "GetKeyed"
    | "SetKeyed"
    | "GetGlobal"
    | "SetGlobal"
    | "GetContext"
    | "SetContext"
    | "CreateClosure"
    | "CreateObject"
    | "CreateArray"
    | "CreateRegExp"
    | "CallMethod"
    | "CallDirect"
    | "CallSpread"
    | "Construct"
    | "Branch"
    | "BranchIfTrue"
    | "BranchIfFalse"
    | "BranchIfNull"
    | "BranchIfUndefined"
    | "JumpLoop"
    | "Switch"
    | "TestEq"
    | "TestStrictEq"
    | "TestCompare"
    | "BinOp"
    | "UnaryOp"
    | "Return"
    | "Throw"
    | "AsyncOp"
    | "GeneratorOp";

export interface JsHookIrPatternStep {
    kind?: JsHookIrKind;
    str?: string;
    num?: number;
    arity?: number;
    wildcard?: boolean;
    minSkip?: number;
    maxSkip?: number;
}

export type JsHookMatchPolicy = "unique" | "first" | "all";

export interface JsHookTargetQuery {
    label?: string;
    script?: string;
    arity?: number;
    minArity?: number;
    maxArity?: number;
    isAsync?: boolean;
    isGenerator?: boolean;
    isArrow?: boolean;
    isStrict?: boolean;
    hasStrings?: readonly string[];
    readsProps?: readonly string[];
    writesProps?: readonly string[];
    callsMethods?: readonly string[];
    hasNumbers?: readonly number[];
    hasObjectShapes?: ReadonlyArray<readonly string[]>;
    irPattern?: readonly JsHookIrPatternStep[];
    enclosing?: JsHookTargetQuery;
    hasChildren?: readonly JsHookTargetQuery[];
    policy?: JsHookMatchPolicy;
}

export type JsHookPatchOp =
    | { kind: "replaceString"; from: string; to: string; opIndex?: number; pattern?: readonly JsHookIrPatternStep[]; occurrence?: number }
    | { kind: "replaceNumber"; from: number; to: number; opIndex?: number; pattern?: readonly JsHookIrPatternStep[]; occurrence?: number }
    | { kind: "forceBranch"; take: boolean; opIndex?: number; pattern?: readonly JsHookIrPatternStep[]; occurrence?: number }
    | { kind: "invertBranch"; opIndex?: number; pattern?: readonly JsHookIrPatternStep[]; occurrence?: number }
    | { kind: "flipBoolean"; opIndex?: number; pattern?: readonly JsHookIrPatternStep[]; occurrence?: number }
    | { kind: "nopRange"; pattern: readonly JsHookIrPatternStep[]; occurrence?: number }
    | {
        kind: "detourCall";
        callee?: string;
        detour: (orig: (...args: any[]) => any, ...args: any[]) => any;
        opIndex?: number;
        pattern?: readonly JsHookIrPatternStep[];
        occurrence?: number;
    }
    | {
        kind: "probe";
        pattern: readonly JsHookIrPatternStep[];
        callback: (accumulator: unknown) => void;
        occurrence?: number;
    };

export type JsHookTarget = ((...args: any[]) => any) | JsHookTargetQuery;

export interface JsHookBatchInlineSpec<F extends (...args: any[]) => any = (...args: any[]) => any> {
    target: JsHookTargetQuery;
    detour: (this: any, orig: F, ...args: Parameters<F>) => ReturnType<F> | unknown;
    options?: JsHookOptions;
}

export interface CloverJsHook {
    status: () => JsHookStatus;
    discoverScripts: () => number;
    inline: <F extends (...args: any[]) => any = (...args: any[]) => any>(
        target: F | JsHookTargetQuery,
        detour: (this: any, orig: F, ...args: Parameters<F>) => ReturnType<F> | unknown,
        options?: JsHookOptions,
    ) => JsHookHandle;
    inlineBatch: (specs: readonly JsHookBatchInlineSpec[]) => JsHookHandle[];
    patch: (
        target: JsHookTarget,
        ops: readonly JsHookPatchOp[] | { ops: readonly JsHookPatchOp[] },
        options?: JsHookOptions,
    ) => JsHookHandle;
    search: (query: JsHookTargetQuery) => JsHookFunctionInfo[];
    inspect: (target: JsHookTarget) => JsHookInspectReport;
    enable: (id: number) => boolean;
    disable: (id: number) => boolean;
    remove: (id: number) => boolean;
    isEnabled: (id: number) => boolean;
}

export const ir = {
    any: (minSkip = 0, maxSkip = 12): JsHookIrPatternStep => ({ wildcard: true, minSkip, maxSkip }),
    loadString: (str?: string): JsHookIrPatternStep => ({ kind: "LoadConstString", str }),
    loadNumber: (num?: number): JsHookIrPatternStep => ({ kind: "LoadConstNumber", num }),
    getProp: (name?: string): JsHookIrPatternStep => ({ kind: "GetProp", str: name }),
    setProp: (name?: string): JsHookIrPatternStep => ({ kind: "SetProp", str: name }),
    getGlobal: (name?: string): JsHookIrPatternStep => ({ kind: "GetGlobal", str: name }),
    callMethod: (name?: string, arity?: number): JsHookIrPatternStep => ({ kind: "CallMethod", str: name, arity }),
    callDirect: (name?: string, arity?: number): JsHookIrPatternStep => ({ kind: "CallDirect", str: name, arity }),
    construct: (name?: string): JsHookIrPatternStep => ({ kind: "Construct", str: name }),
    testEq: (): JsHookIrPatternStep => ({ kind: "TestEq" }),
    testStrictEq: (): JsHookIrPatternStep => ({ kind: "TestStrictEq" }),
    branchIfFalse: (): JsHookIrPatternStep => ({ kind: "BranchIfFalse" }),
    branchIfTrue: (): JsHookIrPatternStep => ({ kind: "BranchIfTrue" }),
    branch: (): JsHookIrPatternStep => ({ kind: "Branch" }),
    createObject: (): JsHookIrPatternStep => ({ kind: "CreateObject" }),
    createClosure: (): JsHookIrPatternStep => ({ kind: "CreateClosure" }),
    ret: (): JsHookIrPatternStep => ({ kind: "Return" }),
} as const;
