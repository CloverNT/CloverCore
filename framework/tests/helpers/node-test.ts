// The suite runs under the built-in Node.js test runner, not Vitest. Re-exporting
// here keeps the `node:test` import out of the `*.test.ts` files the Vitest-oriented
// `test/no-import-node-test` rule targets.
export { after, before, test } from "node:test";
export type { TestContext } from "node:test";
