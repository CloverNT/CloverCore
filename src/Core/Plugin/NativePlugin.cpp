#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/Core/PluginOwner.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <filesystem>
#include <utility>

namespace CloverNT::Plugin {

NativePlugin::NativePlugin(Manifest manifest, std::filesystem::path directory, std::filesystem::path entryPath)
    : Plugin(std::move(manifest), false), mDirectory(std::move(directory)), mEntryPath(std::move(entryPath)) {}

NativePlugin::~NativePlugin() = default;

auto NativePlugin::directory() const noexcept -> std::filesystem::path const& {
    return mDirectory;
}

auto NativePlugin::entryPath() const noexcept -> std::filesystem::path const& {
    return mEntryPath;
}

void* NativePlugin::nativeHandle() const noexcept {
    return mLibrary.handle();
}

auto NativePlugin::ownerKey() const -> std::string {
    return Detail::ownerKeyOf(*this);
}

auto NativePlugin::logger() const -> Logger& {
    return *LoggerRegistry::getInstance().getOrCreate(name());
}

auto NativePlugin::env() const -> Host::EnvironmentInfo {
    return Host::environment();
}

auto NativePlugin::storage() const -> Storage::PluginStorage& {
    return *Storage::PluginStorage::forPlugin(name());
}

auto NativePlugin::storage(const Storage::StorageBackend backend) const -> Storage::PluginStorage& {
    return *Storage::PluginStorage::forPlugin(name(), backend);
}

auto NativePlugin::sqlite(const std::string_view filename) const -> Expected<std::shared_ptr<Storage::SqliteDatabase>> {
    if (filename.empty()) {
        return storage().sqlite();
    }
    const auto relOrAbs = Storage::Detail::utf8ToPath(filename);
    const auto resolved = relOrAbs.is_absolute() ? relOrAbs : (Host::pluginDataDirectory(name()) / relOrAbs);
    return Storage::SqliteDatabase::open(resolved);
}

} // namespace CloverNT::Plugin
