function noop(): void {}

function noopFalse(): boolean {
    return false;
}

function noopResolved(): Promise<void> {
    return Promise.resolve();
}

function getRuntime(): { qqVersion?: string; env?: { dataDir?: string } } | undefined {
    return (globalThis as { clovernt?: { qqVersion?: string; env?: { dataDir?: string } } }).clovernt;
}

export const app = {
    on: noop,
    once: noop,
    removeListener: noop,
    off: noop,
    quit: noop,
    exit: noop,
    relaunch: noop,
    isReady: noopFalse,
    whenReady: noopResolved,
    getVersion: (): string => getRuntime()?.qqVersion ?? "0.0.0",
    getPath: (_name?: string): string => getRuntime()?.env?.dataDir ?? "",
    setPath: noop,
    getAppPath: (): string => getRuntime()?.env?.dataDir ?? "",
    commandLine: {
        appendSwitch: noop,
        appendArgument: noop,
        hasSwitch: noopFalse,
        getSwitchValue: (): string => "",
    },
};

export const ipcMain = {
    on: noop,
    once: noop,
    handle: noop,
    handleOnce: noop,
    removeListener: noop,
    removeAllListeners: noop,
    removeHandler: noop,
};

export const ipcRenderer = {
    on: noop,
    once: noop,
    removeListener: noop,
    removeAllListeners: noop,
    send: noop,
    sendSync: (): undefined => undefined,
    invoke: noopResolved,
    postMessage: noop,
};

export const contextBridge = {
    exposeInMainWorld: noop,
    exposeInIsolatedWorld: noop,
};

export const webFrame = {
    executeJavaScript: noopResolved,
    executeJavaScriptInIsolatedWorld: noopResolved,
    insertCSS: (): string => "",
    removeInsertedCSS: noop,
};

const webRequest = {
    onHeadersReceived: noop,
    onBeforeRequest: noop,
    onBeforeSendHeaders: noop,
    onSendHeaders: noop,
    onResponseStarted: noop,
    onBeforeRedirect: noop,
    onCompleted: noop,
    onErrorOccurred: noop,
};

const sessionProtocol = {
    handle: noop,
    unhandle: noop,
    isProtocolHandled: noopFalse,
    registerFileProtocol: noopFalse,
    registerStringProtocol: noopFalse,
    registerBufferProtocol: noopFalse,
    registerHttpProtocol: noopFalse,
    unregisterProtocol: noopFalse,
};

const defaultSession = {
    webRequest,
    protocol: sessionProtocol,
    registerPreloadScript: (): string => "",
    unregisterPreloadScript: noop,
    getPreloadScripts: (): unknown[] => [],
    setPreloads: noop,
    getPreloads: (): string[] => [],
    clearCache: noopResolved,
};

export const session = {
    defaultSession,
    fromPartition: (_partition?: string) => defaultSession,
};

export const protocol = {
    registerSchemesAsPrivileged: noop,
    handle: noop,
    unhandle: noop,
    isProtocolHandled: noopFalse,
};

export const webContents = {
    getAllWebContents: (): unknown[] => [],
    getFocusedWebContents: (): null => null,
    fromId: (): null => null,
};

export class BrowserWindow {
    static getAllWindows(): BrowserWindow[] {
        return [];
    }

    static getFocusedWindow(): BrowserWindow | null {
        return null;
    }

    static fromWebContents(): BrowserWindow | null {
        return null;
    }

    static fromId(): BrowserWindow | null {
        return null;
    }
}

export const shell = {
    openExternal: noopResolved,
    openPath: (): Promise<string> => Promise.resolve(""),
    showItemInFolder: noop,
    beep: noop,
};

export const dialog = {
    showOpenDialog: () => Promise.resolve({ canceled: true, filePaths: [] as string[] }),
    showSaveDialog: () => Promise.resolve({ canceled: true, filePath: "" }),
    showMessageBox: () => Promise.resolve({ response: 0, checkboxChecked: false }),
    showErrorBox: noop,
};

export const clipboard = {
    readText: (): string => "",
    writeText: noop,
    clear: noop,
};

export const nativeImage = {
    createEmpty: () => ({
        isEmpty: () => true,
    }),
    createFromPath: () => ({
        isEmpty: () => true,
    }),
    createFromBuffer: () => ({
        isEmpty: () => true,
    }),
    createFromDataURL: () => ({
        isEmpty: () => true,
    }),
};

export const nativeTheme = {
    shouldUseDarkColors: false,
    themeSource: "system" as const,
    on: noop,
    once: noop,
    off: noop,
    removeListener: noop,
};

export const screen = {
    getPrimaryDisplay: () => ({
        id: 0,
        bounds: { x: 0, y: 0, width: 0, height: 0 },
    }),
    getAllDisplays: (): unknown[] => [],
    getCursorScreenPoint: () => ({ x: 0, y: 0 }),
    on: noop,
    off: noop,
    removeListener: noop,
};

export const Menu = {
    buildFromTemplate: () => ({}),
    setApplicationMenu: noop,
    getApplicationMenu: (): null => null,
};

export class MenuItem {}
export class Tray {
    destroy(): void {}
    setToolTip(): void {}
    setContextMenu(): void {}
    on(): this {
        return this;
    }
}

export class Notification {
    static isSupported(): boolean {
        return false;
    }

    show(): void {}
    close(): void {}
    on(): this {
        return this;
    }
}

export const globalShortcut = {
    register: noopFalse,
    registerAll: noop,
    isRegistered: noopFalse,
    unregister: noop,
    unregisterAll: noop,
};

export const safeStorage = {
    isEncryptionAvailable: noopFalse,
    encryptString: (plainText: string): Uint8Array => new TextEncoder().encode(plainText),
    decryptString: (encrypted: ArrayBufferView): string => new TextDecoder().decode(encrypted),
};

export const powerMonitor = {
    on: noop,
    once: noop,
    off: noop,
    removeListener: noop,
};

export const net = {
    fetch: (input: RequestInfo | URL, init?: RequestInit): Promise<Response> => globalThis.fetch(input, init),
};

const electronStub = {
    app,
    ipcMain,
    ipcRenderer,
    contextBridge,
    webFrame,
    session,
    protocol,
    webContents,
    BrowserWindow,
    shell,
    dialog,
    clipboard,
    nativeImage,
    nativeTheme,
    screen,
    Menu,
    MenuItem,
    Tray,
    Notification,
    globalShortcut,
    safeStorage,
    powerMonitor,
    net,
};

export default electronStub;
