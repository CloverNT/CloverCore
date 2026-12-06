export const TRUSTED_ORIGIN = "app://.";
export const CLOVER_SCHEME = "clover";
export const CLOVER_PROTOCOL_PREFIX = `${CLOVER_SCHEME}://`;

export function isTrustedOrigin(origin: string | null | undefined): boolean {
    if (origin === TRUSTED_ORIGIN) {
        return true;
    }
    return typeof origin === "string" && origin.startsWith(CLOVER_PROTOCOL_PREFIX);
}
