import type { Buffer } from "node:buffer";
import type { AboutAssets } from "../../protocol/src/ipc";
import { readFileSync } from "node:fs";

import { join } from "node:path";

let cached: AboutAssets | undefined;
let evictTimer: ReturnType<typeof setTimeout> | undefined;

function read(name: string): Buffer {
    return readFileSync(join(__dirname, "assets", name));
}

export function readAboutAssets(): AboutAssets {
    cached ??= {
        glb: read("QQ.glb"),
        luts: read("filament_luts.bin"),
        fallbackPng: read("o6a.png"),
        wordmarkPng: read("o_y.png"),
    };
    if (evictTimer !== undefined) {
        clearTimeout(evictTimer);
    }
    evictTimer = setTimeout(() => {
        cached = undefined;
        evictTimer = undefined;
    }, 60000);
    evictTimer.unref?.();
    return cached;
}
