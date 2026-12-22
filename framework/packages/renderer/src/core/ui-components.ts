import type {
    CloverSelectOption,
    CloverUiComponents,
} from "../../../sdk/src/shared/hooks";
import {
    alert,
    button,
    Dropdown,
    group,
    row,
    tag,
    toggleSwitch,
} from "./components";
import { h } from "./dom";

export function createUiComponents(): CloverUiComponents {
    return {
        group(title, body, options) {
            return group(title, body, options);
        },

        row(options) {
            return row(options);
        },

        toggle(options) {
            let current = Boolean(options.checked);
            let el: HTMLElement | null = null;

            const syncDom = (nextChecked: boolean): void => {
                current = nextChecked;
                if (!el) {
                    return;
                }
                el.classList.toggle("is-active", current);
                el.setAttribute("aria-checked", String(current));
            };

            el = toggleSwitch({
                checked: current,
                disabled: options.disabled,
                title: options.title,
                onToggle: () => {
                    const next = !current;
                    syncDom(next);
                    options.onChange(next);
                },
            });
            return el;
        },

        button(label, options) {
            return button(label, options);
        },

        tag(text, color = "blue", title) {
            return tag(text, color, title);
        },

        alert(options) {
            return alert(options);
        },

        input(options) {
            const el = h("input", {
                class: "clovernt-input",
                type: "text",
                placeholder: options.placeholder,
                disabled: options.disabled,
            });
            el.value = options.value;
            if (options.width) {
                el.style.width = options.width;
            }
            el.addEventListener("change", () => {
                options.onChange(el.value);
            });
            return el;
        },

        numberInput(options) {
            const el = h("input", {
                class: "clovernt-input clovernt-num",
                type: "number",
                disabled: options.disabled,
            });
            if (options.min !== undefined) {
                el.min = String(options.min);
            }
            if (options.max !== undefined) {
                el.max = String(options.max);
            }
            if (options.step !== undefined) {
                el.step = String(options.step);
            }
            el.value = String(options.value);
            el.style.width = options.width ?? "96px";
            el.addEventListener("change", () => {
                let parsed = Number(el.value);
                if (!Number.isFinite(parsed)) {
                    parsed = options.value;
                }
                if (options.min !== undefined && parsed < options.min) {
                    parsed = options.min;
                }
                if (options.max !== undefined && parsed > options.max) {
                    parsed = options.max;
                }
                el.value = String(parsed);
                options.onChange(parsed);
            });
            return el;
        },

        select<T extends string = string>(options: {
            value: T;
            options: ReadonlyArray<CloverSelectOption<T>>;
            disabled?: boolean;
            title?: string;
            onChange: (value: T) => void;
        }): HTMLElement {
            const dropdown = new Dropdown(options.title ?? "", value => {
                options.onChange(value as T);
            });
            dropdown.set(
                options.options.map(item => ({ value: item.value, label: item.label })),
                options.value,
                options.disabled ?? false,
            );
            return dropdown.element;
        },
    };
}
