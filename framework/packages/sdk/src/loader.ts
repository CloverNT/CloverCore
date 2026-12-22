/**
 * Thrown when a plugin imports `@clovernt/sdk` outside the CloverNT runtime.
 */
export function missingRuntimeBinding(name: string): Error {
    return new Error(`@clovernt/sdk: globalThis.${name} is missing; the SDK only works inside the CloverNT runtime`);
}

/**
 * Creates a method-binding proxy over a lazily resolved runtime object so ES module imports stay live even before the
 * target runtime sub-object is attached.
 */
export function lazySubProxy<T extends object>(select: () => T | undefined): T {
    return new Proxy({} as T, {
        get(_target, property) {
            const obj = select() as Record<string | symbol, unknown> | undefined;
            if (!obj) {
                return;
            }
            const value = obj[property];
            return typeof value === "function"
                ? (value as (...args: unknown[]) => unknown).bind(obj)
                : value;
        },
    });
}
