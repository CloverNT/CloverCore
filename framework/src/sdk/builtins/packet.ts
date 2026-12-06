import type { Credential, Encryption, O3Packet, Packet, PacketApi } from "../../clovernt.gen";
import { clovernt } from "../runtime";

export type { Credential, Encryption, O3Packet, Packet, PacketApi };

export const packet: PacketApi = new Proxy({} as PacketApi, {
    get(_target, property) {
        const target = clovernt.packet as unknown as Record<string | symbol, unknown>;
        const value = target[property];
        return typeof value === "function"
            ? (value as (...args: unknown[]) => unknown).bind(target)
            : value;
    },
});

export function ready(): boolean {
    return clovernt.packet.ready();
}

export function guardAvailable(): boolean {
    return clovernt.packet.guardAvailable();
}

export function lockedFamilies(): number {
    return clovernt.packet.lockedFamilies();
}

export function packetLocked(): boolean {
    return clovernt.packet.packetLocked();
}

export function credentialLocked(): boolean {
    return clovernt.packet.credentialLocked();
}

export function patchGuardState(): number {
    return clovernt.packet.patchGuardState();
}

export function patchGuardActive(): boolean {
    return clovernt.packet.patchGuardActive();
}

export function patchGuardEnabledNext(): boolean {
    return clovernt.packet.patchGuardEnabledNext();
}

export function patchGuardRestartPending(): boolean {
    return clovernt.packet.patchGuardRestartPending();
}

export function credential(): Credential | undefined {
    return clovernt.packet.credential();
}

export function send(command: string, body: ArrayBuffer | ArrayBufferView): number | undefined {
    return clovernt.packet.send(command, body);
}

export function call(command: string, body: ArrayBuffer | ArrayBufferView, timeoutMs: number): Packet | undefined {
    return clovernt.packet.call(command, body, timeoutMs);
}

export function receive(command: string, timeoutMs: number): Packet | undefined {
    return clovernt.packet.receive(command, timeoutMs);
}

export function receiveSeq(seq: number, timeoutMs: number): Packet | undefined {
    return clovernt.packet.receiveSeq(seq, timeoutMs);
}

export default packet;
