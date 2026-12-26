import type { WebContents } from "electron";

import type { CloverBinding } from "./binding";
import type { BridgeStreamRouter } from "./bridge-stream-router";
import { Channel } from "../../protocol/src/ipc";
import { createBridgeStreamRouter } from "./bridge-stream-router";
import { handle } from "./ipc";

export type { BridgeStreamRouter } from "./bridge-stream-router";
export { createBridgeStreamRouter } from "./bridge-stream-router";

function assertNonEmptyString(value: unknown, label: string): asserts value is string {
    if (typeof value !== "string" || value.length === 0) {
        throw new TypeError(`${label} must be a non-empty string`);
    }
}

export function installBridgeGateway(
    binding: Pick<
        CloverBinding,
        "bridgeInvoke" | "bridgeInvokeWire" | "bridgeSubscribe" | "bridgeUnsubscribe" | "setBridgeStreamSink"
    >,
    registerHandler: typeof handle = handle,
    externalRouter?: BridgeStreamRouter,
): () => void {
    const ownedRouter = externalRouter === undefined;
    const router = externalRouter ?? createBridgeStreamRouter(binding);
    const subOwner = new Map<number, WebContents>();
    const wcSubs = new Map<number, Set<number>>();
    const wcLifecycleCleanups = new Map<number, () => void>();

    const cleanupWebContents = (wcId: number, detachLifecycle = false): void => {
        if (detachLifecycle) {
            const detach = wcLifecycleCleanups.get(wcId);
            if (detach) {
                wcLifecycleCleanups.delete(wcId);
                detach();
            }
        }
        const subs = wcSubs.get(wcId);
        if (!subs) {
            return;
        }
        wcSubs.delete(wcId);
        for (const subId of subs) {
            subOwner.delete(subId);
            router.unsubscribe(subId);
        }
    };

    const ensureWebContentsLifecycleHook = (sender: WebContents): void => {
        const senderId = sender.id;
        if (wcLifecycleCleanups.has(senderId)) {
            return;
        }
        const onDestroyed = (): void => cleanupWebContents(senderId, true);
        const onDidStartNavigation = (
            _event: unknown,
            _url: string,
            isInPlace: boolean,
            isMainFrame: boolean,
        ): void => {
            if (isMainFrame && !isInPlace) {
                cleanupWebContents(senderId);
            }
        };
        const onRenderProcessGone = (): void => cleanupWebContents(senderId);

        const emitter = sender as unknown as {
            once?: (event: string, listener: (...args: any[]) => void) => void;
            on?: (event: string, listener: (...args: any[]) => void) => void;
            removeListener?: (event: string, listener: (...args: any[]) => void) => void;
        };

        emitter.once?.("destroyed", onDestroyed);
        emitter.on?.("did-start-navigation", onDidStartNavigation);
        emitter.on?.("render-process-gone", onRenderProcessGone);

        wcLifecycleCleanups.set(senderId, () => {
            emitter.removeListener?.("destroyed", onDestroyed);
            emitter.removeListener?.("did-start-navigation", onDidStartNavigation);
            emitter.removeListener?.("render-process-gone", onRenderProcessGone);
        });
    };

    registerHandler(Channel.BridgeInvoke, (_event, targetPlugin, name, callArgs) => {
        assertNonEmptyString(targetPlugin, "targetPlugin");
        assertNonEmptyString(name, "endpoint name");
        const normalizedArgs = Array.isArray(callArgs)
            ? callArgs
            : [];
        return binding.bridgeInvoke(targetPlugin, name, normalizedArgs);
    });

    registerHandler(Channel.BridgeInvokeWire, (_event, targetPlugin, name, frame) => {
        assertNonEmptyString(targetPlugin, "targetPlugin");
        assertNonEmptyString(name, "endpoint name");
        if (!(frame instanceof Uint8Array)) {
            throw new TypeError("CloverWire frame must be a Uint8Array");
        }
        // Zero-unpack binary pass-through straight into C++ BridgeRuntime!
        return binding.bridgeInvokeWire(targetPlugin, name, frame);
    });

    registerHandler(Channel.BridgeSubscribe, (event, targetPlugin, name) => {
        assertNonEmptyString(targetPlugin, "targetPlugin");
        assertNonEmptyString(name, "stream name");
        const sender = event.sender;
        if (sender.isDestroyed()) {
            throw new Error("Cannot subscribe from a destroyed WebContents");
        }

        const subId = router.subscribe(targetPlugin, name, batch => {
            const wc = subOwner.get(subId);
            if (!wc) {
                return;
            }
            if (wc.isDestroyed()) {
                cleanupWebContents(wc.id, true);
                return;
            }
            wc.send(Channel.BridgeStreamBatch, subId, batch);
        });
        subOwner.set(subId, sender);

        let set = wcSubs.get(sender.id);
        if (!set) {
            set = new Set<number>();
            wcSubs.set(sender.id, set);
        }
        set.add(subId);

        ensureWebContentsLifecycleHook(sender);

        return subId;
    });

    registerHandler(Channel.BridgeUnsubscribe, (event, subId) => {
        if (typeof subId !== "number" || !Number.isFinite(subId) || subId <= 0) {
            return false;
        }
        const owner = subOwner.get(subId);
        if (!owner || owner.id !== event.sender.id) {
            return false;
        }
        subOwner.delete(subId);
        const set = wcSubs.get(owner.id);
        if (set) {
            set.delete(subId);
            if (set.size === 0) {
                wcSubs.delete(owner.id);
            }
        }
        return router.unsubscribe(subId);
    });

    return () => {
        for (const detach of [
            ...wcLifecycleCleanups.values(),
        ]) {
            detach();
        }
        wcLifecycleCleanups.clear();
        for (const subId of [
            ...subOwner.keys(),
        ]) {
            router.unsubscribe(subId);
        }
        subOwner.clear();
        wcSubs.clear();
        if (ownedRouter) {
            router.dispose();
        }
    };
}
