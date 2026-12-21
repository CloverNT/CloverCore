import type {
    PluginConfig,
    PluginStorage,
    SqliteDatabase,
    SqliteRunResult,
    StorageCollection,
    StorageFindOptions,
    StorageIndexInfo,
    StorageIndexOptions,
    StorageOpenOptions,
    StorageSortField,
    StorageUpdateResult,
} from "../../clovernt.gen";
import type {
    SqliteOpenOptions,
    SqliteTransactionMode,
    SqlParam,
    SqlParams,
    StorageBackendType,
    StorageDocument,
    StorageFieldOps,
    StorageFilter,
    StorageInsertInput,
    StorageOperatorPatch,
    StoragePatch,
    StorageSetFields,
    TypedPluginConfig,
    TypedPluginStorage,
    TypedSqliteDatabase,
    TypedStorageCollection,
    TypedStorageFindOptions,
    TypedStorageSortField,
} from "../plugin";
import type { MainCloverApi } from "../runtime";
import { clovernt } from "../runtime";

export type {
    PluginConfig,
    PluginStorage,
    SqliteDatabase,
    SqliteOpenOptions,
    SqliteRunResult,
    SqliteTransactionMode,
    SqlParam,
    SqlParams,
    StorageBackendType,
    StorageCollection,
    StorageDocument,
    StorageFieldOps,
    StorageFilter,
    StorageFindOptions,
    StorageIndexInfo,
    StorageIndexOptions,
    StorageInsertInput,
    StorageOpenOptions,
    StorageOperatorPatch,
    StoragePatch,
    StorageSetFields,
    StorageSortField,
    StorageUpdateResult,
    TypedPluginConfig,
    TypedPluginStorage,
    TypedSqliteDatabase,
    TypedStorageCollection,
    TypedStorageFindOptions,
    TypedStorageSortField,
};

export const storage: MainCloverApi["storage"] = (
    pluginNameOrOptions?: string | StorageOpenOptions,
    options?: StorageOpenOptions,
): TypedPluginStorage => {
    if (typeof pluginNameOrOptions === "string") {
        return options === undefined
            ? clovernt.storage(pluginNameOrOptions)
            : clovernt.storage(pluginNameOrOptions, options);
    }
    if (pluginNameOrOptions !== undefined) {
        return clovernt.storage(pluginNameOrOptions);
    }
    return clovernt.storage();
};

export const sqlite: MainCloverApi["sqlite"] = (
    filename?: string,
    options?: boolean | SqliteOpenOptions,
): TypedSqliteDatabase => {
    if (filename === undefined) {
        return clovernt.sqlite();
    }
    if (options === undefined) {
        return clovernt.sqlite(filename);
    }
    return clovernt.sqlite(filename, options);
};

export const config: MainCloverApi["config"] = (
    pluginNameOrDefaults?: string | Record<string, unknown>,
    defaults?: Record<string, unknown>,
) => {
    if (typeof pluginNameOrDefaults === "string") {
        return clovernt.config(pluginNameOrDefaults, defaults);
    }
    if (pluginNameOrDefaults !== undefined) {
        return clovernt.config(pluginNameOrDefaults);
    }
    return clovernt.config();
};

const storageApi = { storage, sqlite, config };
export default storageApi;
