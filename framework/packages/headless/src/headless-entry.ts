import type { DebugCloverGlobal } from "../../debug/src/types";
import { RemoteDebugController } from "../../debug/src/controller";
import { loadBinding } from "../../main/src/binding";
import { createBridgeStreamRouter } from "../../main/src/bridge-stream-router";
import { createCommandsFacade } from "../../sdk/src/commands";
import { errorMessage } from "../../sdk/src/shared/errors";

const binding = loadBinding();
const cloverGlobal = (globalThis as unknown as { clovernt: DebugCloverGlobal }).clovernt;
const logger = cloverGlobal.log("remote-debug");
const bridgeStreamRouter = createBridgeStreamRouter(binding);

Object.defineProperty(cloverGlobal, "commands", {
    configurable: true,
    enumerable: true,
    get: () => createCommandsFacade(binding.commandsForOwner(binding.resolveCallerOwner())),
});

binding.setContextDecorator((ctx, ownerKey) => {
    ctx.commands = createCommandsFacade(binding.commandsForOwner(ownerKey));
});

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
    binding.coreConfigDir,
);

void controller.init().catch((error: unknown) => {
    logger.error(`remote debug initialization failed: ${errorMessage(error)}`);
});

export function shutdown(): void {
    bridgeStreamRouter.dispose();
    void controller.shutdown();
}
