#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Storage/Collection.hpp>
#include <CloverNT/API/Storage/SqliteDatabase.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Storage {

class CloverNT_API PluginStorage {
public:
    explicit PluginStorage(std::string pluginName, std::filesystem::path filePath = {});
    PluginStorage(std::string pluginName, StorageOptions options);
    ~PluginStorage();

    PluginStorage(const PluginStorage&)            = delete;
    PluginStorage& operator=(const PluginStorage&) = delete;

    [[nodiscard]] static auto forPlugin(std::string_view pluginName) -> std::shared_ptr<PluginStorage>;
    [[nodiscard]] static auto forPlugin(std::string_view pluginName, StorageBackend backend)
            -> std::shared_ptr<PluginStorage>;
    [[nodiscard]] static auto open(std::string_view pluginName, const StorageOptions& options = {})
            -> Expected<std::shared_ptr<PluginStorage>>;

    static void setManifestDefaultBackend(std::string_view pluginName, std::optional<StorageBackend> backend);
    static void clearManifestDefaultBackends() noexcept;
    static auto closeForPlugin(std::string_view pluginName) -> Expected<void>;
    static void closeAll() noexcept;

    [[nodiscard]] auto pluginName() const noexcept -> std::string_view;
    [[nodiscard]] auto filePath() const noexcept -> const std::filesystem::path&;
    [[nodiscard]] auto backend() const noexcept -> StorageBackend;
    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] auto initError() const -> std::optional<Error>;

    auto close() -> Expected<void>;

    [[nodiscard]] bool has(std::string_view key) const;
    [[nodiscard]] auto keys() const -> std::vector<std::string>;

    [[nodiscard]] auto getRaw(std::string_view key) const -> std::optional<Reflect::BridgeValue>;
    [[nodiscard]] auto getRawExpected(std::string_view key) const -> Expected<std::optional<Reflect::BridgeValue>>;
    auto               setRaw(std::string_view key, const Reflect::BridgeValue& value) -> Expected<void>;
    [[nodiscard]] bool remove(std::string_view key);
    auto               clear() -> Expected<void>;
    auto               clearAll() -> Expected<void>;
    auto               reload() -> Expected<void>;
    auto               flush() -> Expected<void>;

    [[nodiscard]] auto collections() const -> Expected<std::vector<std::string>>;
    [[nodiscard]] auto hasCollection(std::string_view name) const -> Expected<bool>;
    auto               dropCollection(std::string_view name) -> Expected<bool>;
    [[nodiscard]] auto rawCollection(std::string_view name) -> std::shared_ptr<RawCollection>;

    template <class T = Reflect::BridgeValue>
    [[nodiscard]] auto collection(const std::string_view name) -> Collection<T> {
        return Collection<T>{rawCollection(name)};
    }

    auto transaction(const std::function<Expected<void>()>& fn, TransactionMode mode = TransactionMode::Immediate)
            -> Expected<void>;

    [[nodiscard]] auto sqlite() -> Expected<std::shared_ptr<SqliteDatabase>>;

    template <class T>
    [[nodiscard]] auto get(const std::string_view key) const -> Expected<std::optional<T>> {
        auto raw = getRawExpected(key);
        if (!raw) {
            return Unexpected(std::move(raw).error());
        }
        if (!raw->has_value()) {
            return std::optional<T>{std::nullopt};
        }
        auto parsed = Reflect::FromBridge<T>(**raw);
        if (!parsed) {
            return Unexpected(std::move(parsed).error());
        }
        return std::optional<T>{std::move(*parsed)};
    }

    template <class T>
    [[nodiscard]] auto getOr(const std::string_view key, T fallback) const -> T {
        if (auto val = get<T>(key); val && val->has_value()) {
            return std::move(**val);
        }
        return fallback;
    }

    template <class T>
    auto set(const std::string_view key, const T& value) -> Expected<void> {
        auto bv = Reflect::ToBridge(value);
        if (!bv) {
            return Unexpected(std::move(bv).error());
        }
        return setRaw(key, *bv);
    }

private:
    struct Impl;
    std::shared_ptr<Impl> mImpl;

    friend class RawCollection;
};

} // namespace CloverNT::Storage
