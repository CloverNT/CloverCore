import type { CloverWindowKind } from "../../sdk/src/shared/hooks";

export function normalizeRoute(rawHashOrUrl: string): string {
    if (!rawHashOrUrl) {
        return "";
    }
    const hashIdx = rawHashOrUrl.indexOf("#");
    if (hashIdx < 0 && rawHashOrUrl.includes("://")) {
        return "";
    }
    const raw = hashIdx >= 0
        ? rawHashOrUrl.slice(hashIdx + 1)
        : rawHashOrUrl;
    const queryIdx = raw.indexOf("?");
    const pathPart = queryIdx >= 0
        ? raw.slice(0, queryIdx)
        : raw;
    if (!pathPart) {
        return "";
    }
    return pathPart.startsWith("/")
        ? pathPart
        : `/${pathPart}`;
}

export function inferWindowKind(windowName: string, route: string, url: string): CloverWindowKind {
    const lowerName = windowName.toLowerCase();
    const lowerRoute = route.toLowerCase();
    const lowerUrl = url.toLowerCase();

    if (
        lowerName.includes("login")
        || lowerRoute.startsWith("/login")
        || lowerUrl.includes("login.html")
    ) {
        return "login";
    }
    if (
        windowName === "SettingWindow"
        || lowerName.includes("setting")
        || lowerRoute.startsWith("/setting")
    ) {
        return "setting";
    }
    if (
        windowName === "MainWindow"
        || lowerRoute === "/main"
        || lowerRoute.startsWith("/main/")
    ) {
        return "main";
    }
    if (
        windowName === "ChatWindow"
        || lowerName.includes("chat")
        || lowerRoute.startsWith("/aio")
        || lowerRoute.startsWith("/chat")
    ) {
        return "chat";
    }
    if (
        lowerName.includes("guild")
        || lowerRoute.startsWith("/guild")
    ) {
        return "guild";
    }
    if (
        windowName === "MsgRecordWindow"
        || lowerName.includes("record")
        || lowerRoute.startsWith("/record")
    ) {
        return "record";
    }
    if (
        lowerName.includes("profile")
        || lowerRoute.startsWith("/profile")
    ) {
        return "profile";
    }
    return "other";
}
