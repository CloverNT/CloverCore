import type { SettingsStore } from "../store";
import {
    GuardFamily,
    isPatchGuardActive,
    isPatchGuardEnabledNext,
    isPatchGuardRestartPending,
} from "../../../../protocol/src/guard";
import { formatDebugWsUrl } from "../../../../protocol/src/remote-debug";
import {
    alert,
    button,
    type Content,
    glyph,
    group,
    row,
    spinner,
    stateLabel,
    tag,
    toggleSwitch,
    type Tone,
} from "../../../../renderer/src/core/components";
import { h } from "../../../../renderer/src/core/dom";
import { ICONS } from "../../../../renderer/src/core/icons";
import { showToast } from "../../../../renderer/src/core/toast";
import { uiRegistry } from "../../../../renderer/src/core/ui-registry";
import { rebuiltView, type View, type ViewContext } from "./context";

const GUARD_POLL_MS = 2000;

const PATCHGUARD_LABEL = "PatchGuard 进程完整性检测";

const FAMILIES = [
    { family: GuardFamily.Packet, title: "Packet 数据包接口", desc: "收发网络包，监听并修改相关事件" },
    { family: GuardFamily.Credential, title: "Credential 登录凭据接口", desc: "读取登录凭据（A2、D2、D2Key）" },
] as const;

function lockSummary(mask: number): string {
    switch (mask & GuardFamily.Api) {
        case GuardFamily.Api:
            return "已全部锁定";
        case 0:
            return "已全部解锁";
        case GuardFamily.Credential:
            return "已解锁 Packet";
        default:
            return "已解锁 Credential";
    }
}

function patchGuardSummary(mask: number): { text: string; icon: string; tone?: Tone } {
    const active = isPatchGuardActive(mask);
    const enabledNext = isPatchGuardEnabledNext(mask);
    if (active && enabledNext) {
        return { text: "已开启", icon: ICONS.lock };
    }
    if (active) {
        return { text: "重启后关闭", icon: ICONS.unlock, tone: "warn" };
    }
    if (enabledNext) {
        return { text: "重启后开启", icon: ICONS.lock, tone: "ok" };
    }
    return { text: "已关闭", icon: ICONS.unlock, tone: "warn" };
}

async function copyText(text: string, label: string): Promise<void> {
    try {
        await navigator.clipboard.writeText(text);
        showToast(`已复制${label}`, "success", 2000);
    }
    catch {
        showToast(`复制${label}失败`, "error", 2400);
    }
}

function unsupportedNotice(store: SettingsStore): HTMLElement | undefined {
    if (store.guardMask !== null) {
        return undefined;
    }
    return alert({
        block: true,
        text: "当前 CloverLoader 版本未提供 CloverGuard 接口，敏感接口限制与完整性保护暂不可用。",
    });
}

function confirmationNotice(store: SettingsStore): HTMLElement | undefined {
    const request = store.guardPending;
    if (!request || request.locked) {
        return undefined;
    }
    const action = request.families === GuardFamily.PatchGuard
        ? "关闭"
        : "解锁";
    return alert({
        block: true,
        text: `正在等待确认：请在 CloverLoader 弹出的确认框里确认${action} ${request.label}。确认框可能被其他窗口挡住。`,
    });
}

function restartNotice(store: SettingsStore): HTMLElement | undefined {
    const mask = store.guardMask;
    if (mask === undefined || mask === null || !isPatchGuardRestartPending(mask)) {
        return undefined;
    }
    const enabledNext = isPatchGuardEnabledNext(mask);
    return alert({
        block: true,
        tone: enabledNext ? undefined : "warn",
        text: enabledNext
            ? "PatchGuard 将在下次启动 QQ 时开启；当前进程仍未启用完整性检测。"
            : "PatchGuard 将在下次启动 QQ 时关闭；当前进程仍处于保护中。",
    });
}

function remoteDebugErrorNotice(store: SettingsStore): HTMLElement | undefined {
    const error = store.remoteDebug?.error;
    if (!error) {
        return undefined;
    }
    return alert({
        block: true,
        tone: "error",
        text: `远程调试服务启动失败：${error}`,
    });
}

function remoteDebugExposureNotice(store: SettingsStore): HTMLElement | undefined {
    const state = store.remoteDebug;
    if (!state || !state.config.enabled || state.isLoopback) {
        return undefined;
    }
    return alert({
        block: true,
        tone: "warn",
        text: "远程调试当前监听非本机地址，拥有访问令牌的局域网设备可以管理插件并执行代码，请妥善保管令牌。",
    });
}

function guardGroup(store: SettingsStore): HTMLElement {
    const mask = store.guardMask;
    const pending = store.guardPending;
    const supported = mask !== undefined && mask !== null;
    const busy = !supported || pending !== undefined;
    const lockedMask = supported
        ? mask & GuardFamily.Api
        : 0;
    const familyRows = FAMILIES.map(({ family, title, desc }) => {
        const locked = (lockedMask & family) !== 0;
        const waiting = pending !== undefined && !pending.locked && (pending.families & family) !== 0;
        let actionLabel = locked ? "解锁" : "上锁";
        if (waiting) {
            actionLabel = "等待确认...";
        }
        return row({
            title: supported
                ? [
                        title,
                        locked
                            ? tag("已上锁", "grey")
                            : tag("已解锁", "warn"),
                    ]
                : title,
            tip: desc,
            wrapTip: true,
            tail: [
                waiting && spinner(),
                button(actionLabel, {
                    disabled: busy,
                    onClick: () => void store.setGuard(family, !locked, title),
                }),
            ],
        });
    });
    const batchRow = row({
        title: "批量操作",
        tip: "一次解锁或上锁全部敏感接口",
        tail: [
            button("全部解锁", {
                disabled: busy || lockedMask === 0,
                onClick: () => void store.setGuard(lockedMask, false, lockedMask === GuardFamily.Api
                    ? "Packet 与 Credential 接口"
                    : FAMILIES.find(({ family }) => (lockedMask & family) !== 0)!.title),
            }),
            button("全部上锁", {
                disabled: busy || lockedMask === GuardFamily.Api,
                onClick: () => void store.setGuard(GuardFamily.Api, true, "全部敏感接口"),
            }),
        ],
    });
    let extra: Content | Content[] | undefined;
    if (mask === null) {
        extra = "当前加载器不支持";
    }
    else if (mask !== undefined) {
        const allLocked = lockedMask === GuardFamily.Api;
        extra = [
            glyph(allLocked
                ? ICONS.lock
                : ICONS.unlock, allLocked
                ? undefined
                : "warn"),
            lockSummary(mask),
        ];
    }
    return group("敏感接口", [...familyRows, batchRow], {
        extra,
        note: "解锁需要在 CloverLoader 弹出的确认框里确认，上锁立即生效。不用时请保持上锁。",
    });
}

function patchGuardGroup(store: SettingsStore): HTMLElement {
    const mask = store.guardMask;
    const pending = store.guardPending;
    const supported = mask !== undefined && mask !== null;
    const busy = !supported || pending !== undefined;
    const active = supported && isPatchGuardActive(mask);
    const enabledNext = supported && isPatchGuardEnabledNext(mask);
    const restartPending = supported && active !== enabledNext;
    const waiting = pending !== undefined && !pending.locked && (pending.families & GuardFamily.PatchGuard) !== 0;
    const summary = supported
        ? patchGuardSummary(mask)
        : undefined;

    const tags = supported
        ? [
                active
                    ? tag("生效中", "grey")
                    : tag("已关闭", "warn"),
                restartPending && (enabledNext
                    ? tag("重启后开启", "ok")
                    : tag("重启后关闭", "warn")),
            ]
        : [];

    let toggleTitle: string;
    if (!supported) {
        toggleTitle = "当前 CloverLoader 不支持 PatchGuard";
    }
    else if (enabledNext) {
        toggleTitle = "关闭 PatchGuard（下次启动生效）";
    }
    else {
        toggleTitle = "开启 PatchGuard（下次启动生效）";
    }

    return group("完整性保护", [
        row({
            title: [PATCHGUARD_LABEL, ...tags],
            tip: "防止 QQ 的关键运行时数据被篡改，以及非法的模块加载",
            wrapTip: true,
            tail: [
                waiting && spinner(),
                waiting && h("span", "clovernt-row__value", "等待确认..."),
                toggleSwitch({
                    checked: enabledNext,
                    disabled: busy,
                    title: toggleTitle,
                    onToggle: () => void store.setGuard(GuardFamily.PatchGuard, !enabledNext, PATCHGUARD_LABEL),
                }),
            ],
        }),
    ], {
        extra: mask === null
            ? "当前加载器不支持"
            : summary && [
                glyph(summary.icon, summary.tone),
                summary.text,
            ],
        note: "关闭需要在 CloverLoader 弹出的确认框里确认，更改在下次启动 QQ 时生效。",
    });
}

function remoteDebugGroup(
    store: SettingsStore,
    hostInput: HTMLInputElement,
    portInput: HTMLInputElement,
    tokenVisible: boolean,
    toggleTokenVisible: () => void,
): HTMLElement {
    const state = store.remoteDebug;
    const busy = store.remoteDebugBusy || !state;

    hostInput.disabled = busy;
    portInput.disabled = busy;
    if (state) {
        if (document.activeElement !== hostInput) {
            hostInput.value = state.config.host;
        }
        if (document.activeElement !== portInput) {
            portInput.value = String(state.config.port);
        }
    }

    let extra: Content | undefined;
    if (!state) {
        extra = "正在读取状态";
    }
    else if (state.running) {
        extra = stateLabel(
            state.clientCount > 0
                ? `运行中，${state.clientCount} 个连接`
                : "运行中",
            { tone: "ok" },
        );
    }
    else if (state.error) {
        extra = stateLabel("启动失败", { tone: "error" });
    }
    else {
        extra = stateLabel("未启动");
    }

    const enabled = state?.config.enabled ?? false;
    const wsUrl = state
        ? state.url ?? formatDebugWsUrl(state.config.host, state.config.port)
        : undefined;
    let tokenTip: string | undefined;
    if (state) {
        tokenTip = tokenVisible
            ? state.config.token
            : "••••••••••••••••••••••••";
    }

    const body: Content[] = [
        row({
            title: "启用远程调试",
            tip: "开启 WebSocket 调试服务，重启 QQ 后保持当前开关状态",
            wrapTip: true,
            tail: [
                store.remoteDebugBusy && spinner(),
                toggleSwitch({
                    checked: enabled,
                    disabled: busy,
                    title: enabled ? "关闭远程调试" : "开启远程调试",
                    onToggle: () => void store.updateRemoteDebug(
                        { enabled: !enabled },
                        enabled ? "已关闭远程调试" : "已开启远程调试",
                    ),
                }),
            ],
        }),
        row({
            title: "监听地址",
            tip: "默认仅绑定本机 127.0.0.1，按回车或离开输入框保存",
            wrapTip: true,
            tail: hostInput,
        }),
        row({
            title: "监听端口",
            tip: "1 到 65535 之间的 TCP 端口，按回车或离开输入框保存",
            wrapTip: true,
            tail: portInput,
        }),
        row({
            title: "连接地址",
            tip: wsUrl,
            tail: button("复制地址", {
                disabled: !wsUrl,
                onClick: () => void copyText(wsUrl!, "连接地址"),
            }),
        }),
        row({
            title: "访问令牌",
            tip: tokenTip,
            tail: [
                button(tokenVisible ? "隐藏" : "显示", {
                    disabled: !state,
                    onClick: toggleTokenVisible,
                }),
                button("复制令牌", {
                    disabled: !state,
                    onClick: () => void copyText(state!.config.token, "访问令牌"),
                }),
                button("重新生成", {
                    disabled: busy,
                    onClick: () => void store.regenerateRemoteDebugToken(),
                }),
            ],
        }),
    ];

    if (state?.running) {
        body.push(row({
            title: "调试连接",
            tip: state.clientCount > 0
                ? `当前有 ${state.clientCount} 个调试客户端已连接`
                : "当前没有调试客户端连接",
            tail: button("断开全部连接", {
                disabled: busy || state.clientCount === 0,
                onClick: () => void store.disconnectRemoteDebugClients(),
            }),
        }));
    }

    return group("远程调试", body, {
        extra,
        note: state
            ? `配置文件保存在 ${state.configPath}，桌面与无头模式共用该配置。不用时请关闭。`
            : "基于 WebSocket JSON-RPC 2.0 协议，不用时请关闭。",
    });
}

function developerModeGroup(): HTMLElement {
    return group("开发者模式", [
        row({
            title: "启用开发者模式",
            tip: "关闭后「开发者选项」入口会从概览消失。在「关于QQ」页连点 5 次 CloverCore 版本号可以重新开启。",
            wrapTip: true,
            tail: toggleSwitch({
                checked: true,
                title: "关闭开发者模式",
                onToggle: () => {
                    uiRegistry().setDeveloperMode(false);
                    showToast("已关闭开发者模式", "info");
                },
            }),
        }),
    ]);
}

export function developerView({ store }: ViewContext): View {
    let tokenVisible = false;

    const hostInput = h("input", {
        class: "clovernt-input",
        type: "text",
        placeholder: "127.0.0.1",
        spellcheck: false,
        "aria-label": "监听地址",
        onChange: () => {
            const state = store.remoteDebug;
            if (!state) {
                return;
            }
            const host = hostInput.value.trim();
            if (!host || /\s/.test(host)) {
                hostInput.value = state.config.host;
                showToast("请输入有效的监听地址", "error", 2400);
                return;
            }
            if (host !== state.config.host) {
                void store.updateRemoteDebug({ host }, "已保存监听地址");
            }
        },
    });
    hostInput.style.width = "160px";

    const portInput = h("input", {
        class: "clovernt-input clovernt-num",
        type: "number",
        min: "1",
        max: "65535",
        placeholder: "19850",
        "aria-label": "监听端口",
        onChange: () => {
            const state = store.remoteDebug;
            if (!state) {
                return;
            }
            const port = Number(portInput.value.trim());
            if (!Number.isInteger(port) || port < 1 || port > 65535) {
                portInput.value = String(state.config.port);
                showToast("端口必须为 1 到 65535 之间的整数", "error", 2400);
                return;
            }
            if (port !== state.config.port) {
                void store.updateRemoteDebug({ port }, "已保存监听端口");
            }
        },
    });
    portInput.style.width = "96px";

    const view = rebuiltView(() => [
        unsupportedNotice(store),
        confirmationNotice(store),
        restartNotice(store),
        remoteDebugErrorNotice(store),
        remoteDebugExposureNotice(store),
        guardGroup(store),
        patchGuardGroup(store),
        remoteDebugGroup(store, hostInput, portInput, tokenVisible, () => {
            tokenVisible = !tokenVisible;
            view.update();
        }),
        developerModeGroup(),
    ]);
    const timer = setInterval(() => {
        if (view.element.isConnected && !document.hidden && store.guardPending === undefined && store.guardMask !== null) {
            store.syncGuard().catch(() => {}); // the next poll retries
        }
    }, GUARD_POLL_MS);
    void store.syncGuard();
    void store.syncRemoteDebug().catch(() => {});
    return {
        ...view,
        dispose: () => clearInterval(timer),
    };
}
