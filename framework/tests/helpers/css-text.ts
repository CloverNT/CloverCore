import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";

const prefix = "\0clovernt:css-text:";

/** Resolves CSS imports to virtual modules that export the file contents as text. */
export const cssAsText = {
    name: "clovernt:css-as-text",
    resolveId(source: string, importer: string | undefined) {
        if (!source.endsWith(".css")) {
            return null;
        }
        const path = importer === undefined
            ? source
            : join(dirname(importer), source);
        return `${prefix}${path}.js`;
    },
    load(id: string) {
        if (!id.startsWith(prefix)) {
            return null;
        }
        const path = id.slice(prefix.length, -".js".length);
        return `export default ${JSON.stringify(readFileSync(path, "utf8"))};`;
    },
};
