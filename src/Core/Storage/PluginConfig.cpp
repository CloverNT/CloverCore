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

    struct ConfigRegistry {
        std::mutex                                                           mutex;
        std::map<std::string, std::shared_ptr<RawPluginConfig>, std::less<>> entries;
    };

    auto GetConfigRegistry() -> ConfigRegistry& {
        static ConfigRegistry sRegistry;
        return sRegistry;
    }

    auto DefaultPluginConfigFile(const std::string_view pluginName) -> std::filesystem::path {
        return Host::GetPluginConfigDirectory(pluginName) / "config.json";
    }

} // namespace

struct RawPluginConfig::Impl {
    std::string           pluginName;
    std::filesystem::path filePath;
    mutable std::mutex    mutex;
    nlohmann::json        data = nlohmann::json::object();

    Impl(std::string name, std::filesystem::path path)
        : pluginName(std::move(name)), filePath(path.empty() ? DefaultPluginConfigFile(pluginName) : std::move(path)) {
        if (std::error_code ec; std::filesystem::exists(filePath, ec) && !ec) {
            if (auto loaded = Core::Storage::ReadJsonObject(filePath); loaded) {
                data = std::move(*loaded);
            }
        } else if (const auto legacy = Core::Storage::LegacyPluginFile(pluginName, "config.json");
                   std::filesystem::exists(legacy, ec) && !ec) {
            if (auto loaded = Core::Storage::ReadJsonObject(legacy); loaded) {
                data = std::move(*loaded);
            }
        }
    }
};

RawPluginConfig::RawPluginConfig(std::string pluginName, std::filesystem::path filePath)
    : mImpl(std::make_unique<Impl>(std::move(pluginName), std::move(filePath))) {}

RawPluginConfig::~RawPluginConfig() = default;

auto RawPluginConfig::forPlugin(const std::string_view pluginName) -> std::shared_ptr<RawPluginConfig> {
    auto&             reg = GetConfigRegistry();
    const std::string logical{Plugin::Detail::LogicalNameOf(pluginName)};
    std::lock_guard   lock(reg.mutex);
    auto              it = reg.entries.find(logical);
    if (it == reg.entries.end()) {
        it = reg.entries.emplace(logical, std::make_shared<RawPluginConfig>(logical)).first;
    }
    return it->second;
}

void RawPluginConfig::evictForPlugin(const std::string_view pluginName) noexcept {
    auto&                            reg = GetConfigRegistry();
    const std::string                logical{Plugin::Detail::LogicalNameOf(pluginName)};
    std::shared_ptr<RawPluginConfig> evicted;
    {
        std::lock_guard lock(reg.mutex);
        if (const auto it = reg.entries.find(logical); it != reg.entries.end()) {
            evicted = std::move(it->second);
            reg.entries.erase(it);
        }
    }
    evicted.reset();
}

void RawPluginConfig::clearAll() noexcept {
    auto&                                                                reg = GetConfigRegistry();
    std::map<std::string, std::shared_ptr<RawPluginConfig>, std::less<>> doomed;
    {
        std::lock_guard lock(reg.mutex);
        doomed.swap(reg.entries);
    }
    doomed.clear();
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
        Core::Storage::MergeDefaultsInto(merged, Core::Storage::BridgeToJson(*defaults), unused);
    }
    return Core::Storage::JsonToBridge(merged);
}

auto RawPluginConfig::getField(const std::string_view key, const Reflect::BridgeValue* defaults) const
        -> std::optional<Reflect::BridgeValue> {
    std::lock_guard   lock(mImpl->mutex);
    const std::string k{key};
    if (const auto it = mImpl->data.find(k); it != mImpl->data.end()) {
        return Core::Storage::JsonToBridge(*it);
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
    mImpl->data[std::string{key}] = Core::Storage::BridgeToJson(value);
    return Core::Storage::WriteJsonAtomic(mImpl->filePath, mImpl->data);
}

auto RawPluginConfig::patch(const Reflect::BridgeValue& partialObject) -> Expected<void> {
    const auto patchJson = Core::Storage::BridgeToJson(partialObject);
    if (!patchJson.is_object()) {
        return Unexpected(
                MakeError(ErrorCategory::Json, CommonErrorCode::InvalidArgument, "config patch must be an object"));
    }
    std::lock_guard lock(mImpl->mutex);
    for (const auto& [k, v]: patchJson.items()) {
        mImpl->data[k] = v;
    }
    return Core::Storage::WriteJsonAtomic(mImpl->filePath, mImpl->data);
}

auto RawPluginConfig::ensureDefaults(const Reflect::BridgeValue& defaults) -> Expected<void> {
    const auto defJson = Core::Storage::BridgeToJson(defaults);
    if (!defJson.is_object()) {
        return {};
    }
    std::lock_guard lock(mImpl->mutex);
    bool            mutated = false;
    std::error_code ec;
    const bool      fileExists = std::filesystem::exists(mImpl->filePath, ec) && !ec;
    Core::Storage::MergeDefaultsInto(mImpl->data, defJson, mutated);
    if (mutated || !fileExists) {
        return Core::Storage::WriteJsonAtomic(mImpl->filePath, mImpl->data);
    }
    return {};
}

auto RawPluginConfig::reload() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            loaded = Core::Storage::ReadJsonObject(mImpl->filePath);
    if (!loaded) {
        return Unexpected(std::move(loaded).error());
    }
    mImpl->data = std::move(*loaded);
    return {};
}

auto RawPluginConfig::save() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    return Core::Storage::WriteJsonAtomic(mImpl->filePath, mImpl->data);
}

} // namespace CloverNT::Storage
