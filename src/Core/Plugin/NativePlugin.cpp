#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>

#include <filesystem>
#include <utility>

namespace CloverNT::Plugin {

NativePlugin::NativePlugin(Manifest manifest, std::filesystem::path directory, std::filesystem::path entryPath)
    : Plugin(std::move(manifest), false),
      mDirectory(std::move(directory)),
      mEntryPath(std::move(entryPath)),
      mLogger(LoggerRegistry::getInstance().getOrCreate(name())) {}

NativePlugin::~NativePlugin() = default;

auto NativePlugin::directory() const noexcept -> std::filesystem::path const& {
    return mDirectory;
}

auto NativePlugin::entryPath() const noexcept -> std::filesystem::path const& {
    return mEntryPath;
}

auto NativePlugin::rendererEntryPath() const noexcept -> std::optional<std::filesystem::path> const& {
    return mRendererEntryPath;
}

auto NativePlugin::rendererStagedPath() const noexcept -> std::optional<std::filesystem::path> const& {
    return mRendererStagedPath;
}

void* NativePlugin::nativeHandle() const noexcept {
    return mLibrary.handle();
}

auto NativePlugin::ownerKey() const -> std::string {
    return Core::Plugin::OwnerKeyOf(*this);
}

auto NativePlugin::logger() const -> Logger& {
    return *mLogger;
}

auto NativePlugin::env() const -> Host::EnvironmentInfo {
    return Host::GetEnvironment();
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
    const auto relOrAbs = Utils::Utf8ToPath(filename);
    const auto resolved = relOrAbs.is_absolute() ? relOrAbs : (Host::GetPluginDataDirectory(name()) / relOrAbs);
    return Storage::SqliteDatabase::open(resolved);
}

} // namespace CloverNT::Plugin
