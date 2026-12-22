import type { PluginEntryKind, PluginItem } from "../../../../protocol/src/ipc";
import {
    alert,
    button,
    emptyState,
    group,
    iconButton,
    iconSlot,
    setButton,
    spinner,
    stateLabel,
    tag,
    toggleSwitch,
} from "../../../../renderer/src/core/components";
import { h, svg } from "../../../../renderer/src/core/dom";
import { ICONS } from "../../../../renderer/src/core/icons";
import { uiRegistry } from "../../../../renderer/src/core/ui-registry";
import { ACTION_FAILED, type PluginAction } from "../store";
import { pageElement, type View, type ViewContext } from "./context";
import { KIND_STYLE, kindLabel, pluginAvatar } from "./plugin-info";

type PluginFilter = "all" | "loaded" | "disabled" | "unloaded" | "native" | "js" | "mixed" | "external";

const STATUS_FILTERS: readonly PluginFilter[] = [
    "all",
    "loaded",
    "unloaded",
    "disabled",
];

const KIND_FILTERS: readonly PluginFilter[] = [
    "native",
    "js",
    "mixed",
    "external",
];

const FILTERS: Record<PluginFilter, { label: string; test: (plugin: PluginItem) => boolean }> = {
    all: {
        label: "全部",
        test: () => true,
    },
    loaded: {
        label: "已启用",
        test: p => p.loaded && !p.disabled,
    },
    unloaded: {
        label: "未加载",
        test: p => !p.loaded && !p.disabled,
    },
    disabled: {
        label: "已禁用",
        test: p => p.disabled,
    },
    native: {
        label: "Native",
        test: p => p.kind === "native",
    },
    js: {
        label: "JavaScript",
        test: p => p.kind === "js",
    },
    mixed: {
        label: "Mixed",
        test: p => p.kind === "mixed",
    },
    external: {
        label: "外部加载器",
        test: p => p.kind === "external",
    },
};

const ENTRY_INFO: Record<PluginEntryKind, { label: string; title: string }> = {
    native: {
        label: "Native",
        title: "原生动态库模块",
    },
    main: {
        label: "Main",
        title: "主进程脚本",
    },
    preload: {
        label: "Preload",
        title: "预加载脚本，加载或卸载时自动重载界面",
    },
    renderer: {
        label: "Renderer",
        title: "渲染进程脚本，支持热加载与热卸载",
    },
};

const PENDING_LABEL: Record<PluginAction, string> = {
    load: "加载中",
    unload: "停用中",
    reload: "重载中",
    enable: "启用中",
    disable: "禁用中",
};

const FOCUS_HIGHLIGHT_MS = 1600;

function matchesSearch(plugin: PluginItem, query: string): boolean {
    return [
        plugin.name,
        plugin.id,
        plugin.type,
        plugin.author,
        plugin.description,
    ].some(field => field?.toLowerCase().includes(query));
}

function detailItem(label: string, content: Array<Node | string>): HTMLElement {
    return h(
        "div",
        "clovernt-plugin-detail",
        h("span", "clovernt-plugin-detail__label", label),
        h("span", "clovernt-plugin-detail__value", ...content),
    );
}

function pluginDetails(plugin: PluginItem): HTMLElement | undefined {
    const items: HTMLElement[] = [];

    if (plugin.author) {
        items.push(detailItem("作者", [plugin.author]));
    }

    if (plugin.entries.length > 0) {
        items.push(detailItem(
            "入口",
            [
                h(
                    "span",
                    "clovernt-entry-list",
                    ...plugin.entries.map(entry => h(
                        "span",
                        {
                            class: entry === "preload"
                                ? "clovernt-entry-badge is-preload"
                                : "clovernt-entry-badge",
                            title: ENTRY_INFO[entry].title,
                        },
                        ENTRY_INFO[entry].label,
                    )),
                ),
            ],
        ));
    }

    if (plugin.dependencies.length > 0) {
        const depsText = plugin.dependencies
            .map(({ name, version, optional }) => {
                const verSuffix = version
                    ? ` ${version}`
                    : "";
                const optSuffix = optional
                    ? "（可选）"
                    : "";
                return `${name}${verSuffix}${optSuffix}`;
            })
            .join("、");
        items.push(detailItem("依赖", [depsText]));
    }

    return items.length > 0
        ? h("div", "clovernt-plugin-details", ...items)
        : undefined;
}

function pluginActions(plugin: PluginItem, { store, push }: ViewContext): HTMLElement {
    const pending = store.pendingPlugins.get(plugin.id);
    const busy = pending !== undefined;
    const pinned = plugin.loaded && !plugin.unloadable;
    const [page] = plugin.loaded
        ? uiRegistry().pagesForPlugin(plugin.name)
        : [];
    const active = plugin.loaded && !plugin.disabled;

    let toggleTitle = "加载并启用插件";
    if (plugin.disabled) {
        toggleTitle = plugin.loaded
            ? "恢复启用插件"
            : "启用并加载插件";
    }
    else if (plugin.loaded) {
        toggleTitle = pinned
            ? "禁用插件（重启 QQ 后生效）"
            : "禁用插件";
    }

    let middleAction: HTMLElement;
    if (plugin.loaded) {
        let reloadTitle = "热重载插件";
        if (pinned) {
            reloadTitle = "当前插件不支持热重载";
        }
        else if (plugin.disabled) {
            reloadTitle = "请先恢复启用再热重载";
        }
        middleAction = iconButton(ICONS.refresh, {
            title: reloadTitle,
            disabled: busy || pinned || plugin.disabled,
            spinning: pending === "reload",
            onClick: () => void store.runPluginAction("reload", plugin),
        });
    }
    else if (plugin.disabled) {
        middleAction = iconSlot();
    }
    else {
        middleAction = iconButton(ICONS.ban, {
            title: "禁用插件",
            disabled: busy,
            onClick: () => void store.runPluginAction("disable", plugin),
        });
    }

    return h(
        "div",
        "clovernt-plugin-item__actions",
        pending && stateLabel(PENDING_LABEL[pending], {
            mark: spinner(),
        }),
        page && iconButton(ICONS.settings, {
            title: `打开 ${page.title}`,
            onClick: () => push({ view: "page", id: page.id }),
        }),
        iconButton(ICONS.folder, {
            title: "打开插件目录",
            onClick: () => void store.openTarget({ kind: "plugin", name: plugin.name }),
        }),
        middleAction,
        toggleSwitch({
            checked: active,
            disabled: busy,
            title: toggleTitle,
            onToggle: () => void store.runPluginAction(active ? "disable" : "enable", plugin),
        }),
    );
}

function pluginItem(plugin: PluginItem, ctx: ViewContext, highlighted: boolean): HTMLElement {
    const { store } = ctx;
    const error = store.pluginErrors.get(plugin.id);
    const pinned = plugin.loaded && !plugin.unloadable;
    let className = "clovernt-plugin-item";
    if (!plugin.loaded || plugin.disabled)
        className += " is-off";
    if (store.pendingPlugins.has(plugin.id))
        className += " is-busy";
    if (highlighted)
        className += " is-highlighted";

    return h(
        "div",
        { class: className, "data-plugin": plugin.id },
        h(
            "div",
            "clovernt-plugin-item__body",
            pluginAvatar(plugin),
            h(
                "div",
                "clovernt-plugin-item__main",
                h(
                    "div",
                    "clovernt-plugin-item__head",
                    h("span", "clovernt-plugin-item__name", plugin.name),
                    plugin.version && h("span", "clovernt-plugin-item__ver clovernt-num", plugin.version),
                    tag(kindLabel(plugin), KIND_STYLE[plugin.kind].tag),
                    plugin.passive && tag("被动加载", "orange", "仅在被其他插件依赖时加载"),
                    pinned && tag("不支持热卸载", "grey", "当前插件需重启 QQ 才能卸载"),
                    plugin.loaded && plugin.disabled && tag("重启后禁用", "warn", "已写入 .disabled，重启 QQ 后不加载"),
                ),
                plugin.description && h("div", "clovernt-plugin-item__desc", plugin.description),
                pluginDetails(plugin),
            ),
            pluginActions(plugin, ctx),
        ),
        error && alert({
            tone: "error",
            text: error.message
                ? `${ACTION_FAILED[error.action]}：${error.message}`
                : ACTION_FAILED[error.action],
            onClose: () => store.dismissPluginError(plugin),
        }),
    );
}

export function pluginsView(ctx: ViewContext, focus?: string): View {
    const { store } = ctx;
    let filter: PluginFilter = "all";
    let query = "";
    let highlight = focus;
    let scrollToHighlight = focus !== undefined;
    let highlightTimer: number | undefined;

    const setQuery = (value: string) => {
        query = value;
        update();
    };

    const input = h("input", {
        type: "text",
        placeholder: "搜索插件名称、作者或描述",
        "aria-label": "搜索插件",
        onInput: () => setQuery(input.value),
    });

    const clearQuery = () => {
        input.value = "";
        setQuery("");
    };

    const clear = h(
        "button",
        {
            class: "clovernt-search__clear",
            type: "button",
            title: "清空搜索",
            "aria-label": "清空搜索",
            onClick: () => {
                clearQuery();
                input.focus();
            },
        },
        svg(ICONS.clear),
    );

    const rescanButton = button("重新扫描", {
        title: "重新扫描插件目录",
        onClick: () => void store.rescan(),
    });

    const reloadUiButton = button("重载界面", {
        title: "重载所有 QQ 窗口界面",
        onClick: () => void store.reloadWindows(),
    });

    const openDirButton = iconButton(ICONS.folder, {
        title: "打开插件目录",
        onClick: () => void store.openTarget({ kind: "pluginsDir" }),
    });
    openDirButton.classList.add("clovernt-plugins-dir-btn");

    const topBar = h(
        "div",
        "clovernt-plugins-bar",
        h("div", "clovernt-search", svg(ICONS.search), input, clear),
        h(
            "div",
            "clovernt-plugins-bar__actions",
            rescanButton,
            reloadUiButton,
            openDirButton,
        ),
    );

    const filterBar = h("div", "clovernt-filters clovernt-plugins-filters");
    const header = h("div", "clovernt-card clovernt-plugins-header", topBar, filterBar);
    const list = h("div", "clovernt-plugin-groups");
    const element = pageElement();
    element.append(header, list);

    function renderChip(id: PluginFilter): HTMLButtonElement {
        const active = filter === id;
        return h(
            "button",
            {
                class: active
                    ? "clovernt-chip is-active"
                    : "clovernt-chip",
                type: "button",
                "aria-pressed": String(active),
                onClick: () => {
                    filter = id;
                    update();
                },
            },
            FILTERS[id].label,
            h("span", "clovernt-chip__count clovernt-num", String(store.plugins.filter(FILTERS[id].test).length)),
        );
    }

    function renderFilters(): void {
        const statusChips = STATUS_FILTERS.filter(id => id !== "unloaded" || filter === id || store.plugins.some(FILTERS.unloaded.test));
        const kindChips = KIND_FILTERS.filter(id => id !== "external" || filter === id || store.plugins.some(FILTERS.external.test));
        const children: Node[] = statusChips.map(renderChip);
        if (kindChips.length > 0) {
            children.push(h("span", { class: "clovernt-plugins-filters__sep", "aria-hidden": "true" }));
            children.push(...kindChips.map(renderChip));
        }
        filterBar.replaceChildren(...children);
    }

    function renderEmpty(): HTMLElement | undefined {
        if (store.plugins.length === 0) {
            if (store.loadError && !store.info) {
                return emptyState({
                    icon: ICONS.alertCircle,
                    title: "读取插件列表失败",
                    desc: store.loadError,
                    actions: [
                        button("重试", {
                            onClick: () => void store.refreshWithToast(),
                        }),
                    ],
                });
            }
            return store.info && emptyState({
                icon: ICONS.externalPlugin,
                title: "尚未安装插件",
                desc: "将包含 clover.json 的插件目录放入插件文件夹，然后重新扫描。",
                detail: store.info.pluginsDir,
                actions: [
                    button("打开插件目录", {
                        variant: "primary",
                        onClick: () => void store.openTarget({ kind: "pluginsDir" }),
                    }),
                    button(store.rescanning ? "扫描中..." : "重新扫描", {
                        disabled: store.rescanning,
                        onClick: () => void store.rescan(),
                    }),
                    button(store.reloadingWindows ? "重载中..." : "重载界面", {
                        disabled: store.reloadingWindows,
                        onClick: () => void store.reloadWindows(),
                    }),
                ],
            });
        }
        const term = query.trim();
        return emptyState({
            icon: ICONS.search,
            title: "未找到匹配的插件",
            desc: term
                ? `没有名称、作者或描述包含「${term}」的插件`
                : `当前没有${FILTERS[filter].label}的插件`,
            actions: [
                term
                    ? button("清空搜索", {
                            onClick: () => clearQuery(),
                        })
                    : button("查看全部", {
                            onClick: () => {
                                filter = "all";
                                update();
                            },
                        }),
            ],
        });
    }

    function renderList(): void {
        const term = query.trim().toLowerCase();
        const shown = store.plugins.filter(plugin => FILTERS[filter].test(plugin) && (!term || matchesSearch(plugin, term)));
        const groups = [
            {
                title: "已启用",
                plugins: shown.filter(plugin => plugin.loaded && !plugin.disabled),
            },
            {
                title: "未加载",
                plugins: shown.filter(plugin => !plugin.loaded && !plugin.disabled),
            },
            {
                title: "已禁用",
                plugins: shown.filter(plugin => plugin.disabled),
            },
        ].filter(entry => entry.plugins.length > 0);

        if (groups.length === 0) {
            const empty = renderEmpty();
            list.replaceChildren(...empty
                ? [empty]
                : []);
            return;
        }

        list.replaceChildren(...groups.map(({ title, plugins }) => group(
            title,
            plugins.map(plugin => pluginItem(plugin, ctx, plugin.id === highlight)),
            { extra: `${plugins.length} 个` },
        )));

        const target = scrollToHighlight && highlight
            ? list.querySelector(`[data-plugin="${CSS.escape(highlight)}"]`)
            : null;
        if (target) {
            scrollToHighlight = false;
            requestAnimationFrame(() => target.isConnected && target.scrollIntoView({ block: "center" }));
            highlightTimer = window.setTimeout(() => {
                highlight = undefined;
                update();
            }, FOCUS_HIGHLIGHT_MS);
        }
    }

    function update(): void {
        const installed = store.plugins.length > 0;
        header.hidden = !installed && store.info !== undefined;
        clear.hidden = query === "";
        setButton(rescanButton, store.rescanning ? "扫描中..." : "重新扫描", store.rescanning);
        setButton(reloadUiButton, store.reloadingWindows ? "重载中..." : "重载界面", store.reloadingWindows);
        renderFilters();
        renderList();
    }

    update();
    return {
        element,
        update,
        dispose: () => clearTimeout(highlightTimer),
    };
}
