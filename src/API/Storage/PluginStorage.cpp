#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <filesystem>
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

    auto defaultPluginStorageFile(const std::string_view pluginName) -> std::filesystem::path {
        return Host::pluginDataDirectory(pluginName) / "storage.json";
    }

} // namespace

struct PluginStorage::Impl {
    std::string           pluginName;
    std::filesystem::path filePath;
    mutable std::mutex    mutex;
    nlohmann::json        data = nlohmann::json::object();

    Impl(std::string name, std::filesystem::path path)
        : pluginName(std::move(name)), filePath(path.empty() ? defaultPluginStorageFile(pluginName) : std::move(path)) {
        if (std::error_code ec; std::filesystem::exists(filePath, ec) && !ec) {
            if (auto loaded = Detail::readJsonObject(filePath); loaded) {
                data = std::move(*loaded);
            }
        } else if (const auto legacy = Detail::legacyPluginFile(pluginName, "storage.json");
                   std::filesystem::exists(legacy, ec) && !ec) {
            if (auto loaded = Detail::readJsonObject(legacy); loaded) {
                data = std::move(*loaded);
            }
        }
    }
};

PluginStorage::PluginStorage(std::string pluginName, std::filesystem::path filePath)
    : mImpl(std::make_unique<Impl>(std::move(pluginName), std::move(filePath))) {}

PluginStorage::~PluginStorage() = default;

auto PluginStorage::forPlugin(const std::string_view pluginName) -> std::shared_ptr<PluginStorage> {
    struct Registry {
        std::mutex                                                         mutex;
        std::map<std::string, std::shared_ptr<PluginStorage>, std::less<>> entries;
    };
    static Registry sRegistry;

    const std::string logical{Plugin::Detail::logicalNameOf(pluginName)};
    std::lock_guard   lock(sRegistry.mutex);
    auto              it = sRegistry.entries.find(logical);
    if (it == sRegistry.entries.end()) {
        it = sRegistry.entries.emplace(logical, std::make_shared<PluginStorage>(logical)).first;
    }
    return it->second;
}

auto PluginStorage::pluginName() const noexcept -> std::string_view {
    return mImpl->pluginName;
}

auto PluginStorage::filePath() const noexcept -> const std::filesystem::path& {
    return mImpl->filePath;
}

bool PluginStorage::has(const std::string_view key) const {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->data.contains(std::string{key});
}

auto PluginStorage::keys() const -> std::vector<std::string> {
    std::lock_guard          lock(mImpl->mutex);
    std::vector<std::string> out;
    out.reserve(mImpl->data.size());
    for (const auto& [k, _]: mImpl->data.items()) {
        out.push_back(k);
    }
    return out;
}

auto PluginStorage::getRaw(const std::string_view key) const -> std::optional<Reflect::BridgeValue> {
    std::lock_guard   lock(mImpl->mutex);
    const std::string k{key};
    const auto        it = mImpl->data.find(k);
    if (it == mImpl->data.end()) {
        return std::nullopt;
    }
    return Detail::jsonToBridge(*it);
}

auto PluginStorage::setRaw(const std::string_view key, const Reflect::BridgeValue& value) -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    mImpl->data[std::string{key}] = Detail::bridgeToJson(value);
    return Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
}

bool PluginStorage::remove(const std::string_view key) {
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->data.erase(std::string{key}) == 0) {
        return false;
    }
    (void) Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
    return true;
}

auto PluginStorage::clear() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    mImpl->data = nlohmann::json::object();
    return Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
}

auto PluginStorage::reload() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    auto            loaded = Detail::readJsonObject(mImpl->filePath);
    if (!loaded) {
        return unexpected(std::move(loaded).error());
    }
    mImpl->data = std::move(*loaded);
    return {};
}

auto PluginStorage::flush() -> Expected<void> {
    std::lock_guard lock(mImpl->mutex);
    return Detail::writeJsonAtomic(mImpl->filePath, mImpl->data);
}

} // namespace CloverNT::Storage
