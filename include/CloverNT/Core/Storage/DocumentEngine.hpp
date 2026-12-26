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

namespace CloverNT::Core::Storage {

struct NormalizedDocument {
    std::string          id;
    Reflect::BridgeValue document;
};

struct CompiledSqlFilter {
    std::string                              whereClause;
    std::vector<CloverNT::Storage::SqlValue> bindings;
    bool                                     requiresPostFilter{false};
};

[[nodiscard]] auto GenerateSortableDocumentId() -> std::string;

[[nodiscard]] auto ValidateCollectionName(std::string_view name) -> Expected<void>;
[[nodiscard]] auto ValidateFieldPath(std::string_view fieldPath) -> Expected<void>;

[[nodiscard]] auto MakePhysicalTableName(std::string_view collectionName) -> std::string;
[[nodiscard]] auto MakePhysicalIndexName(std::string_view collectionName, std::string_view fieldPath) -> std::string;
[[nodiscard]] auto MakeSqliteJsonPathLiteral(std::string_view fieldPath) -> Expected<std::string>;

[[nodiscard]] auto NormalizeDocumentForWrite(const Reflect::BridgeValue& doc, std::string_view forcedId = {})
        -> Expected<NormalizedDocument>;

[[nodiscard]] auto ExtractDocumentId(const Reflect::BridgeValue& doc) -> std::optional<std::string>;

[[nodiscard]] auto GetNestedField(const Reflect::BridgeValue& doc, std::string_view fieldPath)
        -> const Reflect::BridgeValue*;
void SetNestedField(Reflect::BridgeValue::Object& obj, std::string_view fieldPath, Reflect::BridgeValue value);
bool UnsetNestedField(Reflect::BridgeValue::Object& obj, std::string_view fieldPath);

[[nodiscard]] int  CompareBridgeValues(const Reflect::BridgeValue* lhs, const Reflect::BridgeValue* rhs) noexcept;
[[nodiscard]] bool BridgeValuesEqual(const Reflect::BridgeValue& lhs, const Reflect::BridgeValue& rhs) noexcept;

[[nodiscard]] auto ValidateFilter(const Reflect::BridgeValue& filter) -> Expected<void>;
[[nodiscard]] auto MatchesFilter(const Reflect::BridgeValue& doc, const Reflect::BridgeValue& filter) -> Expected<bool>;

[[nodiscard]] auto ApplyPatchToDocument(const Reflect::BridgeValue& existingDoc,
                                        std::string_view            expectedId,
                                        const Reflect::BridgeValue& patch,
                                        bool&                       outModified) -> Expected<Reflect::BridgeValue>;

[[nodiscard]] auto SortAndSliceDocuments(std::vector<Reflect::BridgeValue>     docs,
                                         const CloverNT::Storage::FindOptions& options)
        -> std::vector<Reflect::BridgeValue>;

[[nodiscard]] auto CompileSqliteFilter(const Reflect::BridgeValue& filter) -> Expected<CompiledSqlFilter>;
[[nodiscard]] auto CompileSqliteOrderBy(std::span<const CloverNT::Storage::SortField> sortFields)
        -> Expected<std::string>;

} // namespace CloverNT::Core::Storage
