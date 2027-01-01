#include <CloverNT/API/Storage/SqliteDatabase.hpp>
#include <CloverNT/Core/Storage/DocumentEngine.hpp>
#include <CloverNT/Core/Storage/StorageBackend.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>
#include <CloverNT/Core/Storage/ThreadOwnerGate.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::Storage {
using namespace CloverNT::Storage;
namespace {

    enum class KvValueKind : std::int64_t {
        Null    = 0,
        Bool    = 1,
        Int64   = 2,
        Uint64  = 3,
        Double  = 4,
        String  = 5,
        Bytes   = 6,
        JsonDoc = 7,
    };

    [[nodiscard]] auto ParseDocumentJsonText(const std::string_view text) -> Expected<Reflect::BridgeValue> {
        try {
            const auto parsed = nlohmann::json::parse(text.begin(), text.end());
            return JsonToBridge(parsed);
        } catch (const std::exception& ex) {
            return Unexpected(MakeError(ErrorCategory::Json,
                                        CommonErrorCode::ParseFailed,
                                        std::string("corrupted JSON document in SQLite: ") + ex.what()));
        }
    }

    [[nodiscard]] auto ExtractStringField(const Reflect::BridgeValue& row, const std::string_view col)
            -> std::optional<std::string> {
        const auto* ptr = row.findField(col);
        if (ptr == nullptr) {
            return std::nullopt;
        }
        if (const auto* s = std::get_if<std::string>(&ptr->data)) {
            return *s;
        }
        return std::nullopt;
    }

    [[nodiscard]] auto ExtractIntField(const Reflect::BridgeValue& row, const std::string_view col)
            -> std::optional<std::int64_t> {
        const auto* ptr = row.findField(col);
        if (ptr == nullptr) {
            return std::nullopt;
        }
        if (const auto* i = std::get_if<std::int64_t>(&ptr->data)) {
            return *i;
        }
        return std::nullopt;
    }

} // namespace

class SqliteStorageBackend final : public IStorageBackend, public ISqliteStorageProvider {
public:
    explicit SqliteStorageBackend(std::shared_ptr<SqliteDatabase> db) noexcept : mDb(std::move(db)) {}

    auto initialize() -> Expected<void> {
        std::lock_guard lock(mMutex);
        auto            ddl = mDb->exec(R"SQL(
                CREATE TABLE IF NOT EXISTS _clover_meta (
                    key   TEXT PRIMARY KEY NOT NULL,
                    value TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS _clover_kv (
                    key      TEXT PRIMARY KEY NOT NULL,
                    kind     INTEGER NOT NULL,
                    val_int  INTEGER,
                    val_real REAL,
                    val_text TEXT,
                    val_blob BLOB
                );
                CREATE TABLE IF NOT EXISTS _clover_collections (
                    name          TEXT PRIMARY KEY NOT NULL,
                    table_name    TEXT NOT NULL UNIQUE,
                    created_at_ms INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS _clover_indexes (
                    collection TEXT NOT NULL,
                    field_path TEXT NOT NULL,
                    index_name TEXT NOT NULL UNIQUE,
                    is_unique  INTEGER NOT NULL DEFAULT 0,
                    PRIMARY KEY (collection, field_path)
                );
                INSERT OR IGNORE INTO _clover_meta(key, value) VALUES('schema_version', '1');
            )SQL");
        if (!ddl) {
            return ddl;
        }
        return reloadCollectionCatalogLocked();
    }

    [[nodiscard]] auto backendType() const noexcept -> StorageBackend override {
        return StorageBackend::Sqlite;
    }

    [[nodiscard]] auto filePath() const noexcept -> const std::filesystem::path& override {
        return mDb->filePath();
    }

    [[nodiscard]] bool isOpen() const noexcept override {
        std::lock_guard lock(mMutex);
        return mDb && mDb->isOpen();
    }

    auto close() -> Expected<void> override {
        std::lock_guard lock(mMutex);
        if (!mDb || !mDb->isOpen()) {
            return {};
        }
        (void) mDb->checkpoint();
        return mDb->close();
    }

    auto reload() -> Expected<void> override {
        std::lock_guard lock(mMutex);
        if (!mDb || !mDb->isOpen()) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite storage is closed"));
        }
        return reloadCollectionCatalogLocked();
    }

    auto flush() -> Expected<void> override {
        std::lock_guard lock(mMutex);
        if (!mDb || !mDb->isOpen()) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite storage is closed"));
        }
        return mDb->checkpoint();
    }

    [[nodiscard]] bool hasKv(const std::string_view key) const override {
        std::lock_guard lock(mMutex);
        auto            row = mDb->queryOneRaw("SELECT 1 AS ok FROM _clover_kv WHERE key = ?;", {key});
        return row.has_value() && row->has_value();
    }

    [[nodiscard]] auto kvKeys() const -> std::vector<std::string> override {
        std::lock_guard          lock(mMutex);
        std::vector<std::string> out;
        const auto               rows = mDb->queryRaw("SELECT key FROM _clover_kv ORDER BY key ASC;");
        if (!rows) {
            return out;
        }
        out.reserve(rows->size());
        for (const auto& row: *rows) {
            if (auto k = ExtractStringField(row, "key"); k.has_value()) {
                out.push_back(std::move(*k));
            }
        }
        return out;
    }

    [[nodiscard]] auto getKv(const std::string_view key) const -> std::optional<Reflect::BridgeValue> override {
        std::lock_guard lock(mMutex);
        auto            row = mDb->queryOneRaw("SELECT kind, val_int, val_real, val_text, val_blob, "
                                               "CASE WHEN kind = 7 THEN json(val_blob) ELSE NULL END AS doc_json "
                                               "FROM _clover_kv WHERE key = ?;",
                                               {key});
        if (!row || !row->has_value()) {
            return std::nullopt;
        }
        return decodeKvRow(**row);
    }

    auto setKv(const std::string_view key, const Reflect::BridgeValue& value) -> Expected<void> override {
        if (key.empty()) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "storage key cannot be empty"));
        }
        Reflect::BridgeValue::Object wrapper;
        wrapper.emplace_back("v", value);
        if (auto validated = NormalizeDocumentForWrite(Reflect::BridgeValue{std::move(wrapper)}, "kv"); !validated) {
            return Unexpected(std::move(validated).error());
        }

        std::lock_guard lock(mMutex);
        return mDb->transaction(
                [&]() -> Expected<void> {
                    if (auto written = writeKvEntryLocked(key, value); !written) {
                        return written;
                    }
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
    }

    bool removeKv(const std::string_view key) override {
        std::lock_guard lock(mMutex);
        bool            removed = false;
        const auto      txRes   = mDb->transaction(
                [&]() -> Expected<void> {
                    const auto res = mDb->run("DELETE FROM _clover_kv WHERE key = ?;", {key});
                    if (!res) {
                        return Unexpected(res.error());
                    }
                    if (res->changes <= 0) {
                        return {};
                    }
                    removed = true;
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
        return txRes.has_value() && removed;
    }

    auto clearKv() -> Expected<void> override {
        std::lock_guard lock(mMutex);
        return mDb->transaction(
                [&]() -> Expected<void> {
                    if (auto res = mDb->run("DELETE FROM _clover_kv;"); !res) {
                        return Unexpected(std::move(res).error());
                    }
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
    }

    auto clearAll() -> Expected<void> override {
        std::lock_guard lock(mMutex);
        return mDb->transaction(
                [&]() -> Expected<void> {
                    if (auto kvCleared = mDb->run("DELETE FROM _clover_kv;"); !kvCleared) {
                        return Unexpected(std::move(kvCleared).error());
                    }
                    for (const auto  copyTables = mCollectionTables;
                         const auto& tableName: copyTables | std::views::values) {
                        if (auto dropped = mDb->exec("DROP TABLE IF EXISTS \"" + tableName + "\";"); !dropped) {
                            return dropped;
                        }
                    }
                    if (auto idxCleared = mDb->run("DELETE FROM _clover_indexes;"); !idxCleared) {
                        return Unexpected(std::move(idxCleared).error());
                    }
                    if (auto colCleared = mDb->run("DELETE FROM _clover_collections;"); !colCleared) {
                        return Unexpected(std::move(colCleared).error());
                    }
                    mCollectionTables.clear();
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
    }

    [[nodiscard]] auto listCollections() const -> Expected<std::vector<std::string>> override {
        std::lock_guard          lock(mMutex);
        std::vector<std::string> names;
        names.reserve(mCollectionTables.size());
        for (const auto& name: mCollectionTables | std::views::keys) {
            names.push_back(name);
        }
        return names;
    }

    [[nodiscard]] auto hasCollection(const std::string_view collection) const -> Expected<bool> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        std::lock_guard lock(mMutex);
        return mCollectionTables.contains(collection);
    }

    auto dropCollection(const std::string_view collection) -> Expected<bool> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return false;
        }
        const std::string tableName = it->second;
        auto              txRes     = mDb->transaction(
                [&]() -> Expected<void> {
                    if (auto dropped = mDb->exec("DROP TABLE IF EXISTS \"" + tableName + "\";"); !dropped) {
                        return dropped;
                    }
                    if (auto rmIdx = mDb->run("DELETE FROM _clover_indexes WHERE collection = ?;", {collection});
                        !rmIdx) {
                        return Unexpected(std::move(rmIdx).error());
                    }
                    if (auto rmCol = mDb->run("DELETE FROM _clover_collections WHERE name = ?;", {collection});
                        !rmCol) {
                        return Unexpected(std::move(rmCol).error());
                    }
                    mCollectionTables.erase(std::string{collection});
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return true;
    }

    auto insertDoc(const std::string_view collection, const Reflect::BridgeValue& doc)
            -> Expected<std::string> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        auto norm = NormalizeDocumentForWrite(doc);
        if (!norm) {
            return Unexpected(std::move(norm).error());
        }
        const std::string serialized = BridgeToJson(norm->document).dump();

        std::lock_guard lock(mMutex);
        const bool      hadTable = mCollectionTables.contains(collection);
        auto            txRes    = mDb->transaction(
                [&]() -> Expected<void> {
                    auto tableName = ensureCollectionTableLocked(collection);
                    if (!tableName) {
                        return Unexpected(std::move(tableName).error());
                    }
                    auto res = mDb->run("INSERT INTO \"" + *tableName + "\" (_id, doc) VALUES (?, jsonb(?));",
                                        {norm->id, serialized});
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
        if (!txRes) {
            if (!hadTable) {
                mCollectionTables.erase(std::string{collection});
            }
            return Unexpected(std::move(txRes).error());
        }
        return norm->id;
    }

    auto insertManyDocs(const std::string_view collection, const std::span<const Reflect::BridgeValue> docs)
            -> Expected<std::vector<std::string>> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        std::vector<std::string> ids;
        ids.reserve(docs.size());

        std::lock_guard lock(mMutex);
        auto            txRes = mDb->transaction(
                [&]() -> Expected<void> {
                    auto tableName = ensureCollectionTableLocked(collection);
                    if (!tableName) {
                        return Unexpected(std::move(tableName).error());
                    }
                    const std::string sql = "INSERT INTO \"" + *tableName + "\" (_id, doc) VALUES (?, jsonb(?));";
                    for (const auto& doc: docs) {
                        auto norm = NormalizeDocumentForWrite(doc);
                        if (!norm) {
                            return Unexpected(std::move(norm).error());
                        }
                        const std::string serialized = BridgeToJson(norm->document).dump();
                        auto              ins        = mDb->run(sql, {norm->id, serialized});
                        if (!ins) {
                            return Unexpected(std::move(ins).error());
                        }
                        ids.push_back(std::move(norm->id));
                    }
                    if (!docs.empty()) {
                        return touchUpdatedAtLocked();
                    }
                    return {};
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return ids;
    }

    auto upsertDoc(const std::string_view collection, const Reflect::BridgeValue& doc)
            -> Expected<std::string> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        auto norm = NormalizeDocumentForWrite(doc);
        if (!norm) {
            return Unexpected(std::move(norm).error());
        }
        const std::string serialized = BridgeToJson(norm->document).dump();

        std::lock_guard lock(mMutex);
        const bool      hadTable = mCollectionTables.contains(collection);
        auto            txRes    = mDb->transaction(
                [&]() -> Expected<void> {
                    auto tableName = ensureCollectionTableLocked(collection);
                    if (!tableName) {
                        return Unexpected(std::move(tableName).error());
                    }
                    auto res = mDb->run("INSERT INTO \"" + *tableName +
                                                "\" (_id, doc) VALUES (?, jsonb(?)) "
                                                "ON CONFLICT(_id) DO UPDATE SET doc = excluded.doc;",
                                        {norm->id, serialized});
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
        if (!txRes) {
            if (!hadTable) {
                mCollectionTables.erase(std::string{collection});
            }
            return Unexpected(std::move(txRes).error());
        }
        return norm->id;
    }

    [[nodiscard]] auto findDocById(const std::string_view collection, const std::string_view id) const
            -> Expected<std::optional<Reflect::BridgeValue>> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return std::nullopt;
        }
        auto row = mDb->queryOneRaw("SELECT json(doc) AS doc_json FROM \"" + it->second + "\" WHERE _id = ?;", {id});
        if (!row) {
            return Unexpected(std::move(row).error());
        }
        if (!row->has_value()) {
            return std::nullopt;
        }
        const auto jsonText = ExtractStringField(**row, "doc_json");
        if (!jsonText) {
            return std::nullopt;
        }
        auto parsed = ParseDocumentJsonText(*jsonText);
        if (!parsed) {
            return Unexpected(std::move(parsed).error());
        }
        return std::optional{std::move(*parsed)};
    }

    [[nodiscard]] auto findOneDoc(const std::string_view collection, const Reflect::BridgeValue& filter) const
            -> Expected<std::optional<Reflect::BridgeValue>> override {
        FindOptions opts;
        opts.limit = 1;
        auto rows  = findDocs(collection, filter, opts);
        if (!rows) {
            return Unexpected(std::move(rows).error());
        }
        if (rows->empty()) {
            return std::nullopt;
        }
        return std::optional{std::move((*rows)[0])};
    }

    [[nodiscard]] auto
    findDocs(const std::string_view collection, const Reflect::BridgeValue& filter, const FindOptions& options) const
            -> Expected<std::vector<Reflect::BridgeValue>> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        auto compiled = CompileSqliteFilter(filter);
        if (!compiled) {
            return Unexpected(std::move(compiled).error());
        }
        auto orderSql = CompileSqliteOrderBy(options.sort);
        if (!orderSql) {
            return Unexpected(std::move(orderSql).error());
        }

        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return std::vector<Reflect::BridgeValue>{};
        }

        const bool  canPushLimitToSql = !compiled->requiresPostFilter && options.sort.empty();
        std::string sql = "SELECT json(doc) AS doc_json FROM \"" + it->second + "\" WHERE " + compiled->whereClause +
                          " ORDER BY " + *orderSql;
        auto        bindings = compiled->bindings;
        if (canPushLimitToSql && (options.limit.has_value() || options.offset > 0)) {
            const std::int64_t sqlLimit = options.limit.has_value() ? static_cast<std::int64_t>(*options.limit) : -1;
            sql += " LIMIT ? OFFSET ?";
            bindings.emplace_back(sqlLimit);
            bindings.emplace_back(static_cast<std::int64_t>(options.offset));
        }
        sql.push_back(';');

        auto rows = mDb->queryRaw(sql, SqlParams{std::move(bindings)});
        if (!rows) {
            return Unexpected(std::move(rows).error());
        }

        std::vector<Reflect::BridgeValue> docs;
        docs.reserve(rows->size());
        for (const auto& row: *rows) {
            const auto jsonText = ExtractStringField(row, "doc_json");
            if (!jsonText) {
                continue;
            }
            auto parsed = ParseDocumentJsonText(*jsonText);
            if (!parsed) {
                return Unexpected(std::move(parsed).error());
            }
            if (compiled->requiresPostFilter) {
                auto matched = MatchesFilter(*parsed, filter);
                if (!matched) {
                    return Unexpected(std::move(matched).error());
                }
                if (!*matched) {
                    continue;
                }
            }
            docs.push_back(std::move(*parsed));
        }

        if (canPushLimitToSql) {
            return docs;
        }
        return SortAndSliceDocuments(std::move(docs), options);
    }

    [[nodiscard]] auto countDocs(const std::string_view collection, const Reflect::BridgeValue& filter) const
            -> Expected<std::uint64_t> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        auto compiled = CompileSqliteFilter(filter);
        if (!compiled) {
            return Unexpected(std::move(compiled).error());
        }

        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return std::uint64_t{0};
        }
        if (!compiled->requiresPostFilter) {
            const std::string sql =
                    "SELECT COUNT(*) AS cnt FROM \"" + it->second + "\" WHERE " + compiled->whereClause + ";";
            auto row = mDb->queryOneRaw(sql, SqlParams{std::move(compiled->bindings)});
            if (!row) {
                return Unexpected(std::move(row).error());
            }
            if (!row->has_value()) {
                return std::uint64_t{0};
            }
            return static_cast<std::uint64_t>(std::max<std::int64_t>(0, ExtractIntField(**row, "cnt").value_or(0)));
        }
        auto docs = findDocs(collection, filter, {});
        if (!docs) {
            return Unexpected(std::move(docs).error());
        }
        return docs->size();
    }

    [[nodiscard]] auto existsDoc(const std::string_view collection, const Reflect::BridgeValue& filter) const
            -> Expected<bool> override {
        auto found = findOneDoc(collection, filter);
        if (!found) {
            return Unexpected(std::move(found).error());
        }
        return found->has_value();
    }

    auto updateDocById(const std::string_view collection, const std::string_view id, const Reflect::BridgeValue& patch)
            -> Expected<bool> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return false;
        }
        const std::string tableName = it->second;
        bool              found     = false;
        auto              txRes     = mDb->transaction(
                [&]() -> Expected<void> {
                    auto existing = findDocById(collection, id);
                    if (!existing) {
                        return Unexpected(std::move(existing).error());
                    }
                    if (!existing->has_value()) {
                        return {};
                    }
                    found         = true;
                    bool modified = false;
                    auto updated  = ApplyPatchToDocument(**existing, id, patch, modified);
                    if (!updated) {
                        return Unexpected(std::move(updated).error());
                    }
                    if (modified) {
                        const std::string serialized = BridgeToJson(*updated).dump();
                        auto res = mDb->run("UPDATE \"" + tableName + "\" SET doc = jsonb(?) WHERE _id = ?;",
                                            {serialized, id});
                        if (!res) {
                            return Unexpected(std::move(res).error());
                        }
                        return touchUpdatedAtLocked();
                    }
                    return {};
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return found;
    }

    auto updateOneDoc(const std::string_view      collection,
                      const Reflect::BridgeValue& filter,
                      const Reflect::BridgeValue& patch) -> Expected<UpdateResult> override {
        return updateMatchingLocked(collection, filter, patch, /*singleOnly=*/true);
    }

    auto updateManyDocs(const std::string_view      collection,
                        const Reflect::BridgeValue& filter,
                        const Reflect::BridgeValue& patch) -> Expected<UpdateResult> override {
        return updateMatchingLocked(collection, filter, patch, /*singleOnly=*/false);
    }

    auto replaceDocById(const std::string_view collection, const std::string_view id, const Reflect::BridgeValue& doc)
            -> Expected<bool> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        auto norm = NormalizeDocumentForWrite(doc, id);
        if (!norm) {
            return Unexpected(std::move(norm).error());
        }
        const std::string serialized = BridgeToJson(norm->document).dump();

        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return false;
        }
        const std::string tableName = it->second;
        bool              replaced  = false;
        auto              txRes     = mDb->transaction(
                [&]() -> Expected<void> {
                    auto res = mDb->run("UPDATE \"" + tableName + "\" SET doc = jsonb(?) WHERE _id = ?;",
                                        {serialized, id});
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    if (res->changes <= 0) {
                        return {};
                    }
                    replaced = true;
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return replaced;
    }

    auto deleteDocById(const std::string_view collection, const std::string_view id) -> Expected<bool> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return false;
        }
        const std::string tableName = it->second;
        bool              deleted   = false;
        auto              txRes     = mDb->transaction(
                [&]() -> Expected<void> {
                    auto res = mDb->run("DELETE FROM \"" + tableName + "\" WHERE _id = ?;", {id});
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    if (res->changes <= 0) {
                        return {};
                    }
                    deleted = true;
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return deleted;
    }

    auto deleteOneDoc(const std::string_view collection, const Reflect::BridgeValue& filter)
            -> Expected<bool> override {
        auto removed = deleteMatchingLocked(collection, filter, /*singleOnly=*/true);
        if (!removed) {
            return Unexpected(std::move(removed).error());
        }
        return *removed > 0;
    }

    auto deleteManyDocs(const std::string_view collection, const Reflect::BridgeValue& filter)
            -> Expected<std::uint64_t> override {
        return deleteMatchingLocked(collection, filter, /*singleOnly=*/false);
    }

    auto clearCollection(const std::string_view collection) -> Expected<void> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return valid;
        }
        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return {};
        }
        const std::string tableName = it->second;
        return mDb->transaction(
                [&]() -> Expected<void> {
                    auto res = mDb->run("DELETE FROM \"" + tableName + "\";");
                    if (!res) {
                        return Unexpected(std::move(res).error());
                    }
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
    }

    auto ensureIndex(const std::string_view collection, const std::string_view field, const IndexOptions& options)
            -> Expected<void> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return valid;
        }
        auto pathLit = MakeSqliteJsonPathLiteral(field);
        if (!pathLit) {
            return Unexpected(std::move(pathLit).error());
        }
        const std::string idxName = MakePhysicalIndexName(collection, field);

        std::lock_guard lock(mMutex);
        return mDb->transaction(
                [&]() -> Expected<void> {
                    auto tableName = ensureCollectionTableLocked(collection);
                    if (!tableName) {
                        return Unexpected(std::move(tableName).error());
                    }
                    if (auto dropOld = mDb->exec("DROP INDEX IF EXISTS \"" + idxName + "\";"); !dropOld) {
                        return dropOld;
                    }
                    const std::string expr =
                            field == "_id" ? std::string{"\"_id\""} : std::format("json_extract(doc, {})", *pathLit);
                    const std::string createSql = std::format("CREATE {}INDEX \"{}\" ON \"{}\" ({});",
                                                              options.unique ? "UNIQUE " : "",
                                                              idxName,
                                                              *tableName,
                                                              expr);
                    if (auto created = mDb->exec(createSql); !created) {
                        return created;
                    }
                    auto rec = mDb->run("INSERT INTO _clover_indexes(collection, field_path, index_name, is_unique) "
                                        "VALUES(?, ?, ?, ?) "
                                        "ON CONFLICT(collection, field_path) DO UPDATE SET "
                                        "index_name = excluded.index_name, is_unique = excluded.is_unique;",
                                        {collection, field, idxName, options.unique ? 1 : 0});
                    if (!rec) {
                        return Unexpected(std::move(rec).error());
                    }
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
    }

    auto dropIndex(const std::string_view collection, const std::string_view field) -> Expected<bool> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        if (auto validField = ValidateFieldPath(field); !validField) {
            return Unexpected(std::move(validField).error());
        }

        std::lock_guard lock(mMutex);
        auto            existing = mDb->queryOneRaw(
                "SELECT index_name FROM _clover_indexes WHERE collection = ? AND field_path = ?;", {collection, field});
        if (!existing) {
            return Unexpected(std::move(existing).error());
        }
        if (!existing->has_value()) {
            return false;
        }
        const auto idxName =
                ExtractStringField(**existing, "index_name").value_or(MakePhysicalIndexName(collection, field));
        auto txRes = mDb->transaction(
                [&]() -> Expected<void> {
                    if (auto dropped = mDb->exec("DROP INDEX IF EXISTS \"" + idxName + "\";"); !dropped) {
                        return dropped;
                    }
                    if (auto del = mDb->run("DELETE FROM _clover_indexes WHERE collection = ? AND field_path = ?;",
                                            {collection, field});
                        !del) {
                        return Unexpected(std::move(del).error());
                    }
                    return touchUpdatedAtLocked();
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return true;
    }

    [[nodiscard]] auto listIndexes(const std::string_view collection) const
            -> Expected<std::vector<IndexInfo>> override {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        std::lock_guard lock(mMutex);
        auto            rows = mDb->queryRaw("SELECT index_name, field_path, is_unique FROM _clover_indexes "
                                             "WHERE collection = ? ORDER BY field_path ASC;",
                                             {collection});
        if (!rows) {
            return Unexpected(std::move(rows).error());
        }
        std::vector<IndexInfo> out;
        out.reserve(rows->size());
        for (const auto& row: *rows) {
            IndexInfo info;
            info.name   = ExtractStringField(row, "index_name").value_or("");
            info.field  = ExtractStringField(row, "field_path").value_or("");
            info.unique = ExtractIntField(row, "is_unique").value_or(0) != 0;
            if (!info.field.empty()) {
                out.push_back(std::move(info));
            }
        }
        return out;
    }

    auto transaction(const std::function<Expected<void>()>& fn, const TransactionMode mode) -> Expected<void> override {
        std::lock_guard lock(mMutex);
        return mDb->transaction(fn, mode);
    }

    [[nodiscard]] auto sqliteDatabase() -> Expected<std::shared_ptr<SqliteDatabase>> override {
        std::lock_guard lock(mMutex);
        if (!mDb || !mDb->isOpen()) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite storage is closed"));
        }
        return mDb;
    }

    [[nodiscard]] auto exportSnapshot() -> Expected<StorageSnapshot> override {
        std::lock_guard lock(mMutex);
        StorageSnapshot snap;

        if (auto metaRow = mDb->queryOneRaw("SELECT value FROM _clover_meta WHERE key = 'updated_at_ms';");
            metaRow && metaRow->has_value()) {
            if (const auto text = ExtractStringField(**metaRow, "value"); text.has_value()) {
                try {
                    snap.updatedAtMs = std::stoll(*text);
                } catch (...) {
                    snap.updatedAtMs = 0;
                }
            }
        }

        auto kvRows = mDb->queryRaw("SELECT key, kind, val_int, val_real, val_text, val_blob, "
                                    "CASE WHEN kind = 7 THEN json(val_blob) ELSE NULL END AS doc_json "
                                    "FROM _clover_kv ORDER BY key ASC;");
        if (!kvRows) {
            return Unexpected(std::move(kvRows).error());
        }
        for (const auto& row: *kvRows) {
            auto key = ExtractStringField(row, "key");
            if (!key) {
                continue;
            }
            if (auto val = decodeKvRow(row); val.has_value()) {
                snap.kv.insert_or_assign(std::move(*key), std::move(*val));
            }
        }

        for (const auto& [colName, tableName]: mCollectionTables) {
            CollectionSnapshot colSnap;
            auto               idxs = listIndexes(colName);
            if (!idxs) {
                return Unexpected(std::move(idxs).error());
            }
            colSnap.indexes = std::move(*idxs);

            auto docRows = mDb->queryRaw("SELECT json(doc) AS doc_json FROM \"" + tableName + "\" ORDER BY rowid ASC;");
            if (!docRows) {
                return Unexpected(std::move(docRows).error());
            }
            colSnap.documents.reserve(docRows->size());
            for (const auto& row: *docRows) {
                const auto jsonText = ExtractStringField(row, "doc_json");
                if (!jsonText) {
                    continue;
                }
                auto parsed = ParseDocumentJsonText(*jsonText);
                if (!parsed) {
                    return Unexpected(std::move(parsed).error());
                }
                colSnap.documents.push_back(std::move(*parsed));
            }
            snap.collections.insert_or_assign(colName, std::move(colSnap));
        }
        return snap;
    }

    auto importSnapshot(const StorageSnapshot& snap) -> Expected<void> override {
        std::lock_guard lock(mMutex);
        return mDb->transaction(
                [&]() -> Expected<void> {
                    if (auto cleared = clearAll(); !cleared) {
                        return cleared;
                    }
                    for (const auto& [k, v]: snap.kv) {
                        if (auto w = writeKvEntryLocked(k, v); !w) {
                            return w;
                        }
                    }
                    for (const auto& [colName, colSnap]: snap.collections) {
                        auto tableName = ensureCollectionTableLocked(colName);
                        if (!tableName) {
                            return Unexpected(std::move(tableName).error());
                        }
                        const std::string insertSql =
                                "INSERT INTO \"" + *tableName + "\" (_id, doc) VALUES (?, jsonb(?));";
                        for (const auto& doc: colSnap.documents) {
                            auto norm = NormalizeDocumentForWrite(doc);
                            if (!norm) {
                                return Unexpected(std::move(norm).error());
                            }
                            const std::string serialized = BridgeToJson(norm->document).dump();
                            if (auto ins = mDb->run(insertSql, {norm->id, serialized}); !ins) {
                                return Unexpected(std::move(ins).error());
                            }
                        }
                        for (const auto& idx: colSnap.indexes) {
                            if (auto ens = ensureIndex(colName, idx.field, IndexOptions{.unique = idx.unique}); !ens) {
                                return ens;
                            }
                        }
                    }
                    const std::int64_t ts = snap.updatedAtMs > 0 ? snap.updatedAtMs : NowUnixMs();
                    return setUpdatedAtLocked(ts);
                },
                TransactionMode::Immediate);
    }

private:
    auto reloadCollectionCatalogLocked() -> Expected<void> {
        auto rows = mDb->queryRaw("SELECT name, table_name FROM _clover_collections;");
        if (!rows) {
            return Unexpected(std::move(rows).error());
        }
        mCollectionTables.clear();
        for (const auto& row: *rows) {
            auto name      = ExtractStringField(row, "name");
            auto tableName = ExtractStringField(row, "table_name");
            if (name && tableName) {
                mCollectionTables.insert_or_assign(std::move(*name), std::move(*tableName));
            }
        }
        return {};
    }

    auto ensureCollectionTableLocked(const std::string_view collection) -> Expected<std::string> {
        if (const auto it = mCollectionTables.find(collection); it != mCollectionTables.end()) {
            return it->second;
        }
        std::string       tableName = MakePhysicalTableName(collection);
        const std::string createSql =
                "CREATE TABLE IF NOT EXISTS \"" + tableName + "\" (_id TEXT PRIMARY KEY NOT NULL, doc BLOB NOT NULL);";
        if (auto created = mDb->exec(createSql); !created) {
            return Unexpected(std::move(created).error());
        }
        if (auto rec = mDb->run(
                    "INSERT OR IGNORE INTO _clover_collections(name, table_name, created_at_ms) VALUES(?, ?, ?);",
                    {collection, tableName, NowUnixMs()});
            !rec) {
            return Unexpected(std::move(rec).error());
        }
        mCollectionTables.insert_or_assign(std::string{collection}, tableName);
        return tableName;
    }

    auto setUpdatedAtLocked(const std::int64_t tsMs) -> Expected<void> {
        auto res = mDb->run("INSERT INTO _clover_meta(key, value) VALUES('updated_at_ms', ?) "
                            "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
                            {std::to_string(tsMs)});
        if (!res) {
            return Unexpected(std::move(res).error());
        }
        return {};
    }

    auto touchUpdatedAtLocked() -> Expected<void> {
        return setUpdatedAtLocked(NowUnixMs());
    }

    auto writeKvEntryLocked(const std::string_view key, const Reflect::BridgeValue& value) -> Expected<void> {
        static constexpr std::string_view kUpsertNormalSql =
                "INSERT INTO _clover_kv(key, kind, val_int, val_real, val_text, val_blob) "
                "VALUES(?, ?, ?, ?, ?, ?) "
                "ON CONFLICT(key) DO UPDATE SET "
                "kind = excluded.kind, val_int = excluded.val_int, val_real = excluded.val_real, "
                "val_text = excluded.val_text, val_blob = excluded.val_blob;";

        static constexpr std::string_view kUpsertJsonbSql =
                "INSERT INTO _clover_kv(key, kind, val_int, val_real, val_text, val_blob) "
                "VALUES(?, 7, NULL, NULL, NULL, jsonb(?)) "
                "ON CONFLICT(key) DO UPDATE SET "
                "kind = 7, val_int = NULL, val_real = NULL, val_text = NULL, val_blob = excluded.val_blob;";

        return std::visit(
                [&]<class Alt>(const Alt& alt) -> Expected<void> {
                    if constexpr (std::same_as<Alt, std::nullptr_t>) {
                        auto r = mDb->run(kUpsertNormalSql,
                                          {key,
                                           static_cast<std::int64_t>(KvValueKind::Null),
                                           nullptr,
                                           nullptr,
                                           nullptr,
                                           nullptr});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, bool>) {
                        auto r = mDb->run(kUpsertNormalSql,
                                          {key,
                                           static_cast<std::int64_t>(KvValueKind::Bool),
                                           static_cast<std::int64_t>(alt ? 1 : 0),
                                           nullptr,
                                           nullptr,
                                           nullptr});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, std::int64_t>) {
                        auto r = mDb->run(
                                kUpsertNormalSql,
                                {key, static_cast<std::int64_t>(KvValueKind::Int64), alt, nullptr, nullptr, nullptr});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, std::uint64_t>) {
                        auto r = mDb->run(kUpsertNormalSql,
                                          {key,
                                           static_cast<std::int64_t>(KvValueKind::Uint64),
                                           static_cast<std::int64_t>(alt),
                                           nullptr,
                                           nullptr,
                                           nullptr});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, double>) {
                        auto r = mDb->run(
                                kUpsertNormalSql,
                                {key, static_cast<std::int64_t>(KvValueKind::Double), nullptr, alt, nullptr, nullptr});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, std::string>) {
                        auto r = mDb->run(
                                kUpsertNormalSql,
                                {key, static_cast<std::int64_t>(KvValueKind::String), nullptr, nullptr, alt, nullptr});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                        auto r = mDb->run(
                                kUpsertNormalSql,
                                {key, static_cast<std::int64_t>(KvValueKind::Bytes), nullptr, nullptr, nullptr, alt});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                        const auto sp = alt.buffer.alive() ? alt.buffer.u8Span() : std::span<const std::uint8_t>{};
                        auto       r  = mDb->run(
                                kUpsertNormalSql,
                                {key, static_cast<std::int64_t>(KvValueKind::Bytes), nullptr, nullptr, nullptr, sp});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array> ||
                                         std::same_as<Alt, Reflect::BridgeValue::Object>) {
                        const std::string jsonStr = BridgeToJson(value).dump();
                        auto              r       = mDb->run(kUpsertJsonbSql, {key, jsonStr});
                        if (!r) {
                            return Unexpected(std::move(r).error());
                        }
                        return {};
                    } else {
                        return Unexpected(MakeError(
                                ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "unsupported KV value kind"));
                    }
                },
                value.data);
    }

    [[nodiscard]] static auto decodeKvRow(const Reflect::BridgeValue& row) -> std::optional<Reflect::BridgeValue> {
        const auto kindVal = ExtractIntField(row, "kind");
        if (!kindVal) {
            return std::nullopt;
        }
        switch (static_cast<KvValueKind>(*kindVal)) {
        case KvValueKind::Null:
            return Reflect::BridgeValue{nullptr};
        case KvValueKind::Bool:
            return Reflect::BridgeValue{ExtractIntField(row, "val_int").value_or(0) != 0};
        case KvValueKind::Int64:
            return Reflect::BridgeValue{ExtractIntField(row, "val_int").value_or(0)};
        case KvValueKind::Uint64:
            return Reflect::BridgeValue{static_cast<std::uint64_t>(ExtractIntField(row, "val_int").value_or(0))};
        case KvValueKind::Double: {
            if (const auto* ptr = row.findField("val_real"); ptr != nullptr) {
                if (const auto* d = std::get_if<double>(&ptr->data)) {
                    return Reflect::BridgeValue{*d};
                }
                if (const auto* i = std::get_if<std::int64_t>(&ptr->data)) {
                    return Reflect::BridgeValue{static_cast<double>(*i)};
                }
            }
            return Reflect::BridgeValue{0.0};
        }
        case KvValueKind::String:
            return Reflect::BridgeValue{ExtractStringField(row, "val_text").value_or("")};
        case KvValueKind::Bytes: {
            if (const auto* ptr = row.findField("val_blob"); ptr != nullptr) {
                if (const auto* b = std::get_if<Reflect::BridgeValue::Bytes>(&ptr->data)) {
                    return Reflect::BridgeValue{*b};
                }
            }
            return Reflect::BridgeValue{Reflect::BridgeValue::Bytes{}};
        }
        case KvValueKind::JsonDoc: {
            if (const auto jsonText = ExtractStringField(row, "doc_json"); jsonText.has_value()) {
                if (auto parsed = ParseDocumentJsonText(*jsonText); parsed) {
                    return std::move(*parsed);
                }
            }
            return std::nullopt;
        }
        }
        return std::nullopt;
    }

    auto updateMatchingLocked(const std::string_view      collection,
                              const Reflect::BridgeValue& filter,
                              const Reflect::BridgeValue& patch,
                              const bool                  singleOnly) -> Expected<UpdateResult> {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        if (auto validFilter = ValidateFilter(filter); !validFilter) {
            return Unexpected(std::move(validFilter).error());
        }

        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return UpdateResult{};
        }
        const std::string tableName = it->second;

        UpdateResult result{};
        auto         txRes = mDb->transaction(
                [&]() -> Expected<void> {
                    FindOptions opts;
                    if (singleOnly) {
                        opts.limit = 1;
                    }
                    auto candidates = findDocs(collection, filter, opts);
                    if (!candidates) {
                        return Unexpected(std::move(candidates).error());
                    }
                    const std::string updateSql   = "UPDATE \"" + tableName + "\" SET doc = jsonb(?) WHERE _id = ?;";
                    bool              anyModified = false;
                    for (const auto& doc: *candidates) {
                        const auto id = ExtractDocumentId(doc);
                        if (!id) {
                            continue;
                        }
                        ++result.matchedCount;
                        bool modified = false;
                        auto updated  = ApplyPatchToDocument(doc, *id, patch, modified);
                        if (!updated) {
                            return Unexpected(std::move(updated).error());
                        }
                        if (modified) {
                            const std::string serialized = BridgeToJson(*updated).dump();
                            auto              upd        = mDb->run(updateSql, {serialized, *id});
                            if (!upd) {
                                return Unexpected(std::move(upd).error());
                            }
                            ++result.modifiedCount;
                            anyModified = true;
                        }
                    }
                    if (anyModified) {
                        return touchUpdatedAtLocked();
                    }
                    return {};
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return result;
    }

    auto deleteMatchingLocked(const std::string_view      collection,
                              const Reflect::BridgeValue& filter,
                              const bool                  singleOnly) -> Expected<std::uint64_t> {
        if (auto valid = ValidateCollectionName(collection); !valid) {
            return Unexpected(std::move(valid).error());
        }
        auto compiled = CompileSqliteFilter(filter);
        if (!compiled) {
            return Unexpected(std::move(compiled).error());
        }

        std::lock_guard lock(mMutex);
        const auto      it = mCollectionTables.find(collection);
        if (it == mCollectionTables.end()) {
            return std::uint64_t{0};
        }
        const std::string tableName = it->second;

        if (!singleOnly && !compiled->requiresPostFilter) {
            const std::string sql = "DELETE FROM \"" + tableName + "\" WHERE " + compiled->whereClause + ";";
            auto              res = mDb->run(sql, SqlParams{std::move(compiled->bindings)});
            if (!res) {
                return Unexpected(std::move(res).error());
            }
            if (res->changes > 0) {
                if (auto touched = touchUpdatedAtLocked(); !touched) {
                    return Unexpected(std::move(touched).error());
                }
            }
            return static_cast<std::uint64_t>(std::max<std::int64_t>(0, res->changes));
        }

        std::uint64_t removedCount = 0;
        auto          txRes        = mDb->transaction(
                [&]() -> Expected<void> {
                    FindOptions opts;
                    if (singleOnly) {
                        opts.limit = 1;
                    }
                    auto candidates = findDocs(collection, filter, opts);
                    if (!candidates) {
                        return Unexpected(std::move(candidates).error());
                    }
                    const std::string delSql = "DELETE FROM \"" + tableName + "\" WHERE _id = ?;";
                    for (const auto& doc: *candidates) {
                        const auto id = ExtractDocumentId(doc);
                        if (!id) {
                            continue;
                        }
                        auto del = mDb->run(delSql, {*id});
                        if (!del) {
                            return Unexpected(std::move(del).error());
                        }
                        if (del->changes > 0) {
                            ++removedCount;
                        }
                    }
                    if (removedCount > 0) {
                        return touchUpdatedAtLocked();
                    }
                    return {};
                },
                TransactionMode::Immediate);
        if (!txRes) {
            return Unexpected(std::move(txRes).error());
        }
        return removedCount;
    }

    std::shared_ptr<SqliteDatabase>                 mDb;
    mutable ThreadOwnerGate                         mMutex;
    std::map<std::string, std::string, std::less<>> mCollectionTables;
};

auto CreateSqliteStorageBackend(const std::filesystem::path& filePath) -> Expected<std::unique_ptr<IStorageBackend>> {
    auto db = SqliteDatabase::open(filePath, /*readOnly=*/false);
    if (!db) {
        return Unexpected(std::move(db).error());
    }
    auto backend = std::make_unique<SqliteStorageBackend>(std::move(*db));
    if (auto init = backend->initialize(); !init) {
        (void) backend->close();
        return Unexpected(std::move(init).error());
    }
    return backend;
}

} // namespace CloverNT::Core::Storage
