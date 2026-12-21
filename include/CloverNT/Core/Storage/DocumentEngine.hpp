#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Storage::Detail {

struct NormalizedDocument {
    std::string          id;
    Reflect::BridgeValue document;
};

struct CompiledSqlFilter {
    std::string           whereClause;
    std::vector<SqlValue> bindings;
    bool                  requiresPostFilter{false};
};

[[nodiscard]] auto generateSortableDocumentId() -> std::string;

[[nodiscard]] auto validateCollectionName(std::string_view name) -> Expected<void>;
[[nodiscard]] auto validateFieldPath(std::string_view fieldPath) -> Expected<void>;

[[nodiscard]] auto makePhysicalTableName(std::string_view collectionName) -> std::string;
[[nodiscard]] auto makePhysicalIndexName(std::string_view collectionName, std::string_view fieldPath) -> std::string;
[[nodiscard]] auto makeSqliteJsonPathLiteral(std::string_view fieldPath) -> Expected<std::string>;

[[nodiscard]] auto normalizeDocumentForWrite(const Reflect::BridgeValue& doc, std::string_view forcedId = {})
        -> Expected<NormalizedDocument>;

[[nodiscard]] auto extractDocumentId(const Reflect::BridgeValue& doc) -> std::optional<std::string>;

[[nodiscard]] auto getNestedField(const Reflect::BridgeValue& doc, std::string_view fieldPath)
        -> const Reflect::BridgeValue*;
void setNestedField(Reflect::BridgeValue::Object& obj, std::string_view fieldPath, Reflect::BridgeValue value);
bool unsetNestedField(Reflect::BridgeValue::Object& obj, std::string_view fieldPath);

[[nodiscard]] int  compareBridgeValues(const Reflect::BridgeValue* lhs, const Reflect::BridgeValue* rhs) noexcept;
[[nodiscard]] bool bridgeValuesEqual(const Reflect::BridgeValue& lhs, const Reflect::BridgeValue& rhs) noexcept;

[[nodiscard]] auto validateFilter(const Reflect::BridgeValue& filter) -> Expected<void>;
[[nodiscard]] auto matchesFilter(const Reflect::BridgeValue& doc, const Reflect::BridgeValue& filter) -> Expected<bool>;

[[nodiscard]] auto applyPatchToDocument(const Reflect::BridgeValue& existingDoc,
                                        std::string_view            expectedId,
                                        const Reflect::BridgeValue& patch,
                                        bool&                       outModified) -> Expected<Reflect::BridgeValue>;

[[nodiscard]] auto sortAndSliceDocuments(std::vector<Reflect::BridgeValue> docs, const FindOptions& options)
        -> std::vector<Reflect::BridgeValue>;

[[nodiscard]] auto compileSqliteFilter(const Reflect::BridgeValue& filter) -> Expected<CompiledSqlFilter>;
[[nodiscard]] auto compileSqliteOrderBy(std::span<const SortField> sortFields) -> Expected<std::string>;

} // namespace CloverNT::Storage::Detail
