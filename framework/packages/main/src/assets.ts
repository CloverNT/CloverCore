import type { Buffer } from "node:buffer";
import type { AboutAssets } from "../../protocol/src/ipc";
import { readFileSync } from "node:fs";

import { join } from "node:path";

let cached: AboutAssets | undefined;

function read(name: string): Buffer {
    return readFileSync(join(__dirname, "assets", name));
}

export function readAboutAssets(): AboutAssets {
    return cached ??= {
        glb: read("QQ.glb"),
        luts: read("filament_luts.bin"),
        fallbackPng: read("o6a.png"),
        wordmarkPng: read("o_y.png"),
    };
}
