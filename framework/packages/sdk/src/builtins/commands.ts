import type { CloverCommands } from "../commands";
import { arg, createCommandsFacade } from "../commands";
import { lazySubProxy } from "../loader";
import { clovernt } from "../runtime";

export * from "../commands";

function resolveCommands(): CloverCommands {
    return createCommandsFacade(clovernt.commands);
}

export const commands: CloverCommands = lazySubProxy(resolveCommands);

export const command: CloverCommands["command"] = (name, description) => resolveCommands().command(name, description);

export const unregister: CloverCommands["unregister"] = nameOrQualified => resolveCommands().unregister(nameOrQualified);

export const softEnum: CloverCommands["softEnum"] = (name, initialValues) => resolveCommands().softEnum(name, initialValues);

export const listSoftEnums: CloverCommands["listSoftEnums"] = () => resolveCommands().listSoftEnums();

export const use: CloverCommands["use"] = (middleware, priority) => resolveCommands().use(middleware, priority);

export const setPermissionResolver: CloverCommands["setPermissionResolver"] = (resolver, priority) => resolveCommands().setPermissionResolver(resolver, priority);

export const execute: CloverCommands["execute"] = (line, origin) => resolveCommands().execute(line, origin);

export const executeSegments: CloverCommands["executeSegments"] = (segments, origin) => resolveCommands().executeSegments(segments, origin);

export const complete: CloverCommands["complete"] = (line, cursor, origin) => resolveCommands().complete(line, cursor, origin);

export const list: CloverCommands["list"] = filterOrigin => resolveCommands().list(filterOrigin);

export const find: CloverCommands["find"] = (nameOrQualified, filterOrigin) => resolveCommands().find(nameOrQualified, filterOrigin);

export const config: CloverCommands["config"] = () => resolveCommands().config();

export const setConfig: CloverCommands["setConfig"] = (cfg, persist) => resolveCommands().setConfig(cfg, persist);

export const reloadConfig: CloverCommands["reloadConfig"] = () => resolveCommands().reloadConfig();

export const effectiveChatMode: CloverCommands["effectiveChatMode"] = () => resolveCommands().effectiveChatMode();

export const isChatEnabled: CloverCommands["isChatEnabled"] = () => resolveCommands().isChatEnabled();

export { arg };
export default commands;
