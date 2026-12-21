#pragma once
#include <CloverNT/API/Storage/Collection.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/API/Storage/SqliteDatabase.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

using JsStorageBackend  = JsStringEnum<Storage::StorageBackend>;
using JsSortOrder       = JsStringEnum<Storage::SortOrder>;
using JsTransactionMode = JsStringEnum<Storage::TransactionMode>;

struct StorageOpenOptionsDto {
    std::optional<JsStorageBackend> backend;
    std::optional<std::string>      path;
    std::optional<bool>             autoMigrate;
};

struct StorageSortFieldDto {
    std::string                field;
    std::optional<JsSortOrder> order;
};

using JsSortShorthandMap = std::map<std::string, std::variant<double, JsSortOrder>>;

struct StorageFindOptionsDto {
    std::optional<std::variant<std::vector<StorageSortFieldDto>, JsSortShorthandMap>> sort;
    std::optional<double>                                                             limit;
    std::optional<double>                                                             offset;
};

struct StorageIndexOptionsDto {
    std::optional<bool> unique;
};

struct StorageIndexInfoDto {
    std::string name;
    std::string field;
    bool        unique{false};
};

struct StorageUpdateResultDto {
    double matchedCount{0.0};
    double modifiedCount{0.0};
};

struct SqliteRunResultDto {
    double changes{0.0};
    double lastInsertRowid{0.0};
};

class StorageCollectionApi : public Alka::Trackable {
public:
    explicit StorageCollectionApi(std::shared_ptr<Storage::RawCollection> collection) noexcept
        : mCollection(std::move(collection)) {}

    [[nodiscard]] auto name() const -> std::string;

    auto insert(const Alka::CallInfo& call, Alka::Value doc) -> std::string;
    auto insertMany(const Alka::CallInfo& call, std::vector<Alka::Value> docs) -> std::vector<std::string>;
    auto upsert(const Alka::CallInfo& call, Alka::Value doc) -> std::string;

    [[nodiscard]] auto findById(const Alka::CallInfo& call, std::string id) const -> Alka::Value;
    [[nodiscard]] auto findOne(const Alka::CallInfo& call, std::optional<Alka::Value> filter = std::nullopt) const
            -> Alka::Value;
    [[nodiscard]] auto find(const Alka::CallInfo&                call,
                            std::optional<Alka::Value>           filter  = std::nullopt,
                            std::optional<StorageFindOptionsDto> options = std::nullopt) const
            -> std::vector<Alka::Value>;

    [[nodiscard]] auto count(const Alka::CallInfo& call, std::optional<Alka::Value> filter = std::nullopt) const
            -> double;
    [[nodiscard]] bool exists(const Alka::CallInfo& call, std::optional<Alka::Value> filter = std::nullopt) const;

    bool updateById(const Alka::CallInfo& call, std::string id, Alka::Value patch);
    auto updateOne(const Alka::CallInfo& call, Alka::Value filter, Alka::Value patch) -> StorageUpdateResultDto;
    auto updateMany(const Alka::CallInfo& call, Alka::Value filter, Alka::Value patch) -> StorageUpdateResultDto;
    bool replaceById(const Alka::CallInfo& call, std::string id, Alka::Value doc);

    bool deleteById(std::string id);
    bool deleteOne(const Alka::CallInfo& call, Alka::Value filter);
    auto deleteMany(const Alka::CallInfo& call, Alka::Value filter) -> double;
    void clear();

    void               ensureIndex(std::string field, std::optional<StorageIndexOptionsDto> options = std::nullopt);
    bool               dropIndex(std::string field);
    [[nodiscard]] auto indexes() const -> std::vector<StorageIndexInfoDto>;

private:
    std::shared_ptr<Storage::RawCollection> mCollection;
};

class SqliteDatabaseApi : public Alka::Trackable {
public:
    explicit SqliteDatabaseApi(std::shared_ptr<Storage::SqliteDatabase> db) noexcept : mDb(std::move(db)) {}

    void setDatabase(std::shared_ptr<Storage::SqliteDatabase> db) noexcept {
        std::lock_guard lock(mMutex);
        mDb = std::move(db);
    }

    [[nodiscard]] auto database() const -> std::shared_ptr<Storage::SqliteDatabase> {
        std::lock_guard lock(mMutex);
        return mDb;
    }

    [[nodiscard]] auto filePath() const -> std::string;
    [[nodiscard]] bool isOpen() const;
    [[nodiscard]] bool isReadOnly() const;

    void exec(std::string sql);
    auto run(const Alka::CallInfo& call, std::string sql, std::optional<Alka::Value> params = std::nullopt)
            -> SqliteRunResultDto;

    [[nodiscard]] auto query(const Alka::CallInfo&      call,
                             std::string                sql,
                             std::optional<Alka::Value> params = std::nullopt) const -> std::vector<Alka::Value>;
    [[nodiscard]] auto queryOne(const Alka::CallInfo&      call,
                                std::string                sql,
                                std::optional<Alka::Value> params = std::nullopt) const -> Alka::Value;

    auto transaction(const Alka::CallInfo&            call,
                     JsEventCallback                  fn,
                     std::optional<JsTransactionMode> mode = std::nullopt) -> Alka::Value;

    void checkpoint();
    void close();

private:
    mutable std::mutex                       mMutex;
    std::shared_ptr<Storage::SqliteDatabase> mDb;
};

class PluginStorageApi : public Alka::Trackable {
public:
    explicit PluginStorageApi(std::shared_ptr<Storage::PluginStorage> storage) noexcept
        : mStorage(std::move(storage)) {}

    [[nodiscard]] auto underlying() const noexcept -> const std::shared_ptr<Storage::PluginStorage>& {
        return mStorage;
    }

    [[nodiscard]] auto filePath() const -> std::string;
    [[nodiscard]] auto backend() const -> JsStorageBackend;
    [[nodiscard]] bool isOpen() const;

    [[nodiscard]] bool has(std::string key) const;
    [[nodiscard]] auto keys() const -> std::vector<std::string>;
    [[nodiscard]] auto get(const Alka::CallInfo&      call,
                           std::string                key,
                           std::optional<Alka::Value> fallback = std::nullopt) const -> Alka::Value;
    void               set(const Alka::CallInfo& call, std::string key, Alka::Value value);
    [[nodiscard]] bool remove(std::string key);
    void               clear();
    void               clearAll();
    void               reload();
    void               flush();
    void               close();

    [[nodiscard]] auto collection(std::string name) -> StorageCollectionApi&;
    [[nodiscard]] auto collections() const -> std::vector<std::string>;
    [[nodiscard]] bool hasCollection(std::string name) const;
    bool               dropCollection(std::string name);

    auto transaction(const Alka::CallInfo&            call,
                     JsEventCallback                  fn,
                     std::optional<JsTransactionMode> mode = std::nullopt) -> Alka::Value;

    [[nodiscard]] auto sqlite() -> SqliteDatabaseApi*;

private:
    std::shared_ptr<Storage::PluginStorage>                                mStorage;
    mutable std::mutex                                                     mSubApisMutex;
    std::unordered_map<std::string, std::unique_ptr<StorageCollectionApi>> mCollections;
    std::unique_ptr<SqliteDatabaseApi>                                     mSqliteApi;
};

class PluginConfigApi : public Alka::Trackable {
public:
    PluginConfigApi(std::shared_ptr<Storage::RawPluginConfig> config,
                    std::optional<Reflect::BridgeValue>       defaults = std::nullopt) noexcept
        : mConfig(std::move(config)), mDefaults(std::move(defaults)) {}

    void setDefaults(Reflect::BridgeValue defaults);

    [[nodiscard]] auto filePath() const -> std::string;
    [[nodiscard]] auto all(const Alka::CallInfo& call) const -> Alka::Value;
    [[nodiscard]] auto get(const Alka::CallInfo&      call,
                           std::string                key,
                           std::optional<Alka::Value> fallback = std::nullopt) const -> Alka::Value;
    void               set(const Alka::CallInfo& call, std::string key, Alka::Value value);
    void               patch(const Alka::CallInfo& call, Alka::Value partial);
    void               reload();
    void               save();

private:
    std::shared_ptr<Storage::RawPluginConfig> mConfig;
    std::optional<Reflect::BridgeValue>       mDefaults;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::StorageOpenOptionsDto>
    : Record<CloverNT::Core::Modules::bridge::StorageOpenOptionsDto, "StorageOpenOptions"> {
    using T                   = CloverNT::Core::Modules::bridge::StorageOpenOptionsDto;
    static constexpr auto doc = "Options for opening or switching a plugin storage instance.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::backend>(), Alka::prop<&T::path>(), Alka::prop<&T::autoMigrate>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::StorageSortFieldDto>
    : Record<CloverNT::Core::Modules::bridge::StorageSortFieldDto, "StorageSortField"> {
    using T                       = CloverNT::Core::Modules::bridge::StorageSortFieldDto;
    static constexpr auto doc     = "Single field ordering specification for collection queries.";
    static constexpr auto members = Alka::members(Alka::prop<&T::field>(), Alka::prop<&T::order>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::StorageFindOptionsDto>
    : Record<CloverNT::Core::Modules::bridge::StorageFindOptionsDto, "StorageFindOptions"> {
    using T                   = CloverNT::Core::Modules::bridge::StorageFindOptionsDto;
    static constexpr auto doc = "Sorting and pagination options for collection queries.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::sort>(), Alka::prop<&T::limit>(), Alka::prop<&T::offset>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::StorageIndexOptionsDto>
    : Record<CloverNT::Core::Modules::bridge::StorageIndexOptionsDto, "StorageIndexOptions"> {
    using T                       = CloverNT::Core::Modules::bridge::StorageIndexOptionsDto;
    static constexpr auto doc     = "Options for creating a secondary index on a collection field.";
    static constexpr auto members = Alka::members(Alka::prop<&T::unique>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::StorageIndexInfoDto>
    : Record<CloverNT::Core::Modules::bridge::StorageIndexInfoDto, "StorageIndexInfo"> {
    using T                   = CloverNT::Core::Modules::bridge::StorageIndexInfoDto;
    static constexpr auto doc = "Metadata describing an index on a storage collection.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::name>(), Alka::prop<&T::field>(), Alka::prop<&T::unique>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::StorageUpdateResultDto>
    : Record<CloverNT::Core::Modules::bridge::StorageUpdateResultDto, "StorageUpdateResult"> {
    using T                       = CloverNT::Core::Modules::bridge::StorageUpdateResultDto;
    static constexpr auto doc     = "Summary counts returned by collection update operations.";
    static constexpr auto members = Alka::members(Alka::prop<&T::matchedCount>(), Alka::prop<&T::modifiedCount>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::SqliteRunResultDto>
    : Record<CloverNT::Core::Modules::bridge::SqliteRunResultDto, "SqliteRunResult"> {
    using T                       = CloverNT::Core::Modules::bridge::SqliteRunResultDto;
    static constexpr auto doc     = "Outcome of a parameterized SQLite write statement.";
    static constexpr auto members = Alka::members(Alka::prop<&T::changes>(), Alka::prop<&T::lastInsertRowid>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::StorageCollectionApi>
    : Class<CloverNT::Core::Modules::bridge::StorageCollectionApi, "StorageCollection"> {
    using C                       = CloverNT::Core::Modules::bridge::StorageCollectionApi;
    static constexpr auto doc     = "Schema-free document collection supporting unified CRUD across SQLite and JSON.";
    static constexpr auto members = Alka::members(Alka::prop<"name", &C::name>(readonly),
                                                  Alka::method<&C::insert>(arg("doc")),
                                                  Alka::method<&C::insertMany>(arg("docs")),
                                                  Alka::method<&C::upsert>(arg("doc")),
                                                  Alka::method<&C::findById>(arg("id")),
                                                  Alka::method<&C::findOne>(arg("filter")),
                                                  Alka::method<&C::find>(arg("filter"), arg("options")),
                                                  Alka::method<&C::count>(arg("filter")),
                                                  Alka::method<&C::exists>(arg("filter")),
                                                  Alka::method<&C::updateById>(arg("id"), arg("patch")),
                                                  Alka::method<&C::updateOne>(arg("filter"), arg("patch")),
                                                  Alka::method<&C::updateMany>(arg("filter"), arg("patch")),
                                                  Alka::method<&C::replaceById>(arg("id"), arg("doc")),
                                                  Alka::method<&C::deleteById>(arg("id")),
                                                  Alka::method<&C::deleteOne>(arg("filter")),
                                                  Alka::method<&C::deleteMany>(arg("filter")),
                                                  Alka::method<&C::clear>(),
                                                  Alka::method<&C::ensureIndex>(arg("field"), arg("options")),
                                                  Alka::method<&C::dropIndex>(arg("field")),
                                                  Alka::method<&C::indexes>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::SqliteDatabaseApi>
    : Class<CloverNT::Core::Modules::bridge::SqliteDatabaseApi, "SqliteDatabase"> {
    using D                       = CloverNT::Core::Modules::bridge::SqliteDatabaseApi;
    static constexpr auto doc     = "Direct parameterized SQLite database handle.";
    static constexpr auto members = Alka::members(Alka::prop<"path", &D::filePath>(readonly),
                                                  Alka::prop<"open", &D::isOpen>(readonly),
                                                  Alka::prop<"readOnly", &D::isReadOnly>(readonly),
                                                  Alka::method<&D::exec>(arg("sql")),
                                                  Alka::method<&D::run>(arg("sql"), arg("params")),
                                                  Alka::method<&D::query>(arg("sql"), arg("params")),
                                                  Alka::method<&D::queryOne>(arg("sql"), arg("params")),
                                                  Alka::method<&D::transaction>(arg("fn"), arg("mode")),
                                                  Alka::method<&D::checkpoint>(),
                                                  Alka::method<&D::close>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginStorageApi>
    : Class<CloverNT::Core::Modules::bridge::PluginStorageApi, "PluginStorage"> {
    using S                       = CloverNT::Core::Modules::bridge::PluginStorageApi;
    static constexpr auto doc     = "Unified persistent key-value and document collection storage scoped to a plugin.";
    static constexpr auto members = Alka::members(Alka::prop<"path", &S::filePath>(readonly),
                                                  Alka::prop<"backend", &S::backend>(readonly),
                                                  Alka::prop<"open", &S::isOpen>(readonly),
                                                  Alka::method<&S::has>(arg("key")),
                                                  Alka::method<&S::keys>(),
                                                  Alka::method<&S::get>(arg("key"), arg("fallback")),
                                                  Alka::method<&S::set>(arg("key"), arg("value")),
                                                  Alka::method<"delete", &S::remove>(arg("key")),
                                                  Alka::method<&S::remove>(arg("key")),
                                                  Alka::method<&S::clear>(),
                                                  Alka::method<&S::clearAll>(),
                                                  Alka::method<&S::reload>(),
                                                  Alka::method<&S::flush>(),
                                                  Alka::method<&S::close>(),
                                                  Alka::method<&S::collection>(arg("name")),
                                                  Alka::method<&S::collections>(),
                                                  Alka::method<&S::hasCollection>(arg("name")),
                                                  Alka::method<&S::dropCollection>(arg("name")),
                                                  Alka::method<&S::transaction>(arg("fn"), arg("mode")),
                                                  Alka::method<&S::sqlite>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginConfigApi>
    : Class<CloverNT::Core::Modules::bridge::PluginConfigApi, "PluginConfig"> {
    using C                       = CloverNT::Core::Modules::bridge::PluginConfigApi;
    static constexpr auto doc     = "Persistent JSON configuration store scoped to a plugin.";
    static constexpr auto members = Alka::members(Alka::prop<"path", &C::filePath>(readonly),
                                                  Alka::method<&C::all>(),
                                                  Alka::method<&C::get>(arg("key"), arg("fallback")),
                                                  Alka::method<&C::set>(arg("key"), arg("value")),
                                                  Alka::method<&C::patch>(arg("partial")),
                                                  Alka::method<&C::reload>(),
                                                  Alka::method<&C::save>());
};
