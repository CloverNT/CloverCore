#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Storage {

class CloverNT_API RawPluginConfig {
public:
    explicit RawPluginConfig(std::string pluginName, std::filesystem::path filePath = {});
    ~RawPluginConfig();

    RawPluginConfig(const RawPluginConfig&)            = delete;
    RawPluginConfig& operator=(const RawPluginConfig&) = delete;

    [[nodiscard]] static auto forPlugin(std::string_view pluginName) -> std::shared_ptr<RawPluginConfig>;
    static void               evictForPlugin(std::string_view pluginName) noexcept;
    static void               clearAll() noexcept;

    [[nodiscard]] auto pluginName() const noexcept -> std::string_view;
    [[nodiscard]] auto filePath() const noexcept -> const std::filesystem::path&;

    [[nodiscard]] auto getAll(const Reflect::BridgeValue* defaults = nullptr) const -> Reflect::BridgeValue;
    [[nodiscard]] auto getField(std::string_view key, const Reflect::BridgeValue* defaults = nullptr) const
            -> std::optional<Reflect::BridgeValue>;
    auto setField(std::string_view key, const Reflect::BridgeValue& value) -> Expected<void>;
    auto patch(const Reflect::BridgeValue& partialObject) -> Expected<void>;
    auto ensureDefaults(const Reflect::BridgeValue& defaults) -> Expected<void>;
    auto reload() -> Expected<void>;
    auto save() -> Expected<void>;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

template <class T>
class PluginConfig {
public:
    explicit PluginConfig(std::string_view pluginName, T defaults = {})
        : mRaw(RawPluginConfig::forPlugin(pluginName)), mDefaults(defaults), mValue(std::move(defaults)) {
        if (mRaw) {
            if (auto defBv = Reflect::ToBridge(mDefaults); defBv) {
                (void) mRaw->ensureDefaults(*defBv);
            }
        }
        (void) reload();
    }

    PluginConfig(std::string_view pluginName, std::filesystem::path filePath, T defaults = {})
        : mRaw(std::make_shared<RawPluginConfig>(std::string(pluginName), std::move(filePath))),
          mDefaults(defaults),
          mValue(std::move(defaults)) {
        if (mRaw) {
            if (auto defBv = Reflect::ToBridge(mDefaults); defBv) {
                (void) mRaw->ensureDefaults(*defBv);
            }
        }
        (void) reload();
    }

    [[nodiscard]] auto get() const -> const T& {
        return mValue;
    }

    [[nodiscard]] auto operator->() const noexcept -> const T* {
        return &mValue;
    }

    [[nodiscard]] auto operator*() const noexcept -> const T& {
        return mValue;
    }

    auto reload() -> Expected<void> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Filesystem, CommonErrorCode::InvalidState, "config unavailable"));
        }
        if (auto reloaded = mRaw->reload(); !reloaded) {
            return reloaded;
        }
        std::optional<Reflect::BridgeValue> defBv;
        if (auto conv = Reflect::ToBridge(mDefaults); conv) {
            defBv = std::move(*conv);
        }
        const auto merged = mRaw->getAll(defBv ? &*defBv : nullptr);
        auto       parsed = Reflect::FromBridge<T>(merged);
        if (!parsed) {
            return Unexpected(std::move(parsed).error());
        }
        mValue = std::move(*parsed);
        return {};
    }

    auto save(const T& nextValue) -> Expected<void> {
        if (!mRaw) {
            return Unexpected(
                    MakeError(ErrorCategory::Filesystem, CommonErrorCode::InvalidState, "config unavailable"));
        }
        auto bv = Reflect::ToBridge(nextValue);
        if (!bv) {
            return Unexpected(std::move(bv).error());
        }
        if (auto patched = mRaw->patch(*bv); !patched) {
            return patched;
        }
        mValue = nextValue;
        return {};
    }

    template <class Mutator>
    auto update(Mutator&& fn) -> Expected<void> {
        T copy = mValue;
        std::forward<Mutator>(fn)(copy);
        return save(copy);
    }

    [[nodiscard]] auto filePath() const -> std::filesystem::path {
        return mRaw ? mRaw->filePath() : std::filesystem::path{};
    }

private:
    std::shared_ptr<RawPluginConfig> mRaw;
    T                                mDefaults{};
    T                                mValue{};
};

} // namespace CloverNT::Storage
