import type { CommandChatMode, EffectiveCommandChatMode } from "../../sdk/src/commands";
import type { CloverPageInfo } from "../../sdk/src/shared/hooks";
import type {
    CloverFontSettings,
    CloverPluginDependency,
    CloverPluginEntryKind,
    CloverPluginInfo,
    CloverPluginKind,
    CloverRuntimeInfo,
} from "../../sdk/src/shared/public";
import type { FontSettings, SystemFontFamily } from "./fonts";
import type { GuardSetRequest, GuardSetResult } from "./guard";
import type { RemoteDebugConfigPatch, RemoteDebugState } from "./remote-debug";

export const Channel = {
    GetRuntimeInfo: "clovernt:ui:get-runtime-info",
    GetAboutAssets: "clovernt:ui:get-about-assets",
    GetPlugins: "clovernt:ui:get-plugins",
    PluginAction: "clovernt:ui:plugin-action",
    ReloadWindows: "clovernt:ui:reload-windows",
    OpenTarget: "clovernt:ui:open-target",
    EnsureWindowSize: "clovernt:ui:ensure-window-size",
    GetGuard: "clovernt:ui:get-guard",
    SetGuard: "clovernt:ui:set-guard",
    GetRemoteDebugState: "clovernt:ui:get-remote-debug-state",
    UpdateRemoteDebugConfig: "clovernt:ui:update-remote-debug-config",
    RegenerateRemoteDebugToken: "clovernt:ui:regenerate-remote-debug-token",
    DisconnectRemoteDebugClients: "clovernt:ui:disconnect-remote-debug-clients",
    GetCommandChatMode: "clovernt:ui:get-command-chat-mode",
    SetCommandChatMode: "clovernt:ui:set-command-chat-mode",
    GetFonts: "clovernt:ui:get-fonts",
    SetFonts: "clovernt:ui:set-fonts",
    ListSystemFonts: "clovernt:ui:list-system-fonts",
    ReportPageInfo: "clovernt:page:report-info",
    PluginsChanged: "clovernt:ui:plugins-changed",
    GuardChanged: "clovernt:ui:guard-changed",
    RemoteDebugStateChanged: "clovernt:ui:remote-debug-state-changed",
    CommandChatModeChanged: "clovernt:ui:command-chat-mode-changed",
    FontsChanged: "clovernt:ui:fonts-changed",
    BridgeInvoke: "clovernt:bridge:invoke",
    BridgeInvokeWire: "clovernt:bridge:invoke-wire",
    BridgeSubscribe: "clovernt:bridge:subscribe",
    BridgeUnsubscribe: "clovernt:bridge:unsubscribe",
    BridgeStreamBatch: "clovernt:bridge:stream-batch",
    Log: "clovernt:log",
    PreloadEntries: "clovernt:preload-entries",
    PreloadUnload: "clovernt:preload-unload",
    RendererEntries: "clovernt:renderer-entries",
    RendererPluginUpdate: "clovernt:renderer-plugin-update",
} as const;

export type PluginKind = CloverPluginKind;

export type PluginEntryKind = CloverPluginEntryKind;

export type PluginDependency = CloverPluginDependency;

export type PluginItem = CloverPluginInfo;

export type RuntimeInfo = CloverRuntimeInfo;

export interface AboutAssets {
    glb: Uint8Array;
    luts: Uint8Array;
    fallbackPng: Uint8Array;
    wordmarkPng: Uint8Array;
}

export type PluginActionRequest =
    | { action: "load" | "unload" | "reload" | "enable" | "disable"; name: string }
    | { action: "rescan" };

export interface PluginActionResult {
    ok: boolean;
    error?: string;
    count: number;
}

export type OpenTargetRequest =
    | { kind: "coreDir" }
    | { kind: "pluginsDir" }
    | { kind: "plugin"; name: string }
    | { kind: "external"; url: string };

export type RendererEntry =
    | {
        name: string;
        mode: "esm";
        moduleUrl: string;
        epoch: number;
    }
    | {
        name: string;
        mode: "script";
        source: string;
        epoch: number;
    };

export interface PreloadEntry {
    name: string;
    code: string;
    epoch: number;
}

export type RendererPluginUpdateEvent =
    | { action: "unload"; name: string }
    | { action: "load"; entry: RendererEntry };

export interface CommandChatModeState {
    chatMode: CommandChatMode;
    effectiveChatMode: EffectiveCommandChatMode;
    chatEnabled: boolean;
}

export interface InvokeMap {
    [Channel.GetRuntimeInfo]: { args: []; result: RuntimeInfo };
    [Channel.GetAboutAssets]: { args: []; result: AboutAssets };
    [Channel.GetPlugins]: { args: []; result: PluginItem[] };
    [Channel.PluginAction]: { args: [PluginActionRequest]; result: PluginActionResult };
    [Channel.ReloadWindows]: { args: []; result: number };
    [Channel.OpenTarget]: { args: [OpenTargetRequest]; result: string };
    [Channel.EnsureWindowSize]: { args: []; result: void };
    [Channel.GetGuard]: { args: []; result: number | null };
    [Channel.SetGuard]: { args: [GuardSetRequest]; result: GuardSetResult };
    [Channel.GetRemoteDebugState]: { args: []; result: RemoteDebugState };
    [Channel.UpdateRemoteDebugConfig]: { args: [RemoteDebugConfigPatch]; result: RemoteDebugState };
    [Channel.RegenerateRemoteDebugToken]: { args: []; result: RemoteDebugState };
    [Channel.DisconnectRemoteDebugClients]: { args: []; result: RemoteDebugState };
    [Channel.GetCommandChatMode]: { args: []; result: CommandChatModeState };
    [Channel.SetCommandChatMode]: { args: [CommandChatMode]; result: CommandChatModeState };
    [Channel.GetFonts]: { args: []; result: FontSettings };
    [Channel.SetFonts]: { args: [Partial<CloverFontSettings>]; result: FontSettings };
    [Channel.ListSystemFonts]: { args: []; result: SystemFontFamily[] };
    [Channel.ReportPageInfo]: { args: [CloverPageInfo]; result: void };
    [Channel.BridgeInvoke]: { args: [targetPlugin: string, name: string, callArgs: unknown[]]; result: unknown };
    [Channel.BridgeInvokeWire]: { args: [targetPlugin: string, name: string, frame: Uint8Array]; result: Uint8Array };
    [Channel.BridgeSubscribe]: { args: [targetPlugin: string, name: string]; result: number };
    [Channel.BridgeUnsubscribe]: { args: [subId: number]; result: boolean };
    [Channel.RendererEntries]: { args: []; result: RendererEntry[] };
}

export type InvokeChannel = keyof InvokeMap;

export interface EventMap {
    [Channel.PluginsChanged]: [];
    [Channel.GuardChanged]: [lockedMask: number | null];
    [Channel.RemoteDebugStateChanged]: [state: RemoteDebugState];
    [Channel.CommandChatModeChanged]: [state: CommandChatModeState];
    [Channel.FontsChanged]: [fonts: FontSettings];
    [Channel.BridgeStreamBatch]: [subId: number, batch: unknown[]];
    [Channel.PreloadUnload]: [names: string[]];
    [Channel.RendererPluginUpdate]: [update: RendererPluginUpdateEvent];
}
