#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>

#include <cstdint>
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
class IStorageBackend;
} // namespace CloverNT::Core::Storage

namespace CloverNT::Storage {

class PluginStorage;

class CloverNT_API RawCollection {
public:
    ~RawCollection();

    RawCollection(const RawCollection&)            = delete;
    RawCollection& operator=(const RawCollection&) = delete;

    [[nodiscard]] auto name() const noexcept -> std::string_view;

    auto insertRaw(const Reflect::BridgeValue& doc) -> Expected<std::string>;
    auto insertManyRaw(std::span<const Reflect::BridgeValue> docs) -> Expected<std::vector<std::string>>;
    auto upsertRaw(const Reflect::BridgeValue& doc) -> Expected<std::string>;

    [[nodiscard]] auto findByIdRaw(std::string_view id) const -> Expected<std::optional<Reflect::BridgeValue>>;
    [[nodiscard]] auto findOneRaw(const Reflect::BridgeValue& filter = Filter::All()) const
            -> Expected<std::optional<Reflect::BridgeValue>>;
    [[nodiscard]] auto findRaw(const Reflect::BridgeValue& filter = Filter::All(),
                               const FindOptions& options = {}) const -> Expected<std::vector<Reflect::BridgeValue>>;

    [[nodiscard]] auto count(const Reflect::BridgeValue& filter = Filter::All()) const -> Expected<std::uint64_t>;
    [[nodiscard]] auto exists(const Reflect::BridgeValue& filter = Filter::All()) const -> Expected<bool>;

    auto updateByIdRaw(std::string_view id, const Reflect::BridgeValue& patch) -> Expected<bool>;
    auto updateOneRaw(const Reflect::BridgeValue& filter, const Reflect::BridgeValue& patch) -> Expected<UpdateResult>;
    auto updateManyRaw(const Reflect::BridgeValue& filter, const Reflect::BridgeValue& patch) -> Expected<UpdateResult>;
    auto replaceByIdRaw(std::string_view id, const Reflect::BridgeValue& doc) -> Expected<bool>;

    auto deleteById(std::string_view id) -> Expected<bool>;
    auto deleteOne(const Reflect::BridgeValue& filter) -> Expected<bool>;
    auto deleteMany(const Reflect::BridgeValue& filter) -> Expected<std::uint64_t>;
    auto clear() -> Expected<void>;

    auto               ensureIndex(std::string_view field, const IndexOptions& options = {}) -> Expected<void>;
    auto               dropIndex(std::string_view field) -> Expected<bool>;
    [[nodiscard]] auto indexes() const -> Expected<std::vector<IndexInfo>>;

private:
    struct Impl;
    explicit RawCollection(std::unique_ptr<Impl> impl) noexcept;

    static auto create(std::string                                                collectionName,
                       std::function<Expected<Core::Storage::IStorageBackend*>()> acquireBackend)
            -> std::shared_ptr<RawCollection>;

    std::unique_ptr<Impl> mImpl;

    friend class PluginStorage;
};

template <class T = Reflect::BridgeValue>
class Collection {
public:
    explicit Collection(std::shared_ptr<RawCollection> raw) noexcept : mRaw(std::move(raw)) {}

    [[nodiscard]] bool valid() const noexcept {
        return mRaw != nullptr;
    }

    [[nodiscard]] auto raw() const noexcept -> const std::shared_ptr<RawCollection>& {
        return mRaw;
    }

    [[nodiscard]] auto name() const noexcept -> std::string_view {
        return mRaw ? mRaw->name() : std::string_view{};
    }

    auto insert(const T& doc) -> Expected<std::string> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return mRaw->insertRaw(doc);
        } else {
            auto bv = Reflect::ToBridge(doc);
            if (!bv) {
                return Unexpected(std::move(bv).error());
            }
            return mRaw->insertRaw(*bv);
        }
    }

    auto insertMany(const std::span<const T> docs) -> Expected<std::vector<std::string>> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return mRaw->insertManyRaw(docs);
        } else {
            std::vector<Reflect::BridgeValue> converted;
            converted.reserve(docs.size());
            for (const auto& item: docs) {
                auto bv = Reflect::ToBridge(item);
                if (!bv) {
                    return Unexpected(std::move(bv).error());
                }
                converted.push_back(std::move(*bv));
            }
            return mRaw->insertManyRaw(converted);
        }
    }

    auto upsert(const T& doc) -> Expected<std::string> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return mRaw->upsertRaw(doc);
        } else {
            auto bv = Reflect::ToBridge(doc);
            if (!bv) {
                return Unexpected(std::move(bv).error());
            }
            return mRaw->upsertRaw(*bv);
        }
    }

    [[nodiscard]] auto findById(const std::string_view id) const -> Expected<std::optional<T>> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        auto found = mRaw->findByIdRaw(id);
        if (!found) {
            return Unexpected(std::move(found).error());
        }
        if (!found->has_value()) {
            return std::optional<T>{std::nullopt};
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return std::move(*found);
        } else {
            auto parsed = Reflect::FromBridge<T>(**found);
            if (!parsed) {
                return Unexpected(std::move(parsed).error());
            }
            return std::optional<T>{std::move(*parsed)};
        }
    }

    [[nodiscard]] auto findOne(const Reflect::BridgeValue& filter = Filter::All()) const -> Expected<std::optional<T>> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        auto found = mRaw->findOneRaw(filter);
        if (!found) {
            return Unexpected(std::move(found).error());
        }
        if (!found->has_value()) {
            return std::optional<T>{std::nullopt};
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return std::move(*found);
        } else {
            auto parsed = Reflect::FromBridge<T>(**found);
            if (!parsed) {
                return Unexpected(std::move(parsed).error());
            }
            return std::optional<T>{std::move(*parsed)};
        }
    }

    [[nodiscard]] auto find(const Reflect::BridgeValue& filter = Filter::All(), const FindOptions& options = {}) const
            -> Expected<std::vector<T>> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        auto rows = mRaw->findRaw(filter, options);
        if (!rows) {
            return Unexpected(std::move(rows).error());
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return std::move(*rows);
        } else {
            std::vector<T> out;
            out.reserve(rows->size());
            for (const auto& item: *rows) {
                auto parsed = Reflect::FromBridge<T>(item);
                if (!parsed) {
                    return Unexpected(std::move(parsed).error());
                }
                out.push_back(std::move(*parsed));
            }
            return out;
        }
    }

    [[nodiscard]] auto count(const Reflect::BridgeValue& filter = Filter::All()) const -> Expected<std::uint64_t> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->count(filter);
    }

    [[nodiscard]] auto exists(const Reflect::BridgeValue& filter = Filter::All()) const -> Expected<bool> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->exists(filter);
    }

    auto updateById(const std::string_view id, const Reflect::BridgeValue& patch) -> Expected<bool> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->updateByIdRaw(id, patch);
    }

    auto updateOne(const Reflect::BridgeValue& filter, const Reflect::BridgeValue& patch) -> Expected<UpdateResult> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->updateOneRaw(filter, patch);
    }

    auto updateMany(const Reflect::BridgeValue& filter, const Reflect::BridgeValue& patch) -> Expected<UpdateResult> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->updateManyRaw(filter, patch);
    }

    auto replaceById(const std::string_view id, const T& doc) -> Expected<bool> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return mRaw->replaceByIdRaw(id, doc);
        } else {
            auto bv = Reflect::ToBridge(doc);
            if (!bv) {
                return Unexpected(std::move(bv).error());
            }
            return mRaw->replaceByIdRaw(id, *bv);
        }
    }

    auto deleteById(const std::string_view id) -> Expected<bool> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->deleteById(id);
    }

    auto deleteOne(const Reflect::BridgeValue& filter) -> Expected<bool> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->deleteOne(filter);
    }

    auto deleteMany(const Reflect::BridgeValue& filter) -> Expected<std::uint64_t> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->deleteMany(filter);
    }

    auto clear() -> Expected<void> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->clear();
    }

    auto ensureIndex(const std::string_view field, const IndexOptions& options = {}) -> Expected<void> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->ensureIndex(field, options);
    }

    auto dropIndex(const std::string_view field) -> Expected<bool> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->dropIndex(field);
    }

    [[nodiscard]] auto indexes() const -> Expected<std::vector<IndexInfo>> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "collection unavailable"));
        }
        return mRaw->indexes();
    }

private:
    std::shared_ptr<RawCollection> mRaw;
};

} // namespace CloverNT::Storage
