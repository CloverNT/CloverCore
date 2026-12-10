import type { CloverBinding } from "../main/binding";

export interface BridgeStreamRouter {
    subscribe: (targetPlugin: string, name: string, onBatch: (batch: unknown[]) => void) => number;
    unsubscribe: (subId: number) => boolean;
    dispose: () => void;
}

export function createBridgeStreamRouter(
    binding: Pick<CloverBinding, "bridgeSubscribe" | "bridgeUnsubscribe" | "setBridgeStreamSink">,
): BridgeStreamRouter {
    const callbacks = new Map<number, (batch: unknown[]) => void>();
    let installed = false;

    const ensureInstalled = (): void => {
        if (installed) {
            return;
        }
        installed = true;
        binding.setBridgeStreamSink((subId: number, batch: unknown[]) => {
            const cb = callbacks.get(subId);
            if (!cb) {
                return;
            }
            try {
                cb(batch);
            }
            catch {
                // Isolate individual stream consumer errors.
            }
        });
    };

    return {
        subscribe(targetPlugin, name, onBatch) {
            ensureInstalled();
            const subId = binding.bridgeSubscribe(targetPlugin, name);
            callbacks.set(subId, onBatch);
            return subId;
        },
        unsubscribe(subId) {
            if (!callbacks.has(subId)) {
                return false;
            }
            callbacks.delete(subId);
            try {
                return binding.bridgeUnsubscribe(subId);
            }
            catch {
                return false;
            }
        },
        dispose() {
            if (installed) {
                installed = false;
                binding.setBridgeStreamSink(null);
            }
            for (const subId of [
                ...callbacks.keys(),
            ]) {
                try {
                    binding.bridgeUnsubscribe(subId);
                }
                catch {
                    // Ignore teardown errors.
                }
            }
            callbacks.clear();
        },
    };
}
