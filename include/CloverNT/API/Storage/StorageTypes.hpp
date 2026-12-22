#pragma once

#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Buffer.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Storage {

enum class StorageBackend : std::uint8_t {
    Sqlite = 0,
    Json   = 1,
};

[[nodiscard]] constexpr auto StorageBackendName(const StorageBackend backend) noexcept -> std::string_view {
    return backend == StorageBackend::Json ? "json" : "sqlite";
}

[[nodiscard]] constexpr auto ParseStorageBackend(const std::string_view text) noexcept
        -> std::optional<StorageBackend> {
    if (text == "sqlite") {
        return StorageBackend::Sqlite;
    }
    if (text == "json") {
        return StorageBackend::Json;
    }
    return std::nullopt;
}

enum class SortOrder : std::uint8_t {
    Asc  = 0,
    Desc = 1,
};

enum class TransactionMode : std::uint8_t {
    Deferred  = 0,
    Immediate = 1,
    Exclusive = 2,
};

struct StorageOptions {
    std::optional<StorageBackend> backend{};
    std::filesystem::path         filePath{};
    bool                          autoMigrate{true};
};

struct SortField {
    std::string field;
    SortOrder   order{SortOrder::Asc};
};

struct FindOptions {
    std::vector<SortField>     sort{};
    std::optional<std::size_t> limit{};
    std::size_t                offset{0};
};

struct IndexOptions {
    bool unique{false};
};

struct IndexInfo {
    std::string name;
    std::string field;
    bool        unique{false};
};

struct UpdateResult {
    std::uint64_t matchedCount{0};
    std::uint64_t modifiedCount{0};
};

struct SqlRunResult {
    std::int64_t changes{0};
    std::int64_t lastInsertRowid{0};
};

struct SqlValue {
    using Bytes   = std::vector<std::uint8_t>;
    using Variant = std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Bytes>;

    Variant data{nullptr};

    SqlValue() = default;
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(std::nullptr_t) noexcept : data(nullptr) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const bool v) noexcept : data(v) {}

    template <std::integral IntT>
        requires(!std::same_as<std::remove_cvref_t<IntT>, bool>)
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const IntT v) noexcept : data(static_cast<std::int64_t>(v)) {}

    template <std::floating_point FloatT>
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const FloatT v) noexcept : data(static_cast<double>(v)) {}

    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(std::string v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const std::string_view v) : data(std::string{v}) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const char* const v) : data(v != nullptr ? std::string{v} : std::string{}) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(Bytes v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const std::span<const std::uint8_t> v) : data(Bytes{v.begin(), v.end()}) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const Reflect::ByteBuffer& v) {
        if (v.alive()) {
            const auto sp = v.u8Span();
            data          = Bytes{sp.begin(), sp.end()};
        }
    }

    template <class T>
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlValue(const std::optional<T>& opt) {
        if (opt.has_value()) {
            *this = SqlValue{*opt};
        } else {
            data = nullptr;
        }
    }

    [[nodiscard]] bool isNull() const noexcept {
        return std::holds_alternative<std::nullptr_t>(data);
    }

    [[nodiscard]] CloverNT_API static auto fromBridge(const Reflect::BridgeValue& value) -> Expected<SqlValue>;
    [[nodiscard]] CloverNT_API auto        toBridge() const -> Reflect::BridgeValue;
};

using SqlPositionalParams = std::vector<SqlValue>;
using SqlNamedParams      = std::map<std::string, SqlValue, std::less<>>;

struct SqlParams {
    using Storage = std::variant<std::monostate, SqlPositionalParams, SqlNamedParams>;

    Storage data{};

    SqlParams() = default;
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlParams(SqlPositionalParams positional) noexcept : data(std::move(positional)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlParams(const std::initializer_list<SqlValue> positional) : data(SqlPositionalParams{positional}) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    SqlParams(SqlNamedParams named) noexcept : data(std::move(named)) {}

    [[nodiscard]] bool empty() const noexcept {
        if (std::holds_alternative<std::monostate>(data)) {
            return true;
        }
        if (const auto* pos = std::get_if<SqlPositionalParams>(&data)) {
            return pos->empty();
        }
        if (const auto* named = std::get_if<SqlNamedParams>(&data)) {
            return named->empty();
        }
        return true;
    }

    [[nodiscard]] CloverNT_API static auto fromBridge(const Reflect::BridgeValue& value) -> Expected<SqlParams>;
};

namespace Detail {
    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto ToBridgeOperand(const T& value) -> Reflect::BridgeValue {
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return value;
        } else {
            auto bv = Reflect::ToBridge(value);
            if (!bv) {
                throw Exception(std::move(bv).error());
            }
            return std::move(*bv);
        }
    }

    [[nodiscard]] inline auto MakeFieldOp(const std::string_view field,
                                          const std::string_view op,
                                          Reflect::BridgeValue   operand) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object inner;
        inner.emplace_back(std::string{op}, std::move(operand));
        Reflect::BridgeValue::Object outer;
        outer.emplace_back(std::string{field}, Reflect::BridgeValue{std::move(inner)});
        return Reflect::BridgeValue{std::move(outer)};
    }
} // namespace Detail

namespace Filter {
    [[nodiscard]] inline auto All() -> Reflect::BridgeValue {
        return Reflect::BridgeValue{Reflect::BridgeValue::Object{}};
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Eq(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$eq", Detail::ToBridgeOperand(value));
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Ne(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$ne", Detail::ToBridgeOperand(value));
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Gt(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$gt", Detail::ToBridgeOperand(value));
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Gte(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$gte", Detail::ToBridgeOperand(value));
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Lt(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$lt", Detail::ToBridgeOperand(value));
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Lte(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$lte", Detail::ToBridgeOperand(value));
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto In(const std::string_view field, const std::vector<T>& values) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Array arr;
        arr.reserve(values.size());
        for (const auto& item: values) {
            arr.push_back(Detail::ToBridgeOperand(item));
        }
        return Detail::MakeFieldOp(field, "$in", Reflect::BridgeValue{std::move(arr)});
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Nin(const std::string_view field, const std::vector<T>& values) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Array arr;
        arr.reserve(values.size());
        for (const auto& item: values) {
            arr.push_back(Detail::ToBridgeOperand(item));
        }
        return Detail::MakeFieldOp(field, "$nin", Reflect::BridgeValue{std::move(arr)});
    }

    [[nodiscard]] inline auto Exists(const std::string_view field, const bool present = true) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$exists", Reflect::BridgeValue{present});
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Contains(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$contains", Detail::ToBridgeOperand(value));
    }

    [[nodiscard]] inline auto StartsWith(const std::string_view field, const std::string_view prefix)
            -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$startsWith", Reflect::BridgeValue{std::string{prefix}});
    }

    [[nodiscard]] inline auto EndsWith(const std::string_view field, const std::string_view suffix)
            -> Reflect::BridgeValue {
        return Detail::MakeFieldOp(field, "$endsWith", Reflect::BridgeValue{std::string{suffix}});
    }

    [[nodiscard]] inline auto And(std::initializer_list<Reflect::BridgeValue> clauses) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object obj;
        obj.emplace_back("$and", Reflect::BridgeValue{Reflect::BridgeValue::Array{clauses}});
        return Reflect::BridgeValue{std::move(obj)};
    }

    [[nodiscard]] inline auto Or(std::initializer_list<Reflect::BridgeValue> clauses) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object obj;
        obj.emplace_back("$or", Reflect::BridgeValue{Reflect::BridgeValue::Array{clauses}});
        return Reflect::BridgeValue{std::move(obj)};
    }

    [[nodiscard]] inline auto Not(Reflect::BridgeValue clause) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object obj;
        obj.emplace_back("$not", std::move(clause));
        return Reflect::BridgeValue{std::move(obj)};
    }
} // namespace Filter

namespace Patch {
    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Set(const std::string_view field, const T& value) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object inner;
        inner.emplace_back(std::string{field}, Detail::ToBridgeOperand(value));
        Reflect::BridgeValue::Object outer;
        outer.emplace_back("$set", Reflect::BridgeValue{std::move(inner)});
        return Reflect::BridgeValue{std::move(outer)};
    }

    [[nodiscard]] inline auto Unset(const std::string_view field) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Array fields;
        fields.emplace_back(std::string{field});
        Reflect::BridgeValue::Object outer;
        outer.emplace_back("$unset", Reflect::BridgeValue{std::move(fields)});
        return Reflect::BridgeValue{std::move(outer)};
    }

    template <class NumT>
        requires(std::is_arithmetic_v<NumT> && !std::same_as<NumT, bool>)
    [[nodiscard]] auto Inc(const std::string_view field, const NumT delta) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object inner;
        inner.emplace_back(std::string{field}, Detail::ToBridgeOperand(delta));
        Reflect::BridgeValue::Object outer;
        outer.emplace_back("$inc", Reflect::BridgeValue{std::move(inner)});
        return Reflect::BridgeValue{std::move(outer)};
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Push(const std::string_view field, const T& item) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object inner;
        inner.emplace_back(std::string{field}, Detail::ToBridgeOperand(item));
        Reflect::BridgeValue::Object outer;
        outer.emplace_back("$push", Reflect::BridgeValue{std::move(inner)});
        return Reflect::BridgeValue{std::move(outer)};
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto Pull(const std::string_view field, const T& item) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object inner;
        inner.emplace_back(std::string{field}, Detail::ToBridgeOperand(item));
        Reflect::BridgeValue::Object outer;
        outer.emplace_back("$pull", Reflect::BridgeValue{std::move(inner)});
        return Reflect::BridgeValue{std::move(outer)};
    }

    [[nodiscard]] inline auto Combine(const std::initializer_list<Reflect::BridgeValue> ops) -> Reflect::BridgeValue {
        Reflect::BridgeValue::Object merged;
        for (const auto& op: ops) {
            if (!op.isObject()) {
                continue;
            }
            for (const auto& [opKey, payload]: op.asObject()) {
                bool found = false;
                for (auto& [existingKey, existingVal]: merged) {
                    if (existingKey == opKey) {
                        found = true;
                        if (existingVal.isObject() && payload.isObject()) {
                            auto& targetObj = std::get<Reflect::BridgeValue::Object>(existingVal.data);
                            for (const auto& kv: payload.asObject()) {
                                targetObj.push_back(kv);
                            }
                        } else if (existingVal.isArray() && payload.isArray()) {
                            auto& targetArr = std::get<Reflect::BridgeValue::Array>(existingVal.data);
                            for (const auto& elem: payload.asArray()) {
                                targetArr.push_back(elem);
                            }
                        }
                        break;
                    }
                }
                if (!found) {
                    merged.emplace_back(opKey, payload);
                }
            }
        }
        return Reflect::BridgeValue{std::move(merged)};
    }
} // namespace Patch

} // namespace CloverNT::Storage

template <>
struct CloverNT::Reflect::DisableAggregate<CloverNT::Storage::SqlValue> : std::true_type {};

template <>
struct CloverNT::Reflect::DisableAggregate<CloverNT::Storage::SqlParams> : std::true_type {};
