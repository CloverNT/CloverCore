#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Storage {

namespace Detail {
    class SqliteStorageBackend;
}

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

    [[nodiscard]] auto queryRaw(std::string_view sql, const SqlParams& params = {})
            -> Expected<std::vector<Reflect::BridgeValue>>;
    [[nodiscard]] auto queryOneRaw(std::string_view sql, const SqlParams& params = {})
            -> Expected<std::optional<Reflect::BridgeValue>>;

    auto transaction(const std::function<Expected<void>()>& fn, TransactionMode mode = TransactionMode::Immediate)
            -> Expected<void>;

    template <class T>
    [[nodiscard]] auto query(const std::string_view sql, const SqlParams& params = {}) -> Expected<std::vector<T>> {
        auto rows = queryRaw(sql, params);
        if (!rows) {
            return unexpected(std::move(rows).error());
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return std::move(*rows);
        } else {
            std::vector<T> typed;
            typed.reserve(rows->size());
            for (const auto& row: *rows) {
                auto parsed = Reflect::fromBridge<T>(row);
                if (!parsed) {
                    return unexpected(std::move(parsed).error());
                }
                typed.push_back(std::move(*parsed));
            }
            return typed;
        }
    }

    template <class T>
    [[nodiscard]] auto queryOne(const std::string_view sql, const SqlParams& params = {})
            -> Expected<std::optional<T>> {
        auto row = queryOneRaw(sql, params);
        if (!row) {
            return unexpected(std::move(row).error());
        }
        if (!row->has_value()) {
            return std::optional<T>{std::nullopt};
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return std::move(*row);
        } else {
            auto parsed = Reflect::fromBridge<T>(**row);
            if (!parsed) {
                return unexpected(std::move(parsed).error());
            }
            return std::optional<T>{std::move(*parsed)};
        }
    }

private:
    struct Impl;
    explicit SqliteDatabase(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> mImpl;

    friend class Detail::SqliteStorageBackend;
};

} // namespace CloverNT::Storage
