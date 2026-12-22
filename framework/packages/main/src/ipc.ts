import type { EventMap, InvokeChannel, InvokeMap } from "../../protocol/src/ipc";

import { ipcMain, type IpcMainInvokeEvent, webContents } from "electron";
import { isTrustedOrigin } from "../../protocol/src/trust";

export type Handler<C extends InvokeChannel> = (
    event: IpcMainInvokeEvent,
    ...args: InvokeMap[C]["args"]
) => InvokeMap[C]["result"] | Promise<InvokeMap[C]["result"]>;

export function isTrustedSender(event: Pick<IpcMainInvokeEvent, "senderFrame">): boolean {
    return isTrustedOrigin(event.senderFrame?.origin);
}

export function handle<C extends InvokeChannel>(channel: C, handler: Handler<C>, options: { anyOrigin?: boolean } = {}): void {
    ipcMain.handle(channel, (event, ...args: unknown[]) => {
        if (!options.anyOrigin && !isTrustedSender(event)) {
            throw new Error(`${channel} is not available to ${event.senderFrame?.origin ?? "a closed frame"}`);
        }
        return (handler as (event: IpcMainInvokeEvent, ...args: unknown[]) => unknown)(event, ...args);
    });
}

export function broadcast<E extends keyof EventMap>(channel: E, ...args: EventMap[E]): void {
    for (const contents of webContents.getAllWebContents()) {
        if (!contents.isDestroyed() && isTrustedOrigin(contents.mainFrame?.origin)) {
            contents.send(channel, ...args);
        }
    }
}

export function broadcastToAll<E extends keyof EventMap>(channel: E, ...args: EventMap[E]): void {
    for (const contents of webContents.getAllWebContents()) {
        if (!contents.isDestroyed()) {
            contents.send(channel, ...args);
        }
    }
}
