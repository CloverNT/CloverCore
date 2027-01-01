#include <CloverNT/API/Storage/SqliteDatabase.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Storage/ThreadOwnerGate.hpp>

#include <sqlite3.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Storage {

namespace {

    [[nodiscard]] auto MakeSqliteError(sqlite3* const         db,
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
        return MakeError(ErrorCategory::Storage, code, full, rc);
    }

    [[nodiscard]] constexpr bool IsSqlWordChar(const char ch) noexcept {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
    }

    [[nodiscard]] bool ContainsSchemaChangeKeyword(const std::string_view sql) noexcept {
        static constexpr std::string_view kDdlKeywords[] = {
                "create",
                "alter",
                "drop",
                "attach",
                "detach",
                "vacuum",
                "reindex",
        };
        std::size_t i = 0;
        while (i < sql.size()) {
            const char ch = sql[i];
            if (ch == '\'' || ch == '"') {
                const char quote = ch;
                ++i;
                while (i < sql.size()) {
                    if (sql[i] == quote) {
                        ++i;
                        if (i < sql.size() && sql[i] == quote) {
                            ++i;
                            continue;
                        }
                        break;
                    }
                    ++i;
                }
                continue;
            }
            if (ch == '-' && i + 1 < sql.size() && sql[i + 1] == '-') {
                i += 2;
                while (i < sql.size() && sql[i] != '\n') {
                    ++i;
                }
                continue;
            }
            if (ch == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
                i += 2;
                while (i + 1 < sql.size() && (sql[i] != '*' || sql[i + 1] != '/')) {
                    ++i;
                }
                i += 2;
                continue;
            }
            if (IsSqlWordChar(ch)) {
                const std::size_t start = i;
                while (i < sql.size() && IsSqlWordChar(sql[i])) {
                    ++i;
                }
                const std::string_view word = sql.substr(start, i - start);
                for (const auto kw: kDdlKeywords) {
                    if (Utils::IequalsAscii(word, kw)) {
                        return true;
                    }
                }
                continue;
            }
            ++i;
        }
        return false;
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
    BindSingleValue(sqlite3* const db, sqlite3_stmt* const stmt, const int index, const SqlValue& val)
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
            return Unexpected(MakeSqliteError(db, rc, "failed to bind SQL parameter #" + std::to_string(index)));
        }
        return {};
    }

    [[nodiscard]] auto BindAllParams(sqlite3* const db, sqlite3_stmt* const stmt, const SqlParams& params)
            -> Expected<void> {
        if (std::holds_alternative<std::monostate>(params.data)) {
            return {};
        }
        if (const auto* pos = std::get_if<SqlPositionalParams>(&params.data)) {
            for (std::size_t i = 0; i < pos->size(); ++i) {
                if (auto res = BindSingleValue(db, stmt, static_cast<int>(i + 1), (*pos)[i]); !res) {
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
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "unknown named SQL parameter '" + rawName + "'"));
                }
                if (auto res = BindSingleValue(db, stmt, idx, val); !res) {
                    return res;
                }
            }
        }
        return {};
    }

    [[nodiscard]] auto ReadRowAsBridgeObject(sqlite3_stmt* const stmt) -> Reflect::BridgeValue {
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
                val = Reflect::BridgeValue{static_cast<std::int64_t>(sqlite3_column_int64(stmt, col))};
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

    [[nodiscard]] auto QueryJournalModeLower(sqlite3* const db) -> std::string {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, "PRAGMA journal_mode;", -1, &stmt, nullptr) != SQLITE_OK || stmt == nullptr) {
            return {};
        }
        std::string mode;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            if (const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)); text != nullptr) {
                mode.assign(text);
                for (char& ch: mode) {
                    if (ch >= 'A' && ch <= 'Z') {
                        ch = static_cast<char>(ch - 'A' + 'a');
                    }
                }
            }
        }
        sqlite3_finalize(stmt);
        return mode;
    }

} // namespace

struct SqliteDatabase::Impl {
    static constexpr std::size_t kMaxCachedStmts = 16;

    using LruList = std::list<std::pair<std::string, sqlite3_stmt*>>;

    std::filesystem::path                  filePath;
    bool                                   readOnly{false};
    mutable Core::Storage::ThreadOwnerGate mutex;
    sqlite3*                               db{nullptr};
    std::size_t                            txDepth{0};
    LruList                                stmtLru;
    Utils::StringMap<LruList::iterator>    stmtMap;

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
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
        }
        if (const auto it = stmtMap.find(sql); it != stmtMap.end()) {
            sqlite3_stmt* const cached = it->second->second;
            stmtLru.splice(stmtLru.begin(), stmtLru, it->second);
            if (sqlite3_stmt_busy(cached) == 0) {
                sqlite3_reset(cached);
                sqlite3_clear_bindings(cached);
                return AcquiredStmt{.stmt = cached, .ephemeral = false};
            }
            sqlite3_stmt* fresh = nullptr;
            const int     rc    = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &fresh, nullptr);
            if (rc != SQLITE_OK) {
                return Unexpected(MakeSqliteError(db, rc, "failed to prepare SQL statement"));
            }
            return AcquiredStmt{.stmt = fresh, .ephemeral = true};
        }

        sqlite3_stmt* stmt   = nullptr;
        const char*   tail   = nullptr;
        const char*   sqlEnd = sql.data() + sql.size();
        const int     rc     = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &stmt, &tail);
        if (rc != SQLITE_OK) {
            return Unexpected(MakeSqliteError(db, rc, "failed to prepare SQL statement"));
        }
        if (stmt == nullptr) {
            return AcquiredStmt{.stmt = nullptr, .ephemeral = false};
        }

        bool hasTrailingSql = false;
        if (tail != nullptr) {
            for (const char* p = tail; p < sqlEnd && *p != '\0'; ++p) {
                if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ';') {
                    hasTrailingSql = true;
                    break;
                }
            }
        }
        if (hasTrailingSql) {
            sqlite3_finalize(stmt);
            return Unexpected(MakeError(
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
        std::string ownedKey{sql};
        stmtLru.emplace_front(ownedKey, stmt);
        stmtMap.emplace(std::move(ownedKey), stmtLru.begin());
        return AcquiredStmt{.stmt = stmt, .ephemeral = false};
    }

    auto execLocked(const std::string_view sql) -> Expected<void> {
        if (db == nullptr) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
        }
        const std::string sqlStr{sql};
        char*             errMsg = nullptr;
        if (const int rc = sqlite3_exec(db, sqlStr.c_str(), nullptr, nullptr, &errMsg); rc != SQLITE_OK) {
            const std::string detail = errMsg != nullptr ? std::string{errMsg} : std::string{sqlite3_errmsg(db)};
            if (errMsg != nullptr) {
                sqlite3_free(errMsg);
            }
            return Unexpected(MakeError(ErrorCategory::Storage,
                                        (rc & 0xFF) == SQLITE_CONSTRAINT ? CommonErrorCode::AlreadyExists
                                                                         : CommonErrorCode::OperationFailed,
                                        "SQLite exec failed: " + detail,
                                        rc));
        }
        return {};
    }
};

SqliteDatabase::SqliteDatabase(std::unique_ptr<Impl> impl) noexcept : mImpl(std::move(impl)) {}

SqliteDatabase::~SqliteDatabase() = default;

auto SqliteDatabase::open(const std::filesystem::path& filePath, const bool readOnly)
        -> Expected<std::shared_ptr<SqliteDatabase>> {
    const std::string utf8Path = Utils::PathToUtf8(filePath);
    if (utf8Path.empty()) {
        return Unexpected(MakeError(
                ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "SQLite database path cannot be empty"));
    }
    const bool isMemory = utf8Path == ":memory:";
    if (!readOnly && !isMemory) {
        std::error_code ec;
        if (const auto parent = filePath.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                return Unexpected(
                        MakeError(ErrorCategory::Filesystem,
                                  CommonErrorCode::OperationFailed,
                                  "failed to create directory '" + Utils::PathToUtf8(parent) + "': " + ec.message()));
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

    sqlite3* rawDb = nullptr;
    if (const int rc = sqlite3_open_v2(utf8Path.c_str(), &rawDb, flags, nullptr); rc != SQLITE_OK || rawDb == nullptr) {
        Error err = MakeSqliteError(rawDb, rc, "failed to open SQLite database '" + utf8Path + "'");
        if (rawDb != nullptr) {
            sqlite3_close_v2(rawDb);
        }
        return Unexpected(std::move(err));
    }

    sqlite3_busy_timeout(rawDb, 10000);
    (void) sqlite3_db_config(rawDb, SQLITE_DBCONFIG_LOOKASIDE, nullptr, 0, 0);

    auto dbObj = std::shared_ptr<SqliteDatabase>(new SqliteDatabase(std::make_unique<Impl>(filePath, readOnly, rawDb)));

    if (!readOnly) {
        if (!isMemory && QueryJournalModeLower(rawDb) != "wal") {
            (void) dbObj->exec("PRAGMA journal_mode = WAL;");
        }
        (void) dbObj->exec("PRAGMA synchronous = NORMAL; "
                           "PRAGMA foreign_keys = ON; "
                           "PRAGMA temp_store = MEMORY; "
                           "PRAGMA cache_size = -64; "
                           "PRAGMA mmap_size = 0; "
                           "PRAGMA soft_heap_limit = 1048576; "
                           "PRAGMA journal_size_limit = 1048576;");
    } else {
        (void) dbObj->exec("PRAGMA cache_size = -64; PRAGMA mmap_size = 0; PRAGMA soft_heap_limit = 1048576;");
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
        return Unexpected(MakeError(ErrorCategory::Storage,
                                    CommonErrorCode::InvalidState,
                                    "cannot close SQLite database while a transaction is active"));
    }
    mImpl->closeLocked();
    return {};
}

auto SqliteDatabase::checkpoint() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->db == nullptr) {
        return Unexpected(
                MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
    }
    if (mImpl->readOnly || Utils::PathToUtf8(mImpl->filePath) == ":memory:") {
        return {};
    }
    int rc = sqlite3_wal_checkpoint_v2(mImpl->db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
    if ((rc & 0xFF) == SQLITE_BUSY || (rc & 0xFF) == SQLITE_LOCKED) {
        rc = sqlite3_wal_checkpoint_v2(mImpl->db, nullptr, SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
    }
    if (rc != SQLITE_OK) {
        return Unexpected(MakeSqliteError(mImpl->db, rc, "SQLite WAL checkpoint failed"));
    }
    return {};
}

auto SqliteDatabase::exec(const std::string_view sql) -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    if (ContainsSchemaChangeKeyword(sql)) {
        mImpl->clearCacheLocked();
    }
    return mImpl->execLocked(sql);
}

auto SqliteDatabase::run(const std::string_view sql, const SqlParams& params) -> Expected<SqlRunResult> {
    std::lock_guard lock(mImpl->mutex);
    auto            acquired = mImpl->acquireStmtLocked(sql);
    if (!acquired) {
        return Unexpected(std::move(acquired).error());
    }
    if (acquired->stmt == nullptr) {
        return SqlRunResult{};
    }
    const StmtResetGuard resetGuard(acquired->stmt, acquired->ephemeral);
    if (auto bound = BindAllParams(mImpl->db, acquired->stmt, params); !bound) {
        return Unexpected(std::move(bound).error());
    }
    int rc = SQLITE_OK;
    do {
        rc = sqlite3_step(acquired->stmt);
    } while (rc == SQLITE_ROW);

    if (rc != SQLITE_DONE) {
        return Unexpected(MakeSqliteError(mImpl->db, rc, "SQLite statement execution failed"));
    }
    return SqlRunResult{
            .changes         = sqlite3_changes64(mImpl->db),
            .lastInsertRowid = static_cast<std::int64_t>(sqlite3_last_insert_rowid(mImpl->db)),
    };
}

auto SqlRowView::columnCount() const noexcept -> int {
    return mStmt != nullptr ? sqlite3_column_count(static_cast<sqlite3_stmt*>(mStmt)) : 0;
}

auto SqlRowView::columnName(const int index) const noexcept -> std::string_view {
    if (mStmt == nullptr || index < 0) {
        return {};
    }
    const char* name = sqlite3_column_name(static_cast<sqlite3_stmt*>(mStmt), index);
    return name != nullptr ? std::string_view{name} : std::string_view{};
}

auto SqlRowView::columnType(const int index) const noexcept -> SqlColumnType {
    if (mStmt == nullptr || index < 0) {
        return SqlColumnType::Null;
    }
    switch (sqlite3_column_type(static_cast<sqlite3_stmt*>(mStmt), index)) {
    case SQLITE_INTEGER:
        return SqlColumnType::Integer;
    case SQLITE_FLOAT:
        return SqlColumnType::Float;
    case SQLITE_TEXT:
        return SqlColumnType::Text;
    case SQLITE_BLOB:
        return SqlColumnType::Blob;
    case SQLITE_NULL:
    default:
        return SqlColumnType::Null;
    }
}

auto SqlRowView::columnInt64(const int index) const noexcept -> std::int64_t {
    if (mStmt == nullptr || index < 0) {
        return 0;
    }
    return static_cast<std::int64_t>(sqlite3_column_int64(static_cast<sqlite3_stmt*>(mStmt), index));
}

auto SqlRowView::columnDouble(const int index) const noexcept -> double {
    if (mStmt == nullptr || index < 0) {
        return 0.0;
    }
    return sqlite3_column_double(static_cast<sqlite3_stmt*>(mStmt), index);
}

auto SqlRowView::columnText(const int index) const noexcept -> std::string_view {
    if (mStmt == nullptr || index < 0) {
        return {};
    }
    auto* const stmt = static_cast<sqlite3_stmt*>(mStmt);
    const auto* ptr  = reinterpret_cast<const char*>(sqlite3_column_text(stmt, index));
    const int   len  = sqlite3_column_bytes(stmt, index);
    return (ptr != nullptr && len > 0) ? std::string_view{ptr, static_cast<std::size_t>(len)} : std::string_view{};
}

auto SqlRowView::columnBlob(const int index) const noexcept -> std::span<const std::uint8_t> {
    if (mStmt == nullptr || index < 0) {
        return {};
    }
    auto* const stmt = static_cast<sqlite3_stmt*>(mStmt);
    const auto* ptr  = static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt, index));
    const int   len  = sqlite3_column_bytes(stmt, index);
    return (ptr != nullptr && len > 0) ? std::span{ptr, static_cast<std::size_t>(len)}
                                       : std::span<const std::uint8_t>{};
}

auto SqlRowView::findColumn(const std::string_view name) const noexcept -> int {
    const int count = columnCount();
    for (int i = 0; i < count; ++i) {
        if (columnName(i) == name) {
            return i;
        }
    }
    return -1;
}

auto SqliteDatabase::forEachRow(const std::string_view                                  sql,
                                const SqlParams&                                        params,
                                const std::function<Expected<bool>(const SqlRowView&)>& onRow) -> Expected<void> {
    if (!onRow) {
        return {};
    }
    std::lock_guard lock(mImpl->mutex);
    auto            acquired = mImpl->acquireStmtLocked(sql);
    if (!acquired) {
        return Unexpected(std::move(acquired).error());
    }
    if (acquired->stmt == nullptr) {
        return {};
    }
    const StmtResetGuard resetGuard(acquired->stmt, acquired->ephemeral);
    if (auto bound = BindAllParams(mImpl->db, acquired->stmt, params); !bound) {
        return Unexpected(std::move(bound).error());
    }
    const SqlRowView rowView{acquired->stmt};
    for (;;) {
        if (const int rc = sqlite3_step(acquired->stmt); rc == SQLITE_ROW) {
            auto cont = onRow(rowView);
            if (!cont) {
                return Unexpected(std::move(cont).error());
            }
            if (!*cont) {
                break;
            }
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return Unexpected(MakeSqliteError(mImpl->db, rc, "SQLite query failed"));
        }
    }
    return {};
}

auto SqliteDatabase::queryRaw(const std::string_view sql, const SqlParams& params)
        -> Expected<std::vector<Reflect::BridgeValue>> {
    std::lock_guard lock(mImpl->mutex);
    auto            acquired = mImpl->acquireStmtLocked(sql);
    if (!acquired) {
        return Unexpected(std::move(acquired).error());
    }
    std::vector<Reflect::BridgeValue> rows;
    if (acquired->stmt == nullptr) {
        return rows;
    }
    const StmtResetGuard resetGuard(acquired->stmt, acquired->ephemeral);
    if (auto bound = BindAllParams(mImpl->db, acquired->stmt, params); !bound) {
        return Unexpected(std::move(bound).error());
    }
    for (;;) {
        const int rc = sqlite3_step(acquired->stmt);
        if (rc == SQLITE_ROW) {
            rows.push_back(ReadRowAsBridgeObject(acquired->stmt));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return Unexpected(MakeSqliteError(mImpl->db, rc, "SQLite query failed"));
        }
    }
    return rows;
}

auto SqliteDatabase::queryOneRaw(const std::string_view sql, const SqlParams& params)
        -> Expected<std::optional<Reflect::BridgeValue>> {
    std::lock_guard lock(mImpl->mutex);
    auto            acquired = mImpl->acquireStmtLocked(sql);
    if (!acquired) {
        return Unexpected(std::move(acquired).error());
    }
    if (acquired->stmt == nullptr) {
        return std::nullopt;
    }
    const StmtResetGuard resetGuard(acquired->stmt, acquired->ephemeral);
    if (auto bound = BindAllParams(mImpl->db, acquired->stmt, params); !bound) {
        return Unexpected(std::move(bound).error());
    }
    const int rc = sqlite3_step(acquired->stmt);
    if (rc == SQLITE_ROW) {
        return ReadRowAsBridgeObject(acquired->stmt);
    }
    if (rc == SQLITE_DONE) {
        return std::nullopt;
    }
    return Unexpected(MakeSqliteError(mImpl->db, rc, "SQLite queryOne failed"));
}

auto SqliteDatabase::transaction(const std::function<Expected<void>()>& fn, const TransactionMode mode)
        -> Expected<void> {
    if (!fn) {
        return {};
    }
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->db == nullptr) {
        return Unexpected(
                MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "SQLite database is closed"));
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
