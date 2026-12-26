#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Storage {
class SqliteDatabase;
}

namespace CloverNT::Core::Storage {

class ISqliteStorageProvider {
public:
    virtual ~ISqliteStorageProvider() = default;

    [[nodiscard]] virtual auto sqliteDatabase() -> Expected<std::shared_ptr<CloverNT::Storage::SqliteDatabase>> = 0;
};

class IStorageBackend {
public:
    IStorageBackend()                                  = default;
    virtual ~IStorageBackend()                         = default;
    IStorageBackend(const IStorageBackend&)            = delete;
    IStorageBackend& operator=(const IStorageBackend&) = delete;

    [[nodiscard]] virtual auto backendType() const noexcept -> CloverNT::Storage::StorageBackend = 0;
    [[nodiscard]] virtual auto filePath() const noexcept -> const std::filesystem::path&         = 0;
    [[nodiscard]] virtual bool isOpen() const noexcept                                           = 0;

    virtual auto close() -> Expected<void>  = 0;
    virtual auto reload() -> Expected<void> = 0;
    virtual auto flush() -> Expected<void>  = 0;

    [[nodiscard]] virtual bool hasKv(std::string_view key) const                                                = 0;
    [[nodiscard]] virtual auto kvKeys() const -> std::vector<std::string>                                       = 0;
    [[nodiscard]] virtual auto getKv(std::string_view key) const -> std::optional<Reflect::BridgeValue>         = 0;
    virtual auto               setKv(std::string_view key, const Reflect::BridgeValue& value) -> Expected<void> = 0;
    [[nodiscard]] virtual bool removeKv(std::string_view key)                                                   = 0;
    virtual auto               clearKv() -> Expected<void>                                                      = 0;
    virtual auto               clearAll() -> Expected<void>                                                     = 0;

    [[nodiscard]] virtual auto listCollections() const -> Expected<std::vector<std::string>>      = 0;
    [[nodiscard]] virtual auto hasCollection(std::string_view collection) const -> Expected<bool> = 0;
    virtual auto               dropCollection(std::string_view collection) -> Expected<bool>      = 0;

    virtual auto insertDoc(std::string_view collection, const Reflect::BridgeValue& doc) -> Expected<std::string> = 0;
    virtual auto insertManyDocs(std::string_view collection, std::span<const Reflect::BridgeValue> docs)
            -> Expected<std::vector<std::string>>                                                                 = 0;
    virtual auto upsertDoc(std::string_view collection, const Reflect::BridgeValue& doc) -> Expected<std::string> = 0;

    [[nodiscard]] virtual auto findDocById(std::string_view collection, std::string_view id) const
            -> Expected<std::optional<Reflect::BridgeValue>> = 0;
    [[nodiscard]] virtual auto findOneDoc(std::string_view collection, const Reflect::BridgeValue& filter) const
            -> Expected<std::optional<Reflect::BridgeValue>> = 0;
    [[nodiscard]] virtual auto findDocs(std::string_view                      collection,
                                        const Reflect::BridgeValue&           filter,
                                        const CloverNT::Storage::FindOptions& options) const
            -> Expected<std::vector<Reflect::BridgeValue>> = 0;

    [[nodiscard]] virtual auto countDocs(std::string_view collection, const Reflect::BridgeValue& filter) const
            -> Expected<std::uint64_t> = 0;
    [[nodiscard]] virtual auto existsDoc(std::string_view collection, const Reflect::BridgeValue& filter) const
            -> Expected<bool> = 0;

    virtual auto updateDocById(std::string_view collection, std::string_view id, const Reflect::BridgeValue& patch)
            -> Expected<bool>                                                                                   = 0;
    virtual auto updateOneDoc(std::string_view            collection,
                              const Reflect::BridgeValue& filter,
                              const Reflect::BridgeValue& patch) -> Expected<CloverNT::Storage::UpdateResult>   = 0;
    virtual auto updateManyDocs(std::string_view            collection,
                                const Reflect::BridgeValue& filter,
                                const Reflect::BridgeValue& patch) -> Expected<CloverNT::Storage::UpdateResult> = 0;
    virtual auto replaceDocById(std::string_view collection, std::string_view id, const Reflect::BridgeValue& doc)
            -> Expected<bool> = 0;

    virtual auto deleteDocById(std::string_view collection, std::string_view id) -> Expected<bool>               = 0;
    virtual auto deleteOneDoc(std::string_view collection, const Reflect::BridgeValue& filter) -> Expected<bool> = 0;
    virtual auto deleteManyDocs(std::string_view collection, const Reflect::BridgeValue& filter)
            -> Expected<std::uint64_t>                                          = 0;
    virtual auto clearCollection(std::string_view collection) -> Expected<void> = 0;

    virtual auto               ensureIndex(std::string_view                       collection,
                                           std::string_view                       field,
                                           const CloverNT::Storage::IndexOptions& options) -> Expected<void>    = 0;
    virtual auto               dropIndex(std::string_view collection, std::string_view field) -> Expected<bool> = 0;
    [[nodiscard]] virtual auto listIndexes(std::string_view collection) const
            -> Expected<std::vector<CloverNT::Storage::IndexInfo>> = 0;

    virtual auto transaction(const std::function<Expected<void>()>& fn, CloverNT::Storage::TransactionMode mode)
            -> Expected<void> = 0;

    [[nodiscard]] virtual auto exportSnapshot() -> Expected<StorageSnapshot>                 = 0;
    virtual auto               importSnapshot(const StorageSnapshot& snap) -> Expected<void> = 0;
};

[[nodiscard]] auto CreateJsonStorageBackend(std::filesystem::path filePath,
                                            std::filesystem::path legacyFallbackPath = {})
        -> Expected<std::unique_ptr<IStorageBackend>>;

[[nodiscard]] auto CreateSqliteStorageBackend(const std::filesystem::path& filePath)
        -> Expected<std::unique_ptr<IStorageBackend>>;

[[nodiscard]] auto OpenManagedBackendWithMigration(std::string_view                         pluginName,
                                                   const CloverNT::Storage::StorageOptions& options)
        -> Expected<std::unique_ptr<IStorageBackend>>;

} // namespace CloverNT::Core::Storage
