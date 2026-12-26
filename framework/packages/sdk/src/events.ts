import type {
    CloverBuiltinEventName,
    CloverBuiltinEventSpecs,
    CommandExecutedEvent,
    ContactPinChangeEvent,
    EventControl,
    FriendAddEvent,
    FriendDeleteEvent,
    FriendFileUploadEvent,
    FriendPokeEvent,
    FriendRequestInfo,
    FriendTypingEvent,
    GroupAdminChangeEvent,
    GroupCardChangeEvent,
    GroupDisbandEvent,
    GroupEssenceChangeEvent,
    GroupFileUploadEvent,
    GroupHonorChangeEvent,
    GroupLuckyKingEvent,
    GroupMemberDecreaseEvent,
    GroupMemberIncreaseEvent,
    GroupMuteEvent,
    GroupNameChangeEvent,
    GroupPokeEvent,
    GroupReactionEvent,
    GroupRequestInfo,
    GroupTitleChangeEvent,
    GroupWholeMuteEvent,
    GuildAvatarPendantsUpdatedEvent,
    KickedOfflineEvent,
    LoginConnectedEvent,
    LoginDisconnectedEvent,
    LoginFailedEvent,
    LoginQrCodeEvent,
    LoginQrCodeScannedEvent,
    LoginVerifyRequiredEvent,
    MessageRecalledEvent,
    EventPriority as NativeEventPriority,
    MessageEvent as NativeMessageEvent,
    ProfileLikeEvent,
    ReadyEvent,
    SendMessageResult,
    VasGroupQuotaChangedEvent,
    VasMaterialChangedEvent,
    VasProfileChangedEvent,
    VasThemeChangedEvent,
    VasVipDataChangedEvent,
} from "./clovernt.gen";
import type { Sendable } from "./msg";

export type {
    CloverBuiltinEventName,
    CloverBuiltinEventSpecs,
    CommandExecutedEvent,
    ContactPinChangeEvent,
    EventControl,
    FriendAddEvent,
    FriendDeleteEvent,
    FriendFileUploadEvent,
    FriendPokeEvent,
    FriendRequestInfo,
    FriendTypingEvent,
    GroupAdminChangeEvent,
    GroupCardChangeEvent,
    GroupDisbandEvent,
    GroupEssenceChangeEvent,
    GroupFileUploadEvent,
    GroupHonorChangeEvent,
    GroupLuckyKingEvent,
    GroupMemberDecreaseEvent,
    GroupMemberIncreaseEvent,
    GroupMuteEvent,
    GroupNameChangeEvent,
    GroupPokeEvent,
    GroupReactionEvent,
    GroupRequestInfo,
    GroupTitleChangeEvent,
    GroupWholeMuteEvent,
    GuildAvatarPendantsUpdatedEvent,
    KickedOfflineEvent,
    LoginConnectedEvent,
    LoginDisconnectedEvent,
    LoginFailedEvent,
    LoginQrCodeEvent,
    LoginQrCodeScannedEvent,
    LoginVerifyRequiredEvent,
    MessageRecalledEvent,
    ProfileLikeEvent,
    ReadyEvent,
    VasGroupQuotaChangedEvent,
    VasMaterialChangedEvent,
    VasProfileChangedEvent,
    VasThemeChangedEvent,
    VasVipDataChangedEvent,
};

export interface MessageEvent extends NativeMessageEvent {
    reply: (content: Sendable, quoteSource?: boolean) => Promise<SendMessageResult>;
    recall: () => Promise<void>;
    react: (emojiId: string | number, set?: boolean) => Promise<void>;
}

type DecoratedMessageTopics =
    | "clovernt:message"
    | "clovernt:private-message"
    | "clovernt:group-message"
    | "clovernt:temp-message";

export type ReadonlyEventContext = Omit<EventControl, "cancel">;

export type CancellableEventContext = EventControl;

export type CloverBuiltinEventMap = {
    [K in CloverBuiltinEventName]: K extends DecoratedMessageTopics
        ? [messageEvent: MessageEvent]
        : CloverBuiltinEventSpecs[K]["args"];
};

export interface CloverEventMap extends CloverBuiltinEventMap {
}

export const EventPriority = {
    Monitor: -128,
    Lowest: 0,
    Low: 1,
    Normal: 2,
    High: 3,
    Highest: 4,
} as const satisfies Record<keyof typeof NativeEventPriority, NativeEventPriority>;

export type EventPriorityValue = (typeof EventPriority)[keyof typeof EventPriority];

export type EventArgsOf<T> = [T] extends [void]
    ? []
    : T extends readonly unknown[]
        ? [...T]
        : [payload: T];

type ReadonlyPayload<T> = T extends (...args: any[]) => any
    ? T
    : T extends Uint8Array
        ? Readonly<Uint8Array>
        : T extends object
            ? { readonly [K in keyof T]: T[K] }
            : T;

type ReadonlyTuple<Tuple extends readonly unknown[]> = Tuple extends readonly [infer Head, ...infer Tail]
    ? [ReadonlyPayload<Head>, ...ReadonlyTuple<Tail>]
    : Tuple extends readonly []
        ? []
        : Array<ReadonlyPayload<Tuple[number]>>;

export type MonitorEventArgsOf<T> = [T] extends [void]
    ? []
    : T extends readonly unknown[]
        ? ReadonlyTuple<T>
        : [payload: ReadonlyPayload<T>];

export type EventArgsFor<T, P extends EventPriorityValue> = [P] extends [never]
    ? never
    : [typeof EventPriority.Monitor] extends [P]
            ? MonitorEventArgsOf<T>
            : EventArgsOf<T>;

export type EventContextFor<K, P extends EventPriorityValue> = [P] extends [never]
    ? never
    : [typeof EventPriority.Monitor] extends [P]
            ? ReadonlyEventContext
            : K extends CloverBuiltinEventName
                ? CloverBuiltinEventSpecs[K]["cancellable"] extends true
                    ? CancellableEventContext
                    : ReadonlyEventContext
                : CancellableEventContext;

type UntypedTopic<TName extends string> = [TName] extends [keyof CloverEventMap] ? never : TName;

type EmittablePluginTopic = Exclude<keyof CloverEventMap & string, CloverBuiltinEventName | `clovernt:${string}`>;

type UntypedEmittableTopic<TName extends string> = TName extends `clovernt:${string}`
    ? never
    : [TName] extends [keyof CloverEventMap]
            ? never
            : TName;

export interface CloverEvents {
    on: (<K extends keyof CloverEventMap, P extends EventPriorityValue = typeof EventPriority.Normal>(
        name: K,
        callback: (...args: [...EventArgsFor<CloverEventMap[K], P>, ctx: EventContextFor<K, P>]) => unknown,
        priority?: P,
    ) => number) & (<TName extends string, P extends EventPriorityValue = typeof EventPriority.Normal>(
        name: UntypedTopic<TName>,
        callback: (...args: any[]) => unknown,
        priority?: P,
    ) => number);

    once: (<K extends keyof CloverEventMap, P extends EventPriorityValue = typeof EventPriority.Normal>(
        name: K,
        callback: (...args: [...EventArgsFor<CloverEventMap[K], P>, ctx: EventContextFor<K, P>]) => unknown,
        priority?: P,
    ) => number) & (<TName extends string, P extends EventPriorityValue = typeof EventPriority.Normal>(
        name: UntypedTopic<TName>,
        callback: (...args: any[]) => unknown,
        priority?: P,
    ) => number);

    monitor: (<K extends keyof CloverEventMap>(
        name: K,
        callback: (...args: [...MonitorEventArgsOf<CloverEventMap[K]>, ctx: ReadonlyEventContext]) => unknown,
    ) => number) & (<TName extends string>(
        name: UntypedTopic<TName>,
        callback: (...args: any[]) => unknown,
    ) => number);

    off: (id: number) => boolean;

    emit: (<K extends EmittablePluginTopic>(name: K, ...args: EventArgsOf<CloverEventMap[K]>) => boolean) & (<TName extends string>(name: UntypedEmittableTopic<TName>, ...args: unknown[]) => boolean);
}
