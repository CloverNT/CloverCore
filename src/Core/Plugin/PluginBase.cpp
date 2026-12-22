#include <CloverNT/API/Plugin/PluginBase.hpp>

#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>

#include <filesystem>
#include <string_view>

namespace CloverNT::Plugin {

void PluginBase::bindSelf(NativePlugin& plugin) noexcept {
    mSelf = &plugin;
}

void PluginBase::clearSelf() noexcept {
    mSelf = nullptr;
}

NativePlugin& PluginBase::self() const {
    if (mSelf == nullptr) {
        throw InvalidStateException("PluginBase used before it was bound to a plugin");
    }
    return *mSelf;
}

Logger& PluginBase::logger() const {
    return *LoggerRegistry::getInstance().getOrCreate(name());
}

std::string_view PluginBase::name() const {
    return self().name();
}

std::string_view PluginBase::type() const {
    return self().type();
}

Manifest const& PluginBase::manifest() const {
    return self().manifest();
}

std::filesystem::path const& PluginBase::directory() const {
    return self().directory();
}

std::filesystem::path PluginBase::dataDir() const {
    return Host::GetPluginDataDirectory(name());
}

std::filesystem::path PluginBase::configDir() const {
    return Host::GetPluginConfigDirectory(name());
}

Host::EnvironmentInfo PluginBase::env() const {
    return self().env();
}

Storage::PluginStorage& PluginBase::storage() const {
    return self().storage();
}

Storage::PluginStorage& PluginBase::storage(const Storage::StorageBackend backend) const {
    return self().storage(backend);
}

Expected<std::shared_ptr<Storage::SqliteDatabase>> PluginBase::sqlite(const std::string_view filename) const {
    return self().sqlite(filename);
}

} // namespace CloverNT::Plugin
