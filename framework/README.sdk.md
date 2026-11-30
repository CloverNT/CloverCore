# @clovernt/sdk

Type declarations and runtime proxies for CloverNT JavaScript plugins. Generated from
[CloverCore](https://github.com/CloverNT/CloverCore) and published to
[CloverNT/clovernt-sdk](https://github.com/CloverNT/clovernt-sdk).

The package carries the `CloverContext` , event, Wire and settings-page APIs. The framework itself is not
bundled: `clovernt` and `cloverntRenderer` are thin proxies over globals the runtime injects, so the SDK
must be bundled into your plugin together with the rest of your code.

## Quick start

The package is not on npm yet; install it from its repository:

```bash
npm install --save-dev "git+https://github.com/CloverNT/clovernt-sdk.git#dev"
```

`#main` tracks stable releases, `#dev` tracks the latest `CloverCore` build.
By now, there's only dev branch available.

```ts
import { definePlugin } from "@clovernt/sdk";

export default definePlugin(ctx => {
    ctx.logger.info(`Hello from ${ctx.name}`);
});
```

## Documentation

Full API reference: [clovernt.github.io/docs/core/js-api](https://clovernt.github.io/docs/core/js-api).

## License

LGPL-3.0 — see [LICENSE](https://github.com/CloverNT/CloverCore/blob/main/LICENSE).
