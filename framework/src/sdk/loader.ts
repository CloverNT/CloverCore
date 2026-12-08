/**
 * Thrown when a plugin imports `@clovernt/sdk` outside the CloverNT runtime.
 */
export function missingRuntimeBinding(name: string): Error {
    return new Error(`@clovernt/sdk: globalThis.${name} is missing; the SDK only works inside the CloverNT runtime`);
}
