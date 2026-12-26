#include <CloverNT/API/Storage/Collection.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/Core/Storage/StorageBackend.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Storage {

struct RawCollection::Impl {
    std::string                                                collectionName;
    std::function<Expected<Core::Storage::IStorageBackend*>()> acquireBackend;
};

RawCollection::RawCollection(std::unique_ptr<Impl> impl) noexcept : mImpl(std::move(impl)) {}

RawCollection::~RawCollection() = default;

auto RawCollection::create(std::string                                                collectionName,
                           std::function<Expected<Core::Storage::IStorageBackend*>()> acquireBackend)
        -> std::shared_ptr<RawCollection> {
    auto impl = std::make_unique<Impl>(Impl{
            .collectionName = std::move(collectionName),
            .acquireBackend = std::move(acquireBackend),
    });
    return std::shared_ptr<RawCollection>(new RawCollection(std::move(impl)));
}

auto RawCollection::name() const noexcept -> std::string_view {
    return mImpl->collectionName;
}

auto RawCollection::insertRaw(const Reflect::BridgeValue& doc) -> Expected<std::string> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->insertDoc(mImpl->collectionName, doc);
}

auto RawCollection::insertManyRaw(const std::span<const Reflect::BridgeValue> docs)
        -> Expected<std::vector<std::string>> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->insertManyDocs(mImpl->collectionName, docs);
}

auto RawCollection::upsertRaw(const Reflect::BridgeValue& doc) -> Expected<std::string> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->upsertDoc(mImpl->collectionName, doc);
}

auto RawCollection::findByIdRaw(const std::string_view id) const -> Expected<std::optional<Reflect::BridgeValue>> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->findDocById(mImpl->collectionName, id);
}

auto RawCollection::findOneRaw(const Reflect::BridgeValue& filter) const
        -> Expected<std::optional<Reflect::BridgeValue>> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->findOneDoc(mImpl->collectionName, filter);
}

auto RawCollection::findRaw(const Reflect::BridgeValue& filter, const FindOptions& options) const
        -> Expected<std::vector<Reflect::BridgeValue>> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->findDocs(mImpl->collectionName, filter, options);
}

auto RawCollection::count(const Reflect::BridgeValue& filter) const -> Expected<std::uint64_t> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->countDocs(mImpl->collectionName, filter);
}

auto RawCollection::exists(const Reflect::BridgeValue& filter) const -> Expected<bool> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->existsDoc(mImpl->collectionName, filter);
}

auto RawCollection::updateByIdRaw(const std::string_view id, const Reflect::BridgeValue& patch) -> Expected<bool> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->updateDocById(mImpl->collectionName, id, patch);
}

auto RawCollection::updateOneRaw(const Reflect::BridgeValue& filter, const Reflect::BridgeValue& patch)
        -> Expected<UpdateResult> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->updateOneDoc(mImpl->collectionName, filter, patch);
}

auto RawCollection::updateManyRaw(const Reflect::BridgeValue& filter, const Reflect::BridgeValue& patch)
        -> Expected<UpdateResult> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->updateManyDocs(mImpl->collectionName, filter, patch);
}

auto RawCollection::replaceByIdRaw(const std::string_view id, const Reflect::BridgeValue& doc) -> Expected<bool> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->replaceDocById(mImpl->collectionName, id, doc);
}

auto RawCollection::deleteById(const std::string_view id) -> Expected<bool> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->deleteDocById(mImpl->collectionName, id);
}

auto RawCollection::deleteOne(const Reflect::BridgeValue& filter) -> Expected<bool> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->deleteOneDoc(mImpl->collectionName, filter);
}

auto RawCollection::deleteMany(const Reflect::BridgeValue& filter) -> Expected<std::uint64_t> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->deleteManyDocs(mImpl->collectionName, filter);
}

auto RawCollection::clear() -> Expected<void> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->clearCollection(mImpl->collectionName);
}

auto RawCollection::ensureIndex(const std::string_view field, const IndexOptions& options) -> Expected<void> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->ensureIndex(mImpl->collectionName, field, options);
}

auto RawCollection::dropIndex(const std::string_view field) -> Expected<bool> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->dropIndex(mImpl->collectionName, field);
}

auto RawCollection::indexes() const -> Expected<std::vector<IndexInfo>> {
    auto be = mImpl->acquireBackend();
    if (!be) {
        return Unexpected(std::move(be).error());
    }
    return (*be)->listIndexes(mImpl->collectionName);
}

} // namespace CloverNT::Storage
