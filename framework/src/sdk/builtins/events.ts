import type { CloverEvents } from "../events";
import { EventPriority } from "../events";
import { clovernt } from "../runtime";

export * from "../events";

export const events: CloverEvents = new Proxy({} as CloverEvents, {
    get(_target, property) {
        const bus = clovernt.events as unknown as Record<string | symbol, unknown>;
        const value = bus[property];
        return typeof value === "function"
            ? (value as (...args: unknown[]) => unknown).bind(bus)
            : value;
    },
});

export const on: CloverEvents["on"] = ((...args: Parameters<CloverEvents["on"]>) => (clovernt.events.on as (...a: unknown[]) => number)(...args)) as CloverEvents["on"];

export const once: CloverEvents["once"] = ((...args: Parameters<CloverEvents["once"]>) => (clovernt.events.once as (...a: unknown[]) => number)(...args)) as CloverEvents["once"];

export const monitor: CloverEvents["monitor"] = ((...args: Parameters<CloverEvents["monitor"]>) => (clovernt.events.monitor as (...a: unknown[]) => number)(...args)) as CloverEvents["monitor"];

export function off(id: number): boolean {
    return clovernt.events.off(id);
}

export const emit: CloverEvents["emit"] = (...args: Parameters<CloverEvents["emit"]>) => clovernt.events.emit(...args);

export { EventPriority };
export default events;
