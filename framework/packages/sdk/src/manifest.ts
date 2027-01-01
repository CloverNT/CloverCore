/**
 * @see https://clovernt.github.io/docs/core/plugins/manifest
 */

export type BuiltinManifestType = "native" | "js" | "mixed";

export type ManifestPlatform = "windows" | "linux" | "macos" | "any";

/** Runtime environments; `"any"` and `"*"` match every mode. */
export type ManifestEnvironments = string | string[];

/** Module format for JavaScript entries, overriding automatic detection. */
export type ManifestModuleFormat = "esm" | "cjs";

/** Default persistent storage backend for `PluginStorage` (defaults to `"sqlite"`). */
export type ManifestStorageBackend = "sqlite" | "json";

/** Advisory load-order hint relative to other plugins (`"normal"` by default). */
export type ManifestRendererLoadStage = "early" | "ready";

/** Configuration for a native plugin's `rendererEntry` library. */
export interface ManifestRendererOptions {
    /** When to load the renderer library: `"early"` (before page scripts) or `"ready"` (first main-world context, default). */
    loadStage?: ManifestRendererLoadStage;
    /** Whether to automatically run `CloverNT::Shim::BindModule` before invoking the entrypoint (default `true`). */
    bindShim?: boolean;
}

/**
 * Advisory load-order hint relative to other plugins (`"normal"` by default).
 *
 * - `"first"`: prefer loading before `"normal"` and `"last"` plugins
 * - `"normal"`: default alphabetical topological order
 * - `"last"`: prefer loading after `"first"` and `"normal"` plugins
 *
 * Explicit `dependencies`, `optionalDependencies`, and `loadBefore` edges always take precedence.
 */
export type ManifestLoadOrder = "first" | "normal" | "last";

/**
 * Maps a plugin name to its version requirement.
 *
 * The major version must match and the actual version must not be lower.
 * `"*"`, an empty string and `null` accept any version.
 */
export type ManifestDependencyMap = Record<string, string | null>;

export interface BaseManifest {
    /** Must match the plugin directory name. */
    name: string;
    /** Builtin type or the id of a loader registered before this plugin loads. */
    type: string;
    /** `major.minor.patch`; suffixes such as `-beta` are rejected. */
    version?: string;
    author?: string;
    description?: string;
    /** Relative path to a PNG, JPEG or WebP image shown in the settings plugin list. */
    logo?: string;
    platform?: ManifestPlatform;
    environments?: ManifestEnvironments;
    /** Passive plugins are skipped during startup and must be loaded explicitly. */
    passive?: boolean;
    /** Default storage backend for `PluginStorage` (`"sqlite"` by default). */
    storage?: ManifestStorageBackend;
    /** Extension data readable through `manifest().extraInfo`; values must be strings. */
    extraInfo?: Record<string, string>;
    dependencies?: ManifestDependencyMap;
    optionalDependencies?: ManifestDependencyMap;
    conflicts?: ManifestDependencyMap;
    loadBefore?: ManifestDependencyMap;
    /** Advisory load-order preference (`"first"`, `"normal"`, or `"last"`). Hard dependency edges always take precedence. */
    loadOrder?: ManifestLoadOrder;
}

/** Manifest loaded by CloverLoader before CloverCore starts. */
export interface RawManifest extends BaseManifest {
    type: "raw";
    /** Entry file CloverLoader loads from the plugin directory. */
    main: string;
}

/** A native plugin must declare at least one of `entry` (main process) or `rendererEntry` (renderer process). */
export type NativeEntryPoints =
    | { entry: string; rendererEntry?: string }
    | { entry?: string; rendererEntry: string };

export type NativeManifest = BaseManifest & NativeEntryPoints & {
    type: "native";
    rendererOptions?: ManifestRendererOptions;
    format?: never;
    preloadEntry?: never;
    plugins?: never;
};

/**
 * A JS plugin must declare **at least one** of `entry`, `preloadEntry` and
 * `rendererEntry`.
 */
export type JsEntryPoints =
    | { entry: string; preloadEntry?: string; rendererEntry?: string }
    | { entry?: string; preloadEntry: string; rendererEntry?: string }
    | { entry?: string; preloadEntry?: string; rendererEntry: string };

export type JsManifest = BaseManifest & JsEntryPoints & {
    type: "js";
    format?: ManifestModuleFormat;
    plugins?: never;
};

export type MixedManifest = BaseManifest & {
    type: "mixed";
    format?: ManifestModuleFormat;
    plugins: [SubPluginManifest, ...SubPluginManifest[]];
    entry?: never;
    preloadEntry?: never;
    rendererEntry?: never;
};

export interface SubPluginManifest {
    /** Unique within the plugin; defaults to `unit<index>`. */
    id?: string;
    /** `"native"`, `"js"` or an external loader id; `"mixed"` and `"raw"` are rejected. */
    type: string;
    /** Relative path to an existing regular file inside the plugin directory. */
    entry?: string;
    preloadEntry?: string;
    rendererEntry?: string;
    rendererOptions?: ManifestRendererOptions;
    format?: ManifestModuleFormat;
    platform?: ManifestPlatform;
    environments?: ManifestEnvironments;
    extraInfo?: Record<string, string>;
}

export type BuiltinManifest = RawManifest | NativeManifest | JsManifest | MixedManifest;
