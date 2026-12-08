#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Storage {
namespace {

    auto defaultPluginConfigFile(const std::string_view pluginName) -> std::filesystem::path {
        return Host::pluginConfigDirectory(pluginName) / "config.json";
    }

} // namespace

struct RawPluginConfig::Impl {
    std::string           pluginName;
    std::filesystem::path filePath;
    mutable std::mutex    mutex;
    nlohmann::json        data = nlohmann::json::object();

    Impl(std::string name, std::filesystem::path path)
        : pluginName(std::move(name)), filePath(path.empty() ? defaultPluginConfigFile(pluginName) : std::move(path)) {
        if (std::error_code ec; std::filesystem::exists(filePath, ec) && !ec) {
            if (auto loaded = Detail::readJsonObject(filePath); loaded) {
                data = std::move(*loaded);
            }
        } else if (const auto legacy = Detail::legacyPluginFile(pluginName, "config.json");
                   std::filesystem::exists(legacy, ec) && !ec) {
            if (auto loaded = Detail::readJsonObject(legacy); loaded) {
                data = std::move(*loaded);
            }
        }
    }
};

RawPluginConfig::RawPluginConfig(std::string pluginName, std::filesystem::path filePath)
    : mImpl(std::make_unique<Impl>(std::move(pluginName), std::move(filePath))) {}

RawPluginConfig::~RawPluginConfig() = default;

auto RawPluginConfig::forPlugin(const std::string_view pluginName) -> std::shared_ptr<RawPluginConfig> {
    struct Registry {
        std::mutex                                                           mutex;
        std::map<std::string, std::shared_ptr<RawPluginConfig>, std::less<>> entries;
    };
    static Registry sRegistry;

    const std::string logical{Plugin::Detail::logicalNameOf(pluginName)};
    std::lock_guard   lock(sRegistry.mutex);
    auto              it = sRegistry.entries.find(logical);
    if (it == sRegistry.entries.end()) {
        it = sRegistry.entries.emplace(logical, std::make_shared<RawPluginConfig>(logical)).first;
    }
    return it->second;
}

auto RawPluginConfig::pluginName() const noexcept -> std::string_view {
    return mImpl->pluginName;
}

auto RawPluginConfig::filePath() const noexcept -> const std::filesystem::path& {
    return mImpl->filePath;
}

auto RawPluginConfig::getAll(const Reflect::BridgeValue* defaults) const -> Reflect::BridgeValue {
    std::lock_guard lock(mImpl->mutex);
    nlohmann::json  merged = mImpl->data;
    if (defaults != nullptr) {
        bool unused = false;
        Detail::mergeDefaultsInto(merged, Detail::bridgeToJson(*defaults), unused);
    }
    return Detail::jsonToBridge(merged);
}

auto RawPluginConfig::getField(const std::string_view key, const Reflect::BridgeValue* defaults) const
        -> std::optional<Reflect::BridgeValue> {
    std::lock_guard   lock(mImpl->mutex);
    const std::string k{key};
    if (const auto it = mImpl->data.find(k); it != mImpl->data.end()) {
        return Detail::jsonToBridge(*it);
    }
    if (defaults != nullptr) {
        if (const auto* defPtr = defaults->findField(key); defPtr != nullptr) {
            return *defPtr;
        }
    }
    return std::nullopt;
}

auto RawPluginConfig::setField(const std::string_view key, const Reflect::BridgeValue& value) -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    mImpl->data[std::string{key}] = Detail::bridgeToJson(value);
    return Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
}

auto RawPluginConfig::patch(const Reflect::BridgeValue& partialObject) -> Expected<void> {
    const auto patchJson = Detail::bridgeToJson(partialObject);
    if (!patchJson.is_object()) {
        return unexpected(
                makeError(ErrorCategory::Json, CommonErrorCode::InvalidArgument, "config patch must be an object"));
    }
    std::lock_guard lock(mImpl->mutex);
    for (const auto& [k, v]: patchJson.items()) {
        mImpl->data[k] = v;
    }
    return Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
}

auto RawPluginConfig::ensureDefaults(const Reflect::BridgeValue& defaults) -> Expected<void> {
    const auto defJson = Detail::bridgeToJson(defaults);
    if (!defJson.is_object()) {
        return {};
    }
    std::lock_guard lock(mImpl->mutex);
    bool            mutated = false;
    std::error_code ec;
    const bool      fileExists = std::filesystem::exists(mImpl->filePath, ec) && !ec;
    Detail::mergeDefaultsInto(mImpl->data, defJson, mutated);
    if (mutated || !fileExists) {
        return Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
    }
    return {};
}

auto RawPluginConfig::reload() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            loaded = Detail::readJsonObject(mImpl->filePath);
    if (!loaded) {
        return unexpected(std::move(loaded).error());
    }
    mImpl->data = std::move(*loaded);
    return {};
}

auto RawPluginConfig::save() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    return Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
}

} // namespace CloverNT::Storage
