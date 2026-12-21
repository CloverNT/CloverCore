#include <CloverNT/API/Storage/SqliteDatabase.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <sqlite3.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Storage {

namespace {

    [[nodiscard]] auto makeSqliteError(sqlite3* const         db,
                                       const int              rc,
                                       const std::string_view context,
                                       const CommonErrorCode fallbackCode = CommonErrorCode::OperationFailed) -> Error {
        CommonErrorCode code = fallbackCode;
        const int       base = rc & 0xFF;
        if (base == SQLITE_CONSTRAINT) {
            code = CommonErrorCode::AlreadyExists;
        } else if (base == SQLITE_NOTFOUND || base == SQLITE_CANTOPEN) {
            code = CommonErrorCode::NotFound;
        } else if (base == SQLITE_MISUSE || base == SQLITE_RANGE) {
            code = CommonErrorCode::InvalidArgument;
        } else if (base == SQLITE_BUSY || base == SQLITE_LOCKED) {
            code = CommonErrorCode::Timeout;
        }
        const char* errmsg = db != nullptr ? sqlite3_errmsg(db) : sqlite3_errstr(rc);
        std::string full{context};
        if (!full.empty()) {
            full += ": ";
        }
        full += errmsg != nullptr ? errmsg : "sqlite error";
        return makeError(ErrorCategory::Storage, code, full, rc);
    }

    class StmtResetGuard {
    public:
        StmtResetGuard(sqlite3_stmt* const stmt, const bool finalizeOnExit) noexcept
            : mStmt(stmt), mFinalize(finalizeOnExit) {}
        StmtResetGuard(const StmtResetGuard&)            = delete;
        StmtResetGuard& operator=(const StmtResetGuard&) = delete;

        ~StmtResetGuard() {
            if (mStmt == nullptr) {
                return;
            }
            if (mFinalize) {
                sqlite3_finalize(mStmt);
            } else {
                sqlite3_reset(mStmt);
                sqlite3_clear_bindings(mStmt);
            }
        }

    private:
        sqlite3_stmt* mStmt{};
        bool          mFinalize{false};
    };

    [[nodiscard]] auto
    bindSingleValue(sqlite3* const db, sqlite3_stmt* const stmt, const int index, const SqlValue& val)
            -> Expected<void> {
        const int rc = std::visit(
                [&]<class Alt>(const Alt& alt) -> int {
                    if constexpr (std::same_as<Alt, std::nullptr_t>) {
                        return sqlite3_bind_null(stmt, index);
                    } else if constexpr (std::same_as<Alt, bool>) {
                        return sqlite3_bind_int(stmt, index, alt ? 1 : 0);
                    } else if constexpr (std::same_as<Alt, std::int64_t>) {
                        return sqlite3_bind_int64(stmt, index, static_cast<sqlite3_int64>(alt));
                    } else if constexpr (std::same_as<Alt, double>) {
                        return sqlite3_bind_double(stmt, index, alt);
                    } else if constexpr (std::same_as<Alt, std::string>) {
                        return sqlite3_bind_text64(stmt, index, alt.data(), alt.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
                    } else if constexpr (std::same_as<Alt, SqlValue::Bytes>) {
                        static constexpr std::uint8_t kEmptyByte = 0;
                        const void* ptr = alt.empty() ? static_cast<const void*>(&kEmptyByte) : alt.data();
                        return sqlite3_bind_blob64(stmt, index, ptr, alt.size(), SQLITE_TRANSIENT);
                    } else {
                        return SQLITE_MISUSE;
                    }
                },
                val.data);
        if (rc != SQLITE_OK) {
            return unexpected(makeSqliteError(db, rc, "failed to bind SQL parameter #" + std::to_string(index)));
        }
        return {};
    }

    [[nodiscard]] auto bindAllParams(sqlite3* const db, sqlite3_stmt* const stmt, const SqlParams& params)
            -> Expected<void> {
        if (std::holds_alternative<std::monostate>(params.data)) {
            return {};
        }
        if (const auto* pos = std::get_if<SqlPositionalParams>(&params.data)) {
            for (std::size_t i = 0; i < pos->size(); ++i) {
                if (auto res = bindSingleValue(db, stmt, static_cast<int>(i + 1), (*pos)[i]); !res) {
                    return res;
                }
            }
            return {};
        }
        if (const auto* named = std::get_if<SqlNamedParams>(&params.data)) {
            for (const auto& [rawName, val]: *named) {
                int idx = 0;
                if (!rawName.empty() && (rawName[0] == ':' || rawName[0] == '@' || rawName[0] == '$')) {
                    idx = sqlite3_bind_parameter_index(stmt, rawName.c_str());
                } else {
                    const std::string colonName = ":" + rawName;
                    idx                         = sqlite3_bind_parameter_index(stmt, colonName.c_str());
                    if (idx == 0) {
                        const std::string atName = "@" + rawName;
                        idx                      = sqlite3_bind_parameter_index(stmt, atName.c_str());
                    }
                    if (idx == 0) {
                        const std::string dollarName = "$" + rawName;
                        idx                          = sqlite3_bind_parameter_index(stmt, dollarName.c_str());
                    }
                }
                if (idx == 0) {
                    return unexpected(makeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "unknown named SQL parameter '" + rawName + "'"));
                }
                if (auto res = bindSingleValue(db, stmt, idx, val); !res) {
                    return res;
                }
            }
        }
        return {};
    }

    [[nodiscard]] auto readRowAsBridgeObject(sqlite3_stmt* const stmt) -> Reflect::BridgeValue {
        const int                    colCount = sqlite3_column_count(stmt);
        Reflect::BridgeValue::Object row;
        row.reserve(static_cast<std::size_t>(std::max(0, colCount)));
        for (int col = 0; col < colCount; ++col) {
            const char*          rawName = sqlite3_column_name(stmt, col);
            std::string          colName = rawName != nullptr ? std::string{rawName} : std::format("column_{}", col);
            const int            colType = sqlite3_column_type(stmt, col);
            Reflect::BridgeValue val{nullptr};
            switch (colType) {
            case SQLITE_INTEGER:
                val = Reflect::BridgeValue{(sqlite3_column_int64(stmt, col))};
                break;
            case SQLITE_FLOAT:
                val = Reflect::BridgeValue{sqlite3_column_double(stmt, col)};
                break;
            case SQLITE_TEXT: {
                const auto* textPtr = reinterpret_cast<const char*>(sqlite3_column_text(stmt, col));
                const int   byteLen = sqlite3_column_bytes(stmt, col);
                val = Reflect::BridgeValue{textPtr != nullptr && byteLen > 0
                                                   ? std::string{textPtr, static_cast<std::size_t>(byteLen)}
                                                   : std::string{}};
                break;
            }
            case SQLITE_BLOB: {
                const auto* blobPtr = static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt, col));
                const int   byteLen = sqlite3_column_bytes(stmt, col);
                if (blobPtr != nullptr && byteLen > 0) {
                    val = Reflect::BridgeValue{Reflect::BridgeValue::Bytes{blobPtr, blobPtr + byteLen}};
                } else {
                    val = Reflect::BridgeValue{Reflect::BridgeValue::Bytes{}};
                }
                break;
            }
            case SQLITE_NULL:
            default:
                val = Reflect::BridgeValue{nullptr};
                break;
            }
            row.emplace_back(std::move(colName), std::move(val));
        }
        return Reflect::BridgeValue{std::move(row)};
    }

} // namespace

struct SqliteDatabase::Impl {
    static constexpr std::size_t kMaxCachedStmts = 64;

    using LruList = std::list<std::pair<std::string, sqlite3_stmt*>>;

    std::filesystem::path                              filePath;
    bool                                               readOnly{false};
    mutable std::recursive_mutex                       mutex;
    sqlite3*                                           db{nullptr};
    std::size_t                                        txDepth{0};
    LruList                                            stmtLru;
    std::unordered_map<std::string, LruList::iterator> stmtMap;

    Impl(std::filesystem::path path, const bool ro, sqlite3* const handle) noexcept
        : filePath(std::move(path)), readOnly(ro), db(handle) {}

    ~Impl() {
        closeLocked();
    }

    void clearCacheLocked() noexcept {
        for (const auto& stmt: stmtLru | std::views::values) {
            if (stmt != nullptr) {
                sqlite3_finalize(stmt);
            }
        }
        stmtLru.clear();
        stmtMap.clear();
    }

    void closeLocked() noexcept {
        clearCacheLocked();
        if (db != nullptr) {
            sqlite3_close_v2(db);
            db = nullptr;
        }
        txDepth = 0;
    }

    struct AcquiredStmt {
        sqlite3_stmt* stmt{nullptr};
        bool          ephemeral{false};
    };

    [[nodiscard]] auto acquireStmtLocked(const std::string_view sql) -> Expected<AcquiredStmt> {
        if (db == nullptr) {
            return unexpected(
                    makeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
        }
        const std::string key{sql};
        if (const auto it = stmtMap.find(key); it != stmtMap.end()) {
            sqlite3_stmt* const cached = it->second->second;
            stmtLru.splice(stmtLru.begin(), stmtLru, it->second);
            if (sqlite3_stmt_busy(cached) == 0) {
                sqlite3_reset(cached);
                sqlite3_clear_bindings(cached);
                return AcquiredStmt{.stmt = cached, .ephemeral = false};
            }
            sqlite3_stmt* fresh = nullptr;
            const int     rc    = sqlite3_prepare_v2(db, key.data(), static_cast<int>(key.size()), &fresh, nullptr);
            if (rc != SQLITE_OK) {
                return unexpected(makeSqliteError(db, rc, "failed to prepare SQL statement"));
            }
            return AcquiredStmt{.stmt = fresh, .ephemeral = true};
        }

        sqlite3_stmt* stmt = nullptr;
        const char*   tail = nullptr;
        const int     rc   = sqlite3_prepare_v2(db, key.data(), static_cast<int>(key.size()), &stmt, &tail);
        if (rc != SQLITE_OK) {
            return unexpected(makeSqliteError(db, rc, "failed to prepare SQL statement"));
        }
        if (stmt == nullptr) {
            return AcquiredStmt{.stmt = nullptr, .ephemeral = false};
        }

        bool hasTrailingSql = false;
        if (tail != nullptr) {
            for (const char* p = tail; *p != '\0'; ++p) {
                if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ';') {
                    hasTrailingSql = true;
                    break;
                }
            }
        }
        if (hasTrailingSql) {
            sqlite3_finalize(stmt);
            return unexpected(makeError(
                    ErrorCategory::Storage,
                    CommonErrorCode::InvalidArgument,
                    "parameterized SQL methods accept a single statement; use exec() for multi-statement scripts"));
        }

        if (stmtLru.size() >= kMaxCachedStmts) {
            auto& [oldKey, oldStmt] = stmtLru.back();
            if (oldStmt != nullptr && sqlite3_stmt_busy(oldStmt) == 0) {
                sqlite3_finalize(oldStmt);
                stmtMap.erase(oldKey);
                stmtLru.pop_back();
            } else {
                return AcquiredStmt{.stmt = stmt, .ephemeral = true};
            }
        }
        stmtLru.emplace_front(key, stmt);
        stmtMap.emplace(key, stmtLru.begin());
        return AcquiredStmt{.stmt = stmt, .ephemeral = false};
    }

    auto execLocked(const std::string_view sql) -> Expected<void> {
        if (db == nullptr) {
            return unexpected(
                    makeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
        }
        const std::string sqlStr{sql};
        char*             errMsg = nullptr;
        if (const int rc = sqlite3_exec(db, sqlStr.c_str(), nullptr, nullptr, &errMsg); rc != SQLITE_OK) {
            const std::string detail = errMsg != nullptr ? std::string{errMsg} : std::string{sqlite3_errmsg(db)};
            if (errMsg != nullptr) {
                sqlite3_free(errMsg);
            }
            return unexpected(makeError(ErrorCategory::Storage,
                                        (rc & 0xFF) == SQLITE_CONSTRAINT ? CommonErrorCode::AlreadyExists
                                                                         : CommonErrorCode::OperationFailed,
                                        "SQLite exec failed: " + detail,
                                        static_cast<std::int64_t>(rc)));
        }
        return {};
    }
};

SqliteDatabase::SqliteDatabase(std::unique_ptr<Impl> impl) noexcept : mImpl(std::move(impl)) {}

SqliteDatabase::~SqliteDatabase() = default;

auto SqliteDatabase::open(const std::filesystem::path& filePath, const bool readOnly)
        -> Expected<std::shared_ptr<SqliteDatabase>> {
    const std::string utf8Path = Detail::pathToUtf8(filePath);
    if (utf8Path.empty()) {
        return unexpected(makeError(
                ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "SQLite database path cannot be empty"));
    }
    const bool isMemory = utf8Path == ":memory:";
    if (!readOnly && !isMemory) {
        std::error_code ec;
        if (const auto parent = filePath.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                return unexpected(
                        makeError(ErrorCategory::Filesystem,
                                  CommonErrorCode::OperationFailed,
                                  "failed to create directory '" + Detail::pathToUtf8(parent) + "': " + ec.message()));
            }
        }
    }

    int flags = SQLITE_OPEN_FULLMUTEX | SQLITE_OPEN_EXRESCODE;
    if (readOnly) {
        flags |= SQLITE_OPEN_READONLY;
    } else {
        flags |= SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    }
    if (isMemory) {
        flags |= SQLITE_OPEN_MEMORY;
    }

    sqlite3*  rawDb = nullptr;
    if (const int rc = sqlite3_open_v2(utf8Path.c_str(), &rawDb, flags, nullptr); rc != SQLITE_OK || rawDb == nullptr) {
        Error err = makeSqliteError(rawDb, rc, "failed to open SQLite database '" + utf8Path + "'");
        if (rawDb != nullptr) {
            sqlite3_close_v2(rawDb);
        }
        return unexpected(std::move(err));
    }

    sqlite3_busy_timeout(rawDb, 5000);

    auto dbObj = std::shared_ptr<SqliteDatabase>(new SqliteDatabase(std::make_unique<Impl>(filePath, readOnly, rawDb)));

    if (!readOnly) {
        if (!isMemory) {
            (void) dbObj->exec("PRAGMA journal_mode = WAL;");
        }
        (void) dbObj->exec("PRAGMA synchronous = NORMAL; PRAGMA foreign_keys = ON; PRAGMA temp_store = MEMORY;");
    }
    return dbObj;
}

auto SqliteDatabase::filePath() const noexcept -> const std::filesystem::path& {
    return mImpl->filePath;
}

bool SqliteDatabase::isOpen() const noexcept {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->db != nullptr;
}

bool SqliteDatabase::isReadOnly() const noexcept {
    return mImpl->readOnly;
}

auto SqliteDatabase::close() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->db == nullptr) {
        return {};
    }
    if (mImpl->txDepth > 0) {
        return unexpected(makeError(ErrorCategory::Storage,
                                    CommonErrorCode::InvalidState,
                                    "cannot close SQLite database while a transaction is active"));
    }
    mImpl->closeLocked();
    return {};
}

auto SqliteDatabase::checkpoint() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->db == nullptr) {
        return unexpected(
                makeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
    }
    if (mImpl->readOnly || Detail::pathToUtf8(mImpl->filePath) == ":memory:") {
        return {};
    }
    int rc = sqlite3_wal_checkpoint_v2(mImpl->db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
    if ((rc & 0xFF) == SQLITE_BUSY || (rc & 0xFF) == SQLITE_LOCKED) {
        rc = sqlite3_wal_checkpoint_v2(mImpl->db, nullptr, SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
    }
    if (rc != SQLITE_OK) {
        return unexpected(makeSqliteError(mImpl->db, rc, "SQLite WAL checkpoint failed"));
    }
    return {};
}

auto SqliteDatabase::exec(const std::string_view sql) -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    mImpl->clearCacheLocked();
    return mImpl->execLocked(sql);
}

auto SqliteDatabase::run(const std::string_view sql, const SqlParams& params) -> Expected<SqlRunResult> {
    std::lock_guard lock(mImpl->mutex);
    auto            acquired = mImpl->acquireStmtLocked(sql);
    if (!acquired) {
        return unexpected(std::move(acquired).error());
    }
    if (acquired->stmt == nullptr) {
        return SqlRunResult{};
    }
    const StmtResetGuard resetGuard(acquired->stmt, acquired->ephemeral);
    if (auto bound = bindAllParams(mImpl->db, acquired->stmt, params); !bound) {
        return unexpected(std::move(bound).error());
    }
    int rc = SQLITE_OK;
    do {
        rc = sqlite3_step(acquired->stmt);
    } while (rc == SQLITE_ROW);

    if (rc != SQLITE_DONE) {
        return unexpected(makeSqliteError(mImpl->db, rc, "SQLite statement execution failed"));
    }
    return SqlRunResult{
            .changes         = sqlite3_changes64(mImpl->db),
            .lastInsertRowid = sqlite3_last_insert_rowid(mImpl->db),
    };
}

auto SqliteDatabase::queryRaw(const std::string_view sql, const SqlParams& params)
        -> Expected<std::vector<Reflect::BridgeValue>> {
    std::lock_guard lock(mImpl->mutex);
    auto            acquired = mImpl->acquireStmtLocked(sql);
    if (!acquired) {
        return unexpected(std::move(acquired).error());
    }
    std::vector<Reflect::BridgeValue> rows;
    if (acquired->stmt == nullptr) {
        return rows;
    }
    const StmtResetGuard resetGuard(acquired->stmt, acquired->ephemeral);
    if (auto bound = bindAllParams(mImpl->db, acquired->stmt, params); !bound) {
        return unexpected(std::move(bound).error());
    }
    for (;;) {
        const int rc = sqlite3_step(acquired->stmt);
        if (rc == SQLITE_ROW) {
            rows.push_back(readRowAsBridgeObject(acquired->stmt));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return unexpected(makeSqliteError(mImpl->db, rc, "SQLite query failed"));
        }
    }
    return rows;
}

auto SqliteDatabase::queryOneRaw(const std::string_view sql, const SqlParams& params)
        -> Expected<std::optional<Reflect::BridgeValue>> {
    std::lock_guard lock(mImpl->mutex);
    auto            acquired = mImpl->acquireStmtLocked(sql);
    if (!acquired) {
        return unexpected(std::move(acquired).error());
    }
    if (acquired->stmt == nullptr) {
        return std::nullopt;
    }
    const StmtResetGuard resetGuard(acquired->stmt, acquired->ephemeral);
    if (auto bound = bindAllParams(mImpl->db, acquired->stmt, params); !bound) {
        return unexpected(std::move(bound).error());
    }
    const int rc = sqlite3_step(acquired->stmt);
    if (rc == SQLITE_ROW) {
        return readRowAsBridgeObject(acquired->stmt);
    }
    if (rc == SQLITE_DONE) {
        return std::nullopt;
    }
    return unexpected(makeSqliteError(mImpl->db, rc, "SQLite queryOne failed"));
}

auto SqliteDatabase::transaction(const std::function<Expected<void>()>& fn, const TransactionMode mode)
        -> Expected<void> {
    if (!fn) {
        return {};
    }
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->db == nullptr) {
        return unexpected(
                makeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
    }

    const std::size_t depth   = mImpl->txDepth;
    const bool        isOuter = depth == 0;
    const std::string spName  = isOuter ? std::string{} : std::format("clover_sp_{}", depth);

    if (isOuter) {
        std::string_view beginSql = "BEGIN IMMEDIATE;";
        if (mode == TransactionMode::Deferred) {
            beginSql = "BEGIN DEFERRED;";
        } else if (mode == TransactionMode::Exclusive) {
            beginSql = "BEGIN EXCLUSIVE;";
        }
        if (auto begun = mImpl->execLocked(beginSql); !begun) {
            return begun;
        }
    } else {
        if (auto sp = mImpl->execLocked("SAVEPOINT " + spName + ";"); !sp) {
            return sp;
        }
    }

    ++mImpl->txDepth;
    const auto rollback = [&]() noexcept {
        --mImpl->txDepth;
        if (isOuter) {
            if (sqlite3_get_autocommit(mImpl->db) == 0) {
                (void) mImpl->execLocked("ROLLBACK;");
            }
        } else {
            (void) mImpl->execLocked("ROLLBACK TO SAVEPOINT " + spName + ";");
            (void) mImpl->execLocked("RELEASE SAVEPOINT " + spName + ";");
        }
    };

    try {
        auto outcome = fn();
        if (!outcome) {
            rollback();
            return outcome;
        }
    } catch (...) {
        rollback();
        throw;
    }

    --mImpl->txDepth;
    if (isOuter) {
        if (sqlite3_get_autocommit(mImpl->db) == 0) {
            if (auto committed = mImpl->execLocked("COMMIT;"); !committed) {
                (void) mImpl->execLocked("ROLLBACK;");
                return committed;
            }
        }
    } else {
        if (auto released = mImpl->execLocked("RELEASE SAVEPOINT " + spName + ";"); !released) {
            (void) mImpl->execLocked("ROLLBACK TO SAVEPOINT " + spName + ";");
            (void) mImpl->execLocked("RELEASE SAVEPOINT " + spName + ";");
            return released;
        }
    }
    return {};
}

} // namespace CloverNT::Storage
