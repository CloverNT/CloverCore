#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/Core/PluginOwner.hpp>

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

} // namespace CloverNT::Plugin
