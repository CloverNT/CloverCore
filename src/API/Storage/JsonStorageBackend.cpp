#include <CloverNT/Core/Storage/DocumentEngine.hpp>
#include <CloverNT/Core/Storage/StorageBackend.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Storage::Detail {
namespace {

    class JsonStorageBackend final : public IStorageBackend {
    public:
        struct CollectionData {
            std::vector<IndexInfo>                                indexes;
            std::vector<std::string>                              order;
            std::unordered_map<std::string, Reflect::BridgeValue> docsById;
        };

        struct MemoryState {
            std::map<std::string, Reflect::BridgeValue, std::less<>> kv;
            std::map<std::string, CollectionData, std::less<>>       collections;
            std::int64_t                                             updatedAtMs{0};
        };

        JsonStorageBackend(std::filesystem::path filePath, MemoryState initialState) noexcept
            : mFilePath(std::move(filePath)), mState(std::move(initialState)) {}

        [[nodiscard]] auto backendType() const noexcept -> StorageBackend override {
            return StorageBackend::Json;
        }

        [[nodiscard]] auto filePath() const noexcept -> const std::filesystem::path& override {
            return mFilePath;
        }

        [[nodiscard]] bool isOpen() const noexcept override {
            std::lock_guard lock(mMutex);
            return mOpen;
        }

        auto close() -> Expected<void> override {
            std::lock_guard lock(mMutex);
            if (!mOpen) {
                return {};
            }
            if (mTxDepth > 0) {
                return unexpected(makeError(ErrorCategory::Storage,
                                            CommonErrorCode::InvalidState,
                                            "cannot close JSON storage while a transaction is active"));
            }
            if (mDirty) {
                if (auto flushed = persistLocked(); !flushed) {
                    return flushed;
                }
            }
            mOpen = false;
            return {};
        }

        auto reload() -> Expected<void> override {
            std::lock_guard lock(mMutex);
            auto            loaded = loadFromFile(mFilePath);
            if (!loaded) {
                return unexpected(std::move(loaded).error());
            }
            mState = std::move(*loaded);
            mDirty = false;
            mOpen  = true;
            return {};
        }

        auto flush() -> Expected<void> override {
            std::lock_guard lock(mMutex);
            return persistLocked();
        }

        [[nodiscard]] bool hasKv(const std::string_view key) const override {
            std::lock_guard lock(mMutex);
            return mState.kv.contains(key);
        }

        [[nodiscard]] auto kvKeys() const -> std::vector<std::string> override {
            std::lock_guard          lock(mMutex);
            std::vector<std::string> out;
            out.reserve(mState.kv.size());
            for (const auto& [k, _]: mState.kv) {
                out.push_back(k);
            }
            return out;
        }

        [[nodiscard]] auto getKv(const std::string_view key) const -> std::optional<Reflect::BridgeValue> override {
            std::lock_guard lock(mMutex);
            const auto      it = mState.kv.find(key);
            if (it == mState.kv.end()) {
                return std::nullopt;
            }
            return it->second;
        }

        auto setKv(const std::string_view key, const Reflect::BridgeValue& value) -> Expected<void> override {
            if (key.empty()) {
                return unexpected(makeError(
                        ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "storage key cannot be empty"));
            }
            Reflect::BridgeValue::Object wrapper;
            wrapper.emplace_back("v", value);
            auto validated = normalizeDocumentForWrite(Reflect::BridgeValue{std::move(wrapper)}, "kv");
            if (!validated) {
                return unexpected(std::move(validated).error());
            }
            const auto* cleanVal = validated->document.findField("v");

            std::lock_guard lock(mMutex);
            mState.kv.insert_or_assign(std::string{key}, cleanVal != nullptr ? *cleanVal : Reflect::BridgeValue{});
            return commitMutationLocked();
        }

        bool removeKv(const std::string_view key) override {
            std::lock_guard lock(mMutex);
            const auto      it = mState.kv.find(key);
            if (it == mState.kv.end()) {
                return false;
            }
            mState.kv.erase(it);
            (void) commitMutationLocked();
            return true;
        }

        auto clearKv() -> Expected<void> override {
            std::lock_guard lock(mMutex);
            mState.kv.clear();
            return commitMutationLocked();
        }

        auto clearAll() -> Expected<void> override {
            std::lock_guard lock(mMutex);
            mState.kv.clear();
            mState.collections.clear();
            return commitMutationLocked();
        }

        [[nodiscard]] auto listCollections() const -> Expected<std::vector<std::string>> override {
            std::lock_guard          lock(mMutex);
            std::vector<std::string> names;
            names.reserve(mState.collections.size());
            for (const auto& name: mState.collections | std::views::keys) {
                names.push_back(name);
            }
            return names;
        }

        [[nodiscard]] auto hasCollection(const std::string_view collection) const -> Expected<bool> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            std::lock_guard lock(mMutex);
            return mState.collections.contains(collection);
        }

        auto dropCollection(const std::string_view collection) -> Expected<bool> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            std::lock_guard lock(mMutex);
            const auto      it = mState.collections.find(collection);
            if (it == mState.collections.end()) {
                return false;
            }
            mState.collections.erase(it);
            if (auto persisted = commitMutationLocked(); !persisted) {
                return unexpected(std::move(persisted).error());
            }
            return true;
        }

        auto insertDoc(const std::string_view collection, const Reflect::BridgeValue& doc)
                -> Expected<std::string> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            auto norm = normalizeDocumentForWrite(doc);
            if (!norm) {
                return unexpected(std::move(norm).error());
            }

            std::lock_guard lock(mMutex);
            auto&           col = mState.collections[std::string{collection}];
            if (col.docsById.contains(norm->id)) {
                return unexpected(makeError(ErrorCategory::Storage,
                                            CommonErrorCode::AlreadyExists,
                                            "document with _id '" + norm->id + "' already exists in collection '" +
                                                    std::string{collection} + "'"));
            }
            if (auto uniqueOk = checkUniqueIndexesLocked(col, norm->document, norm->id); !uniqueOk) {
                return unexpected(std::move(uniqueOk).error());
            }
            col.order.push_back(norm->id);
            col.docsById.emplace(norm->id, std::move(norm->document));
            if (auto persisted = commitMutationLocked(); !persisted) {
                return unexpected(std::move(persisted).error());
            }
            return norm->id;
        }

        auto insertManyDocs(const std::string_view collection, const std::span<const Reflect::BridgeValue> docs)
                -> Expected<std::vector<std::string>> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            std::vector<std::string> ids;
            ids.reserve(docs.size());
            auto txRes = transaction(
                    [&]() -> Expected<void> {
                        for (const auto& doc: docs) {
                            auto id = insertDoc(collection, doc);
                            if (!id) {
                                return unexpected(std::move(id).error());
                            }
                            ids.push_back(std::move(*id));
                        }
                        return {};
                    },
                    TransactionMode::Immediate);
            if (!txRes) {
                return unexpected(std::move(txRes).error());
            }
            return ids;
        }

        auto upsertDoc(const std::string_view collection, const Reflect::BridgeValue& doc)
                -> Expected<std::string> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            auto norm = normalizeDocumentForWrite(doc);
            if (!norm) {
                return unexpected(std::move(norm).error());
            }

            std::lock_guard lock(mMutex);
            auto&           col = mState.collections[std::string{collection}];
            if (auto uniqueOk = checkUniqueIndexesLocked(col, norm->document, norm->id); !uniqueOk) {
                return unexpected(std::move(uniqueOk).error());
            }
            const auto it = col.docsById.find(norm->id);
            if (it == col.docsById.end()) {
                col.order.push_back(norm->id);
                col.docsById.emplace(norm->id, std::move(norm->document));
            } else {
                it->second = std::move(norm->document);
            }
            if (auto persisted = commitMutationLocked(); !persisted) {
                return unexpected(std::move(persisted).error());
            }
            return norm->id;
        }

        [[nodiscard]] auto findDocById(const std::string_view collection, const std::string_view id) const
                -> Expected<std::optional<Reflect::BridgeValue>> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return std::nullopt;
            }
            const auto docIt = colIt->second.docsById.find(std::string{id});
            if (docIt == colIt->second.docsById.end()) {
                return std::nullopt;
            }
            return docIt->second;
        }

        [[nodiscard]] auto findOneDoc(const std::string_view collection, const Reflect::BridgeValue& filter) const
                -> Expected<std::optional<Reflect::BridgeValue>> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            if (auto validFilter = validateFilter(filter); !validFilter) {
                return unexpected(std::move(validFilter).error());
            }
            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return std::nullopt;
            }
            for (const auto& id: colIt->second.order) {
                const auto docIt = colIt->second.docsById.find(id);
                if (docIt == colIt->second.docsById.end()) {
                    continue;
                }
                auto matched = matchesFilter(docIt->second, filter);
                if (!matched) {
                    return unexpected(std::move(matched).error());
                }
                if (*matched) {
                    return docIt->second;
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] auto findDocs(const std::string_view      collection,
                                    const Reflect::BridgeValue& filter,
                                    const FindOptions&          options) const
                -> Expected<std::vector<Reflect::BridgeValue>> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            if (auto validFilter = validateFilter(filter); !validFilter) {
                return unexpected(std::move(validFilter).error());
            }
            for (const auto& [field, _]: options.sort) {
                if (auto validSort = validateFieldPath(field); !validSort) {
                    return unexpected(std::move(validSort).error());
                }
            }

            std::lock_guard                   lock(mMutex);
            std::vector<Reflect::BridgeValue> matched;
            const auto                        colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return matched;
            }
            for (const auto& id: colIt->second.order) {
                const auto docIt = colIt->second.docsById.find(id);
                if (docIt == colIt->second.docsById.end()) {
                    continue;
                }
                auto ok = matchesFilter(docIt->second, filter);
                if (!ok) {
                    return unexpected(std::move(ok).error());
                }
                if (*ok) {
                    matched.push_back(docIt->second);
                }
            }
            return sortAndSliceDocuments(std::move(matched), options);
        }

        [[nodiscard]] auto countDocs(const std::string_view collection, const Reflect::BridgeValue& filter) const
                -> Expected<std::uint64_t> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            if (auto validFilter = validateFilter(filter); !validFilter) {
                return unexpected(std::move(validFilter).error());
            }
            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return std::uint64_t{0};
            }
            if (filter.isNull() || (filter.isObject() && filter.asObject().empty())) {
                return colIt->second.docsById.size();
            }
            std::uint64_t total = 0;
            for (const auto& id: colIt->second.order) {
                const auto docIt = colIt->second.docsById.find(id);
                if (docIt == colIt->second.docsById.end()) {
                    continue;
                }
                if (auto ok = matchesFilter(docIt->second, filter); ok && *ok) {
                    ++total;
                }
            }
            return total;
        }

        [[nodiscard]] auto existsDoc(const std::string_view collection, const Reflect::BridgeValue& filter) const
                -> Expected<bool> override {
            auto found = findOneDoc(collection, filter);
            if (!found) {
                return unexpected(std::move(found).error());
            }
            return found->has_value();
        }

        auto updateDocById(const std::string_view      collection,
                           const std::string_view      id,
                           const Reflect::BridgeValue& patch) -> Expected<bool> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return false;
            }
            const auto docIt = colIt->second.docsById.find(std::string{id});
            if (docIt == colIt->second.docsById.end()) {
                return false;
            }
            bool modified = false;
            auto updated  = applyPatchToDocument(docIt->second, id, patch, modified);
            if (!updated) {
                return unexpected(std::move(updated).error());
            }
            if (modified) {
                if (auto uniqueOk = checkUniqueIndexesLocked(colIt->second, *updated, id); !uniqueOk) {
                    return unexpected(std::move(uniqueOk).error());
                }
                docIt->second = std::move(*updated);
                if (auto persisted = commitMutationLocked(); !persisted) {
                    return unexpected(std::move(persisted).error());
                }
            }
            return true;
        }

        auto updateOneDoc(const std::string_view      collection,
                          const Reflect::BridgeValue& filter,
                          const Reflect::BridgeValue& patch) -> Expected<UpdateResult> override {
            return updateMatchingImpl(collection, filter, patch, /*singleOnly=*/true);
        }

        auto updateManyDocs(const std::string_view      collection,
                            const Reflect::BridgeValue& filter,
                            const Reflect::BridgeValue& patch) -> Expected<UpdateResult> override {
            return updateMatchingImpl(collection, filter, patch, /*singleOnly=*/false);
        }

        auto replaceDocById(const std::string_view      collection,
                            const std::string_view      id,
                            const Reflect::BridgeValue& doc) -> Expected<bool> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            auto norm = normalizeDocumentForWrite(doc, id);
            if (!norm) {
                return unexpected(std::move(norm).error());
            }

            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return false;
            }
            const auto docIt = colIt->second.docsById.find(std::string{id});
            if (docIt == colIt->second.docsById.end()) {
                return false;
            }
            if (auto uniqueOk = checkUniqueIndexesLocked(colIt->second, norm->document, id); !uniqueOk) {
                return unexpected(std::move(uniqueOk).error());
            }
            docIt->second = std::move(norm->document);
            if (auto persisted = commitMutationLocked(); !persisted) {
                return unexpected(std::move(persisted).error());
            }
            return true;
        }

        auto deleteDocById(const std::string_view collection, const std::string_view id) -> Expected<bool> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return false;
            }
            const auto docIt = colIt->second.docsById.find(std::string{id});
            if (docIt == colIt->second.docsById.end()) {
                return false;
            }
            colIt->second.docsById.erase(docIt);
            std::erase(colIt->second.order, id);
            if (auto persisted = commitMutationLocked(); !persisted) {
                return unexpected(std::move(persisted).error());
            }
            return true;
        }

        auto deleteOneDoc(const std::string_view collection, const Reflect::BridgeValue& filter)
                -> Expected<bool> override {
            auto count = deleteMatchingImpl(collection, filter, /*singleOnly=*/true);
            if (!count) {
                return unexpected(std::move(count).error());
            }
            return *count > 0;
        }

        auto deleteManyDocs(const std::string_view collection, const Reflect::BridgeValue& filter)
                -> Expected<std::uint64_t> override {
            return deleteMatchingImpl(collection, filter, /*singleOnly=*/false);
        }

        auto clearCollection(const std::string_view collection) -> Expected<void> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return valid;
            }
            std::lock_guard lock(mMutex);
            if (const auto colIt = mState.collections.find(collection); colIt != mState.collections.end()) {
                colIt->second.docsById.clear();
                colIt->second.order.clear();
                return commitMutationLocked();
            }
            return {};
        }

        auto ensureIndex(const std::string_view collection, const std::string_view field, const IndexOptions& options)
                -> Expected<void> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return valid;
            }
            if (auto validField = validateFieldPath(field); !validField) {
                return validField;
            }

            std::lock_guard lock(mMutex);
            auto&           col = mState.collections[std::string{collection}];
            if (options.unique) {
                std::vector<const Reflect::BridgeValue*> seenValues;
                for (const auto& id: col.order) {
                    const auto docIt = col.docsById.find(id);
                    if (docIt == col.docsById.end()) {
                        continue;
                    }
                    const auto* val = getNestedField(docIt->second, field);
                    if (val == nullptr || val->isNull()) {
                        continue;
                    }
                    for (const auto* prev: seenValues) {
                        if (bridgeValuesEqual(*prev, *val)) {
                            return unexpected(makeError(ErrorCategory::Storage,
                                                        CommonErrorCode::AlreadyExists,
                                                        "cannot create unique index on '" + std::string{field} +
                                                                "': duplicate values exist"));
                        }
                    }
                    seenValues.push_back(val);
                }
            }

            const std::string idxName = makePhysicalIndexName(collection, field);
            for (auto& existing: col.indexes) {
                if (existing.field == field) {
                    existing.name   = idxName;
                    existing.unique = options.unique;
                    return commitMutationLocked();
                }
            }
            col.indexes.push_back(IndexInfo{
                    .name   = idxName,
                    .field  = std::string{field},
                    .unique = options.unique,
            });
            return commitMutationLocked();
        }

        auto dropIndex(const std::string_view collection, const std::string_view field) -> Expected<bool> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            if (auto validField = validateFieldPath(field); !validField) {
                return unexpected(std::move(validField).error());
            }
            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return false;
            }
            const auto removed =
                    std::erase_if(colIt->second.indexes, [&](const IndexInfo& info) { return info.field == field; });
            if (removed == 0) {
                return false;
            }
            if (auto persisted = commitMutationLocked(); !persisted) {
                return unexpected(std::move(persisted).error());
            }
            return true;
        }

        [[nodiscard]] auto listIndexes(const std::string_view collection) const
                -> Expected<std::vector<IndexInfo>> override {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return std::vector<IndexInfo>{};
            }
            return colIt->second.indexes;
        }

        auto transaction(const std::function<Expected<void>()>& fn, TransactionMode) -> Expected<void> override {
            if (!fn) {
                return {};
            }
            std::lock_guard lock(mMutex);
            MemoryState     backupState = mState;
            const bool      backupDirty = mDirty;
            ++mTxDepth;

            try {
                auto outcome = fn();
                if (!outcome) {
                    --mTxDepth;
                    mState = std::move(backupState);
                    mDirty = backupDirty;
                    return outcome;
                }
            } catch (...) {
                --mTxDepth;
                mState = std::move(backupState);
                mDirty = backupDirty;
                throw;
            }

            --mTxDepth;
            if (mTxDepth == 0 && mDirty) {
                if (auto persisted = persistLocked(); !persisted) {
                    mState = std::move(backupState);
                    mDirty = backupDirty;
                    return persisted;
                }
            }
            return {};
        }

        [[nodiscard]] auto sqliteDatabase() -> Expected<std::shared_ptr<SqliteDatabase>> override {
            return unexpected(makeError(ErrorCategory::Storage,
                                        CommonErrorCode::Unsupported,
                                        "raw SQLite database access is unavailable on a JSON-backed PluginStorage"));
        }

        [[nodiscard]] auto exportSnapshot() -> Expected<StorageSnapshot> override {
            std::lock_guard lock(mMutex);
            return toSnapshotLocked();
        }

        auto importSnapshot(const StorageSnapshot& snap) -> Expected<void> override {
            std::lock_guard lock(mMutex);
            auto            converted = stateFromSnapshot(snap);
            if (!converted) {
                return unexpected(std::move(converted).error());
            }
            mState = std::move(*converted);
            if (mState.updatedAtMs <= 0) {
                mState.updatedAtMs = nowUnixMs();
            }
            return persistLocked();
        }

        [[nodiscard]] static auto stateFromSnapshot(const StorageSnapshot& snap) -> Expected<MemoryState> {
            MemoryState st;
            st.kv          = snap.kv;
            st.updatedAtMs = snap.updatedAtMs;
            for (const auto& [colName, colSnap]: snap.collections) {
                if (auto valid = validateCollectionName(colName); !valid) {
                    return unexpected(std::move(valid).error());
                }
                CollectionData col;
                col.indexes = colSnap.indexes;
                col.order.reserve(colSnap.documents.size());
                for (const auto& doc: colSnap.documents) {
                    auto norm = normalizeDocumentForWrite(doc);
                    if (!norm) {
                        return unexpected(std::move(norm).error());
                    }
                    if (!col.docsById.contains(norm->id)) {
                        col.order.push_back(norm->id);
                    }
                    col.docsById.insert_or_assign(norm->id, std::move(norm->document));
                }
                st.collections.insert_or_assign(colName, std::move(col));
            }
            return st;
        }

        [[nodiscard]] static auto loadFromFile(const std::filesystem::path& path) -> Expected<MemoryState> {
            if (std::error_code ec; !std::filesystem::exists(path, ec) || ec) {
                return MemoryState{};
            }
            auto rawJson = readJsonObject(path);
            if (!rawJson) {
                return unexpected(std::move(rawJson).error());
            }
            auto snap = jsonToSnapshot(*rawJson);
            if (!snap) {
                return unexpected(std::move(snap).error());
            }
            return stateFromSnapshot(*snap);
        }

    private:
        [[nodiscard]] auto toSnapshotLocked() const -> StorageSnapshot {
            StorageSnapshot snap;
            snap.kv          = mState.kv;
            snap.updatedAtMs = mState.updatedAtMs;
            for (const auto& [colName, col]: mState.collections) {
                CollectionSnapshot colSnap;
                colSnap.indexes = col.indexes;
                colSnap.documents.reserve(col.order.size());
                for (const auto& id: col.order) {
                    if (const auto docIt = col.docsById.find(id); docIt != col.docsById.end()) {
                        colSnap.documents.push_back(docIt->second);
                    }
                }
                snap.collections.insert_or_assign(colName, std::move(colSnap));
            }
            return snap;
        }

        auto persistLocked() -> Expected<void> {
            const auto snap = toSnapshotLocked();
            auto       res  = writeJsonAtomic(mFilePath, snapshotToJson(snap));
            if (res) {
                mDirty = false;
            }
            return res;
        }

        auto commitMutationLocked() -> Expected<void> {
            mState.updatedAtMs = nowUnixMs();
            mDirty             = true;
            if (mTxDepth > 0) {
                return {};
            }
            return persistLocked();
        }

        [[nodiscard]] static auto checkUniqueIndexesLocked(const CollectionData&       col,
                                                           const Reflect::BridgeValue& candidateDoc,
                                                           const std::string_view      selfId) -> Expected<void> {
            for (const auto& idx: col.indexes) {
                if (!idx.unique) {
                    continue;
                }
                const auto* candidateVal = getNestedField(candidateDoc, idx.field);
                if (candidateVal == nullptr || candidateVal->isNull()) {
                    continue;
                }
                for (const auto& [otherId, otherDoc]: col.docsById) {
                    if (otherId == selfId) {
                        continue;
                    }
                    const auto* otherVal = getNestedField(otherDoc, idx.field);
                    if (otherVal != nullptr && !otherVal->isNull() && bridgeValuesEqual(*otherVal, *candidateVal)) {
                        return unexpected(makeError(ErrorCategory::Storage,
                                                    CommonErrorCode::AlreadyExists,
                                                    "unique index constraint failed on field '" + idx.field + "'"));
                    }
                }
            }
            return {};
        }

        auto updateMatchingImpl(const std::string_view      collection,
                                const Reflect::BridgeValue& filter,
                                const Reflect::BridgeValue& patch,
                                const bool                  singleOnly) -> Expected<UpdateResult> {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            if (auto validFilter = validateFilter(filter); !validFilter) {
                return unexpected(std::move(validFilter).error());
            }

            UpdateResult result{};
            auto         txRes = transaction(
                    [&]() -> Expected<void> {
                        const auto colIt = mState.collections.find(collection);
                        if (colIt == mState.collections.end()) {
                            return {};
                        }
                        bool anyModified = false;
                        for (const auto& id: colIt->second.order) {
                            const auto docIt = colIt->second.docsById.find(id);
                            if (docIt == colIt->second.docsById.end()) {
                                continue;
                            }
                            auto matched = matchesFilter(docIt->second, filter);
                            if (!matched) {
                                return unexpected(std::move(matched).error());
                            }
                            if (!*matched) {
                                continue;
                            }
                            ++result.matchedCount;
                            bool modified = false;
                            auto updated  = applyPatchToDocument(docIt->second, id, patch, modified);
                            if (!updated) {
                                return unexpected(std::move(updated).error());
                            }
                            if (modified) {
                                if (auto uniqueOk = checkUniqueIndexesLocked(colIt->second, *updated, id); !uniqueOk) {
                                    return unexpected(std::move(uniqueOk).error());
                                }
                                docIt->second = std::move(*updated);
                                ++result.modifiedCount;
                                anyModified = true;
                            }
                            if (singleOnly) {
                                break;
                            }
                        }
                        if (anyModified) {
                            return commitMutationLocked();
                        }
                        return {};
                    },
                    TransactionMode::Immediate);
            if (!txRes) {
                return unexpected(std::move(txRes).error());
            }
            return result;
        }

        auto deleteMatchingImpl(const std::string_view      collection,
                                const Reflect::BridgeValue& filter,
                                const bool                  singleOnly) -> Expected<std::uint64_t> {
            if (auto valid = validateCollectionName(collection); !valid) {
                return unexpected(std::move(valid).error());
            }
            if (auto validFilter = validateFilter(filter); !validFilter) {
                return unexpected(std::move(validFilter).error());
            }

            std::lock_guard lock(mMutex);
            const auto      colIt = mState.collections.find(collection);
            if (colIt == mState.collections.end()) {
                return std::uint64_t{0};
            }
            std::vector<std::string> toErase;
            for (const auto& id: colIt->second.order) {
                const auto docIt = colIt->second.docsById.find(id);
                if (docIt == colIt->second.docsById.end()) {
                    continue;
                }
                auto matched = matchesFilter(docIt->second, filter);
                if (!matched) {
                    return unexpected(std::move(matched).error());
                }
                if (*matched) {
                    toErase.push_back(id);
                    if (singleOnly) {
                        break;
                    }
                }
            }
            if (toErase.empty()) {
                return std::uint64_t{0};
            }
            for (const auto& id: toErase) {
                colIt->second.docsById.erase(id);
                std::erase(colIt->second.order, id);
            }
            if (auto persisted = commitMutationLocked(); !persisted) {
                return unexpected(std::move(persisted).error());
            }
            return toErase.size();
        }

        std::filesystem::path        mFilePath;
        mutable std::recursive_mutex mMutex;
        MemoryState                  mState;
        bool                         mOpen{true};
        bool                         mDirty{false};
        std::size_t                  mTxDepth{0};
    };

} // namespace

auto createJsonStorageBackend(std::filesystem::path filePath, std::filesystem::path legacyFallbackPath)
        -> Expected<std::unique_ptr<IStorageBackend>> {
    std::error_code       ec;
    std::filesystem::path sourcePath = filePath;
    if ((!std::filesystem::exists(filePath, ec) || ec) && !legacyFallbackPath.empty() &&
        std::filesystem::exists(legacyFallbackPath, ec) && !ec) {
        sourcePath = legacyFallbackPath;
    }
    auto loaded = JsonStorageBackend::loadFromFile(sourcePath);
    if (!loaded) {
        return unexpected(std::move(loaded).error());
    }
    return std::make_unique<JsonStorageBackend>(std::move(filePath), std::move(*loaded));
}

} // namespace CloverNT::Storage::Detail
