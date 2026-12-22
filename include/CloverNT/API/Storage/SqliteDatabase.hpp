#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Enum.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::Storage {
class SqliteStorageBackend;
} // namespace CloverNT::Core::Storage

namespace CloverNT::Storage {

enum class SqlColumnType : std::uint8_t {
    Null = 0,
    Integer,
    Float,
    Text,
    Blob,
};

class CloverNT_API SqlRowView final {
public:
    explicit SqlRowView(void* rawStmt) noexcept : mStmt(rawStmt) {}

    [[nodiscard]] auto columnCount() const noexcept -> int;
    [[nodiscard]] auto columnName(int index) const noexcept -> std::string_view;
    [[nodiscard]] auto columnType(int index) const noexcept -> SqlColumnType;
    [[nodiscard]] auto columnInt64(int index) const noexcept -> std::int64_t;
    [[nodiscard]] auto columnDouble(int index) const noexcept -> double;
    [[nodiscard]] auto columnText(int index) const noexcept -> std::string_view;
    [[nodiscard]] auto columnBlob(int index) const noexcept -> std::span<const std::uint8_t>;
    [[nodiscard]] auto findColumn(std::string_view name) const noexcept -> int;

private:
    void* mStmt{};
};

namespace Detail {

    template <class T>
    struct IsOptionalField : std::false_type {};

    template <class T>
    struct IsOptionalField<std::optional<T>> : std::true_type {};

    template <class T>
    struct DirectSqlScalar : std::false_type {};

    template <>
    struct DirectSqlScalar<bool> : std::true_type {};

    template <std::integral T>
        requires(!std::same_as<T, bool>)
    struct DirectSqlScalar<T> : std::true_type {};

    template <std::floating_point T>
    struct DirectSqlScalar<T> : std::true_type {};

    template <>
    struct DirectSqlScalar<std::string> : std::true_type {};

    template <>
    struct DirectSqlScalar<std::vector<std::uint8_t>> : std::true_type {};

    template <class E>
        requires std::is_enum_v<E>
    struct DirectSqlScalar<E> : std::true_type {};

    template <class T>
    struct DirectSqlField : DirectSqlScalar<std::remove_cvref_t<T>> {};

    template <class T>
    struct DirectSqlField<std::optional<T>> : DirectSqlScalar<std::remove_cvref_t<T>> {};

    template <class T>
    [[nodiscard]] auto ReadDirectSqlScalar(const SqlRowView& row, const int col, T& out) -> Expected<void> {
        using Clean            = std::remove_cvref_t<T>;
        const auto colType     = row.columnType(col);
        if constexpr (std::same_as<Clean, bool>) {
            if (colType == SqlColumnType::Integer) {
                out = row.columnInt64(col) != 0;
                return {};
            }
            if (colType == SqlColumnType::Float) {
                out = row.columnDouble(col) != 0.0;
                return {};
            }
        } else if constexpr (std::integral<Clean>) {
            if (colType == SqlColumnType::Integer) {
                out = static_cast<Clean>(row.columnInt64(col));
                return {};
            }
            if (colType == SqlColumnType::Float) {
                out = static_cast<Clean>(row.columnDouble(col));
                return {};
            }
        } else if constexpr (std::floating_point<Clean>) {
            if (colType == SqlColumnType::Float) {
                out = static_cast<Clean>(row.columnDouble(col));
                return {};
            }
            if (colType == SqlColumnType::Integer) {
                out = static_cast<Clean>(row.columnInt64(col));
                return {};
            }
        } else if constexpr (std::same_as<Clean, std::string>) {
            if (colType == SqlColumnType::Text) {
                const auto sv = row.columnText(col);
                out.assign(sv.data(), sv.size());
                return {};
            }
        } else if constexpr (std::same_as<Clean, std::vector<std::uint8_t>>) {
            if (colType == SqlColumnType::Blob) {
                const auto sp = row.columnBlob(col);
                out.assign(sp.begin(), sp.end());
                return {};
            }
        } else if constexpr (std::is_enum_v<Clean>) {
            if (colType == SqlColumnType::Integer) {
                out = static_cast<Clean>(row.columnInt64(col));
                return {};
            }
            if (colType == SqlColumnType::Text) {
                if (const auto parsed = Reflect::EnumFromName<Clean>(row.columnText(col)); parsed.has_value()) {
                    out = *parsed;
                    return {};
                }
            }
        }
        return Unexpected(MakeError(ErrorCategory::Storage,
                                    CommonErrorCode::ParseFailed,
                                    "SQLite column '" + std::string(row.columnName(col)) +
                                            "' type mismatch during direct struct deserialization"));
    }

    template <class T>
    [[nodiscard]] auto ReadDirectSqlField(const SqlRowView& row, const int col, T& out) -> Expected<void> {
        using Clean = std::remove_cvref_t<T>;
        if constexpr (IsOptionalField<Clean>::value) {
            if (col < 0 || row.columnType(col) == SqlColumnType::Null) {
                out.reset();
                return {};
            }
            typename Clean::value_type inner{};
            if (auto ok = ReadDirectSqlScalar(row, col, inner); !ok) {
                return ok;
            }
            out = std::move(inner);
            return {};
        } else {
            if (col < 0 || row.columnType(col) == SqlColumnType::Null) {
                return Unexpected(MakeError(ErrorCategory::Storage,
                                            CommonErrorCode::ParseFailed,
                                            "required SQLite column is missing or NULL"));
            }
            return ReadDirectSqlScalar(row, col, out);
        }
    }

    template <class Tuple, std::size_t... Is>
    consteval bool AllTupleFieldsDirectSql(std::index_sequence<Is...>) noexcept {
        return (DirectSqlField<std::remove_cvref_t<std::tuple_element_t<Is, Tuple>>>::value && ...);
    }

    template <class T>
    consteval bool IsDirectSqlAggregate() noexcept {
        using Clean = std::remove_cvref_t<T>;
        if constexpr (!Reflect::ReflectedAggregate<Clean>) {
            return false;
        } else {
            using TieTuple = decltype(Reflect::TieAggregate(std::declval<Clean&>()));
            return AllTupleFieldsDirectSql<TieTuple>(std::make_index_sequence<std::tuple_size_v<TieTuple>>{});
        }
    }

} // namespace Detail

class CloverNT_API SqliteDatabase {
public:
    ~SqliteDatabase();

    SqliteDatabase(const SqliteDatabase&)            = delete;
    SqliteDatabase& operator=(const SqliteDatabase&) = delete;

    [[nodiscard]] static auto open(const std::filesystem::path& filePath, bool readOnly = false)
            -> Expected<std::shared_ptr<SqliteDatabase>>;

    [[nodiscard]] auto filePath() const noexcept -> const std::filesystem::path&;
    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] bool isReadOnly() const noexcept;

    auto close() -> Expected<void>;
    auto checkpoint() -> Expected<void>;

    auto exec(std::string_view sql) -> Expected<void>;
    auto run(std::string_view sql, const SqlParams& params = {}) -> Expected<SqlRunResult>;

    auto forEachRow(std::string_view                                       sql,
                    const SqlParams&                                       params,
                    const std::function<Expected<bool>(const SqlRowView&)>& onRow) -> Expected<void>;

    [[nodiscard]] auto queryRaw(std::string_view sql, const SqlParams& params = {})
            -> Expected<std::vector<Reflect::BridgeValue>>;
    [[nodiscard]] auto queryOneRaw(std::string_view sql, const SqlParams& params = {})
            -> Expected<std::optional<Reflect::BridgeValue>>;

    auto transaction(const std::function<Expected<void>()>& fn, TransactionMode mode = TransactionMode::Immediate)
            -> Expected<void>;

    template <class T>
    [[nodiscard]] auto query(const std::string_view sql, const SqlParams& params = {}) -> Expected<std::vector<T>> {
        using Clean = std::remove_cvref_t<T>;
        if constexpr (std::same_as<Clean, Reflect::BridgeValue>) {
            return queryRaw(sql, params);
        } else if constexpr (Detail::IsDirectSqlAggregate<Clean>()) {
            constexpr std::size_t            kFields = Reflect::aggregateArity<Clean>;
            constexpr auto                   kNames  = Reflect::aggregateFieldNames<Clean>;
            std::array<int, kFields>         colMap{};
            bool                             mapped = false;
            std::vector<Clean>               typed;

            auto status = forEachRow(sql, params, [&](const SqlRowView& row) -> Expected<bool> {
                if (!mapped) {
                    for (std::size_t i = 0; i < kFields; ++i) {
                        colMap[i] = row.findColumn(kNames[i]);
                    }
                    mapped = true;
                }
                Clean item{};
                auto  fields = Reflect::TieAggregate(item);
                Error firstErr{};
                bool  failed = false;
                [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                    ((failed ? void()
                             : [&] {
                                   if (auto ok = Detail::ReadDirectSqlField(row, colMap[Is], std::get<Is>(fields));
                                       !ok) {
                                       firstErr = std::move(ok).error();
                                       failed   = true;
                                   }
                               }()),
                     ...);
                }(std::make_index_sequence<kFields>{});
                if (failed) {
                    return Unexpected(std::move(firstErr));
                }
                typed.push_back(std::move(item));
                return true;
            });
            if (!status) {
                return Unexpected(std::move(status).error());
            }
            return typed;
        } else {
            auto rows = queryRaw(sql, params);
            if (!rows) {
                return Unexpected(std::move(rows).error());
            }
            std::vector<T> typed;
            typed.reserve(rows->size());
            for (const auto& row: *rows) {
                auto parsed = Reflect::FromBridge<T>(row);
                if (!parsed) {
                    return Unexpected(std::move(parsed).error());
                }
                typed.push_back(std::move(*parsed));
            }
            return typed;
        }
    }

    template <class T>
    [[nodiscard]] auto queryOne(const std::string_view sql, const SqlParams& params = {})
            -> Expected<std::optional<T>> {
        using Clean = std::remove_cvref_t<T>;
        if constexpr (std::same_as<Clean, Reflect::BridgeValue>) {
            return queryOneRaw(sql, params);
        } else if constexpr (Detail::IsDirectSqlAggregate<Clean>()) {
            constexpr std::size_t kFields = Reflect::aggregateArity<Clean>;
            constexpr auto        kNames  = Reflect::aggregateFieldNames<Clean>;
            std::optional<Clean>  result;

            auto status = forEachRow(sql, params, [&](const SqlRowView& row) -> Expected<bool> {
                Clean item{};
                auto  fields = Reflect::TieAggregate(item);
                Error firstErr{};
                bool  failed = false;
                [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                    ((failed ? void()
                             : [&] {
                                   const int col = row.findColumn(kNames[Is]);
                                   if (auto ok = Detail::ReadDirectSqlField(row, col, std::get<Is>(fields)); !ok) {
                                       firstErr = std::move(ok).error();
                                       failed   = true;
                                   }
                               }()),
                     ...);
                }(std::make_index_sequence<kFields>{});
                if (failed) {
                    return Unexpected(std::move(firstErr));
                }
                result.emplace(std::move(item));
                return false; // stop after first row
            });
            if (!status) {
                return Unexpected(std::move(status).error());
            }
            return result;
        } else {
            auto row = queryOneRaw(sql, params);
            if (!row) {
                return Unexpected(std::move(row).error());
            }
            if (!row->has_value()) {
                return std::optional<T>{std::nullopt};
            }
            auto parsed = Reflect::FromBridge<T>(**row);
            if (!parsed) {
                return Unexpected(std::move(parsed).error());
            }
            return std::optional<T>{std::move(*parsed)};
        }
    }

private:
    struct Impl;
    explicit SqliteDatabase(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> mImpl;

    friend class Core::Storage::SqliteStorageBackend;
};

} // namespace CloverNT::Storage
