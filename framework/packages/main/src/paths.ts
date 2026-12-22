import { isAbsolute, relative, resolve, sep } from "node:path";

export function isPathInside(childPath: string, parentDir: string): boolean {
    const rel = relative(resolve(parentDir), resolve(childPath));
    return rel.length > 0 && !isAbsolute(rel) && rel.split(sep)[0] !== "..";
}
