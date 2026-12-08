import type {
    NtAlbumApi,
    NtAuthApi,
    NtAvatarApi,
    NtClientApi,
    NtCollectionApi,
    NtEmojiApi,
    NtFileApi,
    NtFileAssistantApi,
    NtFlashTransferApi,
    NtFriendApi,
    NtGroupApi,
    NtGuildApi,
    NtMsgApi,
    NtOnlineStatusApi,
    NtRecentApi,
    NtRichMediaApi,
    NtRobotApi,
    NtSearchApi,
    NtSettingApi,
    NtStorageApi,
    NtSystemApi,
    NtTicketApi,
    NtUserApi,
    NtVasApi,
} from "../../clovernt.gen";
import { nt } from "../nt";

export * from "../nt";

function domainProxy<K extends keyof NtClientApi>(key: K): NtClientApi[K] {
    return new Proxy({}, {
        get(_target, property) {
            const sub = nt[key] as unknown as Record<string | symbol, unknown>;
            const value = sub[property];
            return typeof value === "function"
                ? (value as (...args: unknown[]) => unknown).bind(sub)
                : value;
        },
    }) as NtClientApi[K];
}

export function isReady(): boolean {
    return nt.isReady();
}

export function invokeKernel(serviceName: string, methodName: string, argsJson?: string): Promise<string> {
    return nt.invokeKernel(serviceName, methodName, argsJson);
}

export function callWrapperService(serviceGetter: string, methodName: string, args?: unknown): unknown {
    return nt.callWrapperService(serviceGetter, methodName, args);
}

export const auth: NtAuthApi = domainProxy("auth");
export const ticket: NtTicketApi = domainProxy("ticket");
export const msg: NtMsgApi = domainProxy("msg");
export const richMedia: NtRichMediaApi = domainProxy("richMedia");
export const group: NtGroupApi = domainProxy("group");
export const friend: NtFriendApi = domainProxy("friend");
export const friends: NtFriendApi = domainProxy("friends");
export const file: NtFileApi = domainProxy("file");
export const user: NtUserApi = domainProxy("user");
export const profile: NtUserApi = domainProxy("profile");
export const onlineStatus: NtOnlineStatusApi = domainProxy("onlineStatus");
export const recent: NtRecentApi = domainProxy("recent");
export const avatar: NtAvatarApi = domainProxy("avatar");
export const emoji: NtEmojiApi = domainProxy("emoji");
export const search: NtSearchApi = domainProxy("search");
export const collection: NtCollectionApi = domainProxy("collection");
export const album: NtAlbumApi = domainProxy("album");
export const fileAssistant: NtFileAssistantApi = domainProxy("fileAssistant");
export const flashTransfer: NtFlashTransferApi = domainProxy("flashTransfer");
export const setting: NtSettingApi = domainProxy("setting");
export const storage: NtStorageApi = domainProxy("storage");
export const robot: NtRobotApi = domainProxy("robot");
export const guild: NtGuildApi = domainProxy("guild");
export const vas: NtVasApi = domainProxy("vas");
export const system: NtSystemApi = domainProxy("system");

export default nt;
