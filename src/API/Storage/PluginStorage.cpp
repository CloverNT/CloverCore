#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/Core/Storage/DocumentEngine.hpp>
#include <CloverNT/Core/Storage/StorageBackend.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Storage {
namespace {

    struct GlobalStorageRegistry {
        std::mutex                                                         mutex;
        std::map<std::string, std::shared_ptr<PluginStorage>, std::less<>> entries;
        std::map<std::string, StorageBackend, std::less<>>                 manifestDefaults;
    };

    auto globalRegistry() -> GlobalStorageRegistry& {
        static auto* const sInstance = new GlobalStorageRegistry{};
        return *sInstance;
    }

    [[nodiscard]] auto lookupManifestDefaultBackend(const std::string_view logicalName) -> StorageBackend {
        auto&           reg = globalRegistry();
        std::lock_guard lock(reg.mutex);
        if (const auto it = reg.manifestDefaults.find(logicalName); it != reg.manifestDefaults.end()) {
            return it->second;
        }
        return StorageBackend::Sqlite;
    }

    [[nodiscard]] auto computeFallbackPath(const std::string_view pluginName, const StorageOptions& options)
            -> std::filesystem::path {
        if (!options.filePath.empty()) {
            return options.filePath;
        }
        const auto backend = options.backend.value_or(StorageBackend::Sqlite);
        return Host::pluginDataDirectory(pluginName) /
               (backend == StorageBackend::Json ? "storage.json" : "storage.db");
    }

} // namespace

struct PluginStorage::Impl {
    std::string                                                        pluginName;
    StorageOptions                                                     options;
    bool                                                               managedDefault{false};
    mutable std::recursive_mutex                                       mutex;
    std::unique_ptr<Detail::IStorageBackend>                           backend;
    std::filesystem::path                                              cachedPath;
    StorageBackend                                                     cachedBackendType{StorageBackend::Sqlite};
    std::optional<Error>                                               lastInitError;
    std::map<std::string, std::shared_ptr<RawCollection>, std::less<>> collections;

    Impl(std::string name, StorageOptions opts, const bool isManagedDefault)
        : pluginName(std::move(name)), options(std::move(opts)), managedDefault(isManagedDefault) {
        (void) ensureBackendLocked();
    }

    auto ensureBackendLocked() const -> Expected<Detail::IStorageBackend*> {
        auto* self = const_cast<Impl*>(this);
        if (self->backend && self->backend->isOpen()) {
            return self->backend.get();
        }
        StorageOptions effective = self->options;
        if (self->managedDefault && !effective.backend.has_value()) {
            effective.backend = lookupManifestDefaultBackend(self->pluginName);
        }
        auto opened = Detail::openManagedBackendWithMigration(self->pluginName, effective);
        if (!opened) {
            self->lastInitError     = opened.error();
            self->cachedPath        = computeFallbackPath(self->pluginName, effective);
            self->cachedBackendType = effective.backend.value_or(StorageBackend::Sqlite);
            return unexpected(std::move(opened).error());
        }
        self->lastInitError.reset();
        self->cachedPath        = (*opened)->filePath();
        self->cachedBackendType = (*opened)->backendType();
        self->backend           = std::move(*opened);
        return self->backend.get();
    }

    auto switchBackendLocked(const StorageBackend nextBackend) -> Expected<void> {
        if (backend && backend->isOpen() && backend->backendType() == nextBackend) {
            options.backend = nextBackend;
            return {};
        }
        if (backend && backend->isOpen()) {
            if (auto closed = backend->close(); !closed) {
                return closed;
            }
        }
        backend.reset();
        options.backend = nextBackend;
        auto reopened   = ensureBackendLocked();
        if (!reopened) {
            return unexpected(std::move(reopened).error());
        }
        return {};
    }
};

PluginStorage::PluginStorage(std::string pluginName, std::filesystem::path filePath)
    : mImpl(std::make_unique<Impl>(std::move(pluginName),
                                   StorageOptions{.backend = std::nullopt, .filePath = std::move(filePath)},
                                   /*isManagedDefault=*/false)) {}

PluginStorage::PluginStorage(std::string pluginName, StorageOptions options)
    : mImpl(std::make_unique<Impl>(std::move(pluginName), std::move(options), /*isManagedDefault=*/false)) {}

PluginStorage::~PluginStorage() {
    if (mImpl) {
        std::lock_guard lock(mImpl->mutex);
        if (mImpl->backend && mImpl->backend->isOpen()) {
            (void) mImpl->backend->close();
        }
    }
}

auto PluginStorage::forPlugin(const std::string_view pluginName) -> std::shared_ptr<PluginStorage> {
    const std::string              logical{Plugin::Detail::logicalNameOf(pluginName)};
    std::shared_ptr<PluginStorage> instance;
    {
        auto&           reg = globalRegistry();
        std::lock_guard lock(reg.mutex);
        auto            it = reg.entries.find(logical);
        if (it == reg.entries.end()) {
            auto ptr                   = std::shared_ptr<PluginStorage>(new PluginStorage(logical, StorageOptions{}));
            ptr->mImpl->managedDefault = true;
            it                         = reg.entries.emplace(logical, std::move(ptr)).first;
        }
        instance = it->second;
    }
    if (instance) {
        std::lock_guard lock(instance->mImpl->mutex);
        (void) instance->mImpl->ensureBackendLocked();
    }
    return instance;
}

auto PluginStorage::forPlugin(const std::string_view pluginName, const StorageBackend backend)
        -> std::shared_ptr<PluginStorage> {
    auto instance = forPlugin(pluginName);
    if (instance) {
        std::lock_guard lock(instance->mImpl->mutex);
        (void) instance->mImpl->switchBackendLocked(backend);
    }
    return instance;
}

auto PluginStorage::open(const std::string_view pluginName, const StorageOptions& options)
        -> Expected<std::shared_ptr<PluginStorage>> {
    if (options.filePath.empty()) {
        const std::string logical{Plugin::Detail::logicalNameOf(pluginName)};
        auto              instance = forPlugin(logical);
        std::lock_guard   lock(instance->mImpl->mutex);
        if (options.backend.has_value()) {
            if (auto switched = instance->mImpl->switchBackendLocked(*options.backend); !switched) {
                return unexpected(std::move(switched).error());
            }
        } else {
            if (auto ensured = instance->mImpl->ensureBackendLocked(); !ensured) {
                return unexpected(std::move(ensured).error());
            }
        }
        return instance;
    }

    auto custom = std::make_shared<PluginStorage>(std::string{Plugin::Detail::logicalNameOf(pluginName)}, options);
    if (const auto err = custom->initError(); err.has_value()) {
        return unexpected(*err);
    }
    return custom;
}

void PluginStorage::setManifestDefaultBackend(const std::string_view              pluginName,
                                              const std::optional<StorageBackend> backend) {
    const std::string              logical{Plugin::Detail::logicalNameOf(pluginName)};
    std::shared_ptr<PluginStorage> existing;
    {
        auto&           reg = globalRegistry();
        std::lock_guard lock(reg.mutex);
        if (backend.has_value()) {
            reg.manifestDefaults.insert_or_assign(logical, *backend);
        } else {
            reg.manifestDefaults.erase(logical);
        }
        if (const auto it = reg.entries.find(logical); it != reg.entries.end()) {
            existing = it->second;
        }
    }
    if (existing) {
        std::lock_guard lock(existing->mImpl->mutex);
        if (existing->mImpl->managedDefault && !existing->mImpl->options.backend.has_value()) {
            const auto desired = backend.value_or(StorageBackend::Sqlite);
            if (existing->mImpl->backend && existing->mImpl->backend->isOpen() &&
                existing->mImpl->backend->backendType() != desired) {
                (void) existing->mImpl->backend->close();
                existing->mImpl->backend.reset();
            }
        }
    }
}

void PluginStorage::clearManifestDefaultBackends() noexcept {
    auto&           reg = globalRegistry();
    std::lock_guard lock(reg.mutex);
    reg.manifestDefaults.clear();
}

auto PluginStorage::closeForPlugin(const std::string_view pluginName) -> Expected<void> {
    const std::string              logical{Plugin::Detail::logicalNameOf(pluginName)};
    std::shared_ptr<PluginStorage> instance;
    {
        auto&           reg = globalRegistry();
        std::lock_guard lock(reg.mutex);
        if (const auto it = reg.entries.find(logical); it != reg.entries.end()) {
            instance = it->second;
        }
    }
    if (!instance) {
        return {};
    }
    return instance->close();
}

void PluginStorage::closeAll() noexcept {
    std::vector<std::shared_ptr<PluginStorage>> all;
    {
        auto&           reg = globalRegistry();
        std::lock_guard lock(reg.mutex);
        all.reserve(reg.entries.size());
        for (const auto& [_, entry]: reg.entries) {
            if (entry) {
                all.push_back(entry);
            }
        }
    }
    for (const auto& entry: all) {
        (void) entry->close();
    }
}

auto PluginStorage::pluginName() const noexcept -> std::string_view {
    return mImpl->pluginName;
}

auto PluginStorage::filePath() const noexcept -> const std::filesystem::path& {
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->backend) {
        mImpl->cachedPath = mImpl->backend->filePath();
    }
    return mImpl->cachedPath;
}

auto PluginStorage::backend() const noexcept -> StorageBackend {
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->backend) {
        mImpl->cachedBackendType = mImpl->backend->backendType();
    }
    return mImpl->cachedBackendType;
}

bool PluginStorage::isOpen() const noexcept {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->backend && mImpl->backend->isOpen();
}

auto PluginStorage::initError() const -> std::optional<Error> {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->lastInitError;
}

auto PluginStorage::close() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    if (!mImpl->backend) {
        return {};
    }
    auto res = mImpl->backend->close();
    if (res) {
        mImpl->backend.reset();
    }
    return res;
}

bool PluginStorage::has(const std::string_view key) const {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    return be.has_value() && (*be)->hasKv(key);
}

auto PluginStorage::keys() const -> std::vector<std::string> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return {};
    }
    return (*be)->kvKeys();
}

auto PluginStorage::getRaw(const std::string_view key) const -> std::optional<Reflect::BridgeValue> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return std::nullopt;
    }
    return (*be)->getKv(key);
}

auto PluginStorage::setRaw(const std::string_view key, const Reflect::BridgeValue& value) -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->setKv(key, value);
}

bool PluginStorage::remove(const std::string_view key) {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    return be.has_value() && (*be)->removeKv(key);
}

auto PluginStorage::clear() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->clearKv();
}

auto PluginStorage::clearAll() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->clearAll();
}

auto PluginStorage::reload() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->reload();
}

auto PluginStorage::flush() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->flush();
}

auto PluginStorage::collections() const -> Expected<std::vector<std::string>> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->listCollections();
}

auto PluginStorage::hasCollection(const std::string_view name) const -> Expected<bool> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->hasCollection(name);
}

auto PluginStorage::dropCollection(const std::string_view name) -> Expected<bool> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->dropCollection(name);
}

auto PluginStorage::rawCollection(const std::string_view name) -> std::shared_ptr<RawCollection> {
    std::lock_guard lock(mImpl->mutex);
    if (const auto it = mImpl->collections.find(name); it != mImpl->collections.end()) {
        return it->second;
    }
    Impl* const implPtr = mImpl.get();
    auto        created = RawCollection::create(std::string{name}, [implPtr]() -> Expected<Detail::IStorageBackend*> {
        std::lock_guard innerLock(implPtr->mutex);
        return implPtr->ensureBackendLocked();
    });
    mImpl->collections.emplace(std::string{name}, created);
    return created;
}

auto PluginStorage::transaction(const std::function<Expected<void>()>& fn, const TransactionMode mode)
        -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->transaction(fn, mode);
}

auto PluginStorage::sqlite() -> Expected<std::shared_ptr<SqliteDatabase>> {
    std::lock_guard lock(mImpl->mutex);
    auto            be = mImpl->ensureBackendLocked();
    if (!be) {
        return unexpected(std::move(be).error());
    }
    return (*be)->sqliteDatabase();
}

} // namespace CloverNT::Storage
