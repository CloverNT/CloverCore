#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Storage {

class CloverNT_API PluginStorage {
public:
    explicit PluginStorage(std::string pluginName, std::filesystem::path filePath = {});
    ~PluginStorage();

    PluginStorage(const PluginStorage&)            = delete;
    PluginStorage& operator=(const PluginStorage&) = delete;

    [[nodiscard]] static auto forPlugin(std::string_view pluginName) -> std::shared_ptr<PluginStorage>;

    [[nodiscard]] auto pluginName() const noexcept -> std::string_view;
    [[nodiscard]] auto filePath() const noexcept -> const std::filesystem::path&;

    [[nodiscard]] bool has(std::string_view key) const;
    [[nodiscard]] auto keys() const -> std::vector<std::string>;

    [[nodiscard]] auto getRaw(std::string_view key) const -> std::optional<Reflect::BridgeValue>;
    auto               setRaw(std::string_view key, const Reflect::BridgeValue& value) -> Expected<void>;
    [[nodiscard]] bool remove(std::string_view key);
    auto               clear() -> Expected<void>;
    auto               reload() -> Expected<void>;
    auto               flush() -> Expected<void>;

    template <class T>
    [[nodiscard]] auto get(const std::string_view key) const -> std::optional<T> {
        const auto raw = getRaw(key);
        if (!raw) {
            return std::nullopt;
        }
        if (auto parsed = Reflect::fromBridge<T>(*raw); parsed) {
            return std::move(*parsed);
        }
        return std::nullopt;
    }

    template <class T>
    [[nodiscard]] auto getOr(const std::string_view key, T fallback) const -> T {
        if (auto val = get<T>(key); val.has_value()) {
            return std::move(*val);
        }
        return fallback;
    }

    template <class T>
    auto set(const std::string_view key, const T& value) -> Expected<void> {
        auto bv = Reflect::toBridge(value);
        if (!bv) {
            return unexpected(std::move(bv).error());
        }
        return setRaw(key, *bv);
    }

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Storage
