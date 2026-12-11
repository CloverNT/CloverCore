# @clovernt/sdk

Type declarations and runtime proxies for CloverNT JavaScript plugins. Generated from
[CloverCore](https://github.com/CloverNT/CloverCore) and published to
[npm](https://www.npmjs.com/package/@clovernt/sdk).

The package carries the `CloverContext` , event, Wire and settings-page APIs. The framework itself is not
bundled: `clovernt` and `cloverntRenderer` are thin proxies over globals the runtime injects, so the SDK
must be bundled into your plugin together with the rest of your code.

## Quick start

```bash
pnpm add -D @clovernt/sdk
```

`latest` tracks stable `vX.Y.Z` releases; `next` carries prereleases built from the latest `CloverCore`
commit, whose version ends in `-<commit>`.

```ts
import { definePlugin } from "@clovernt/sdk";

export default definePlugin((ctx) => {
    ctx.logger.info(`Hello from ${ctx.name}`);
});
```

## Documentation

Full API reference: [clovernt.github.io/docs/core/js-api](https://clovernt.github.io/docs/core/js-api).

## License

LGPL-3.0 — see [LICENSE](https://github.com/CloverNT/CloverCore/blob/main/LICENSE).
