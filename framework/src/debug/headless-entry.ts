import type { DebugCloverGlobal } from "./types";
import { loadBinding } from "../main/binding";
import { coreConfigDirectory } from "../main/settings";
import { errorMessage } from "../sdk/shared/errors";
import { createBridgeStreamRouter } from "./bridge-stream-router";
import { RemoteDebugController } from "./controller";

const binding = loadBinding();
const cloverGlobal = (globalThis as unknown as { clovernt?: DebugCloverGlobal }).clovernt ?? {};
const logger = cloverGlobal.log?.("remote-debug");
const bridgeStreamRouter = createBridgeStreamRouter(binding);
const coreConfigDir = coreConfigDirectory(binding);

export const controller = new RemoteDebugController(
    {
        mode: "headless",
        hasUI: false,
        binding,
        cloverGlobal,
        logger,
        listWindows: () => [],
        reloadWindows: () => 0,
        evalInRenderer: () => Promise.reject(new Error("Headless mode does not have renderer windows")),
        subscribeBridgeStream: (targetPlugin, name, onBatch) => {
            const subId = bridgeStreamRouter.subscribe(targetPlugin, name, onBatch);
            return {
                subId,
                unsubscribe: () => {
                    bridgeStreamRouter.unsubscribe(subId);
                },
            };
        },
    },
    coreConfigDir,
);

void controller.init().catch((error: unknown) => {
    logger?.error(`remote debug initialization failed: ${errorMessage(error)}`);
});

export function shutdown(): void {
    bridgeStreamRouter.dispose();
    void controller.shutdown();
}
