import type { Session } from "electron";
import type { CloverBinding } from "./binding";
import { readFileSync } from "node:fs";
import { extname, join } from "node:path";
import { app, protocol, session } from "electron";
import { CLOVER_SCHEME, isTrustedOrigin } from "../../protocol/src/trust";
import { locateSdkDir, safeRealpathWithin } from "./module-format";

const MIME_BY_EXT: Record<string, string> = {
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".cjs": "text/javascript; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".html": "text/html; charset=utf-8",
    ".wasm": "application/wasm",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".jpeg": "image/jpeg",
    ".webp": "image/webp",
    ".gif": "image/gif",
    ".ico": "image/x-icon",
    ".woff2": "font/woff2",
    ".woff": "font/woff",
    ".ttf": "font/ttf",
    ".otf": "font/otf",
};

const CLOVER_PRIVILEGES = {
    scheme: CLOVER_SCHEME,
    privileges: {
        standard: true,
        secure: true,
        supportFetchAPI: true,
        corsEnabled: true,
        bypassCSP: true,
        codeCache: true,
        stream: true,
    },
} as const;

const EPOCH_SEGMENT_RE = /^@v\d+$/;

function mimeForPath(filePath: string): string {
    return MIME_BY_EXT[extname(filePath).toLowerCase()] ?? "application/octet-stream";
}

function isTrustedRequest(request: Request): boolean {
    const referrer = request.referrer;
    if (!referrer) {
        return true;
    }
    try {
        const refOrigin = new URL(referrer).origin;
        return isTrustedOrigin(refOrigin) || referrer.startsWith("app://") || referrer.startsWith(`${CLOVER_SCHEME}://`);
    }
    catch {
        return false;
    }
}

function isImmutableCloverUrl(urlString: string): boolean {
    try {
        const parsed = new URL(urlString);
        if (parsed.protocol !== `${CLOVER_SCHEME}:`) {
            return false;
        }
        if (parsed.hostname === "sdk" || parsed.hostname === "framework") {
            return true;
        }
        if (parsed.hostname === "plugin") {
            const segments = parsed.pathname.split("/").filter(Boolean);
            return segments.length >= 3 && EPOCH_SEGMENT_RE.test(segments[1]);
        }
        return false;
    }
    catch {
        return false;
    }
}

export function resolveCloverUrlToFile(
    urlString: string,
    sdkDir: string | null,
    getUnits: CloverBinding["getActiveJsUnits"],
    frameworkDir?: string | null,
): string | null {
    let parsed: URL;
    try {
        parsed = new URL(urlString);
    }
    catch {
        return null;
    }
    if (parsed.protocol !== `${CLOVER_SCHEME}:`) {
        return null;
    }

    const rawSegments = parsed.pathname.split("/").filter(Boolean);
    if (rawSegments.length === 0) {
        return null;
    }

    let segments: string[];
    try {
        segments = rawSegments.map(seg => decodeURIComponent(seg));
    }
    catch {
        return null;
    }
    if (segments.some(seg => seg.length === 0 || seg === "." || seg === ".." || seg.includes("\0") || seg.includes("\\") || seg.includes("/"))) {
        return null;
    }

    if (parsed.hostname === "sdk") {
        if (!sdkDir) {
            return null;
        }
        return safeRealpathWithin(join(sdkDir, ...segments), sdkDir);
    }

    if (parsed.hostname === "framework") {
        if (!frameworkDir) {
            return null;
        }
        return safeRealpathWithin(join(frameworkDir, ...segments), frameworkDir);
    }

    if (parsed.hostname === "plugin") {
        if (segments.length < 2) {
            return null;
        }
        const ownerOrName = segments[0];
        let restStart = 1;
        if (restStart < segments.length && EPOCH_SEGMENT_RE.test(segments[restStart])) {
            restStart += 1;
        }
        if (restStart >= segments.length) {
            return null;
        }
        const units = getUnits();
        const matched = units.find(u => u.key === ownerOrName) ?? units.find(u => u.name === ownerOrName);
        if (!matched || !matched.directory) {
            return null;
        }
        return safeRealpathWithin(join(matched.directory, ...segments.slice(restStart)), matched.directory);
    }

    return null;
}

export function installCloverProtocol(binding: CloverBinding): void {
    const sdkDir = locateSdkDir(binding.coreDir);
    const frameworkDir = binding.coreDir
        ? join(binding.coreDir, "framework")
        : null;
    let schemeRegistered = false;

    const origRegister = protocol.registerSchemesAsPrivileged.bind(protocol);
    protocol.registerSchemesAsPrivileged = customSchemes => {
        schemeRegistered = true;
        const alreadyIncluded = Array.isArray(customSchemes)
            && customSchemes.some(entry => entry?.scheme === CLOVER_SCHEME);
        return origRegister(alreadyIncluded
            ? customSchemes
            : [...customSchemes, CLOVER_PRIVILEGES]);
    };

    const handledSessions = new WeakSet<Session>();
    const attachSession = (sess: Session | null | undefined): void => {
        if (!sess || handledSessions.has(sess) || !sess.protocol || typeof sess.protocol.handle !== "function") {
            return;
        }
        handledSessions.add(sess);
        sess.protocol.handle(CLOVER_SCHEME, (request: Request) => {
            if (!isTrustedRequest(request)) {
                return new Response("Forbidden", { status: 403 });
            }
            const resolved = resolveCloverUrlToFile(request.url, sdkDir, binding.getActiveJsUnits, frameworkDir);
            if (!resolved) {
                return new Response("Not Found", { status: 404 });
            }
            try {
                const body = readFileSync(resolved);
                return new Response(body, {
                    status: 200,
                    headers: {
                        "content-type": mimeForPath(resolved),
                        // Versioned plugin URLs (@v<epoch>), SDK, and framework bundles are immutable and benefit from Chromium V8 codeCache.
                        "cache-control": isImmutableCloverUrl(request.url)
                            ? "public, max-age=31536000, immutable"
                            : "no-store",
                        "access-control-allow-origin": "*",
                    },
                });
            }
            catch {
                return new Response("Not Found", { status: 404 });
            }
        });
    };

    app.on("session-created", attachSession);
    void app.whenReady().then(() => {
        attachSession(session.defaultSession);
    });

    // If the host creates its ready transition without invoking registerSchemesAsPrivileged, ensure registration before ready.
    queueMicrotask(() => {
        if (!schemeRegistered && !app.isReady()) {
            try {
                origRegister([CLOVER_PRIVILEGES]);
                schemeRegistered = true;
            }
            catch {
                // Host already registered privileged schemes.
            }
        }
    });
}
