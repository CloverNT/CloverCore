#pragma once

#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>

#include <filesystem>
#include <memory>
#include <string_view>
#include <utility>

namespace CloverNT {
class Logger;
}

namespace CloverNT::Plugin {

class PluginContext final {
public:
    explicit PluginContext(NativePlugin& plugin) noexcept : mPlugin(&plugin) {}

    [[nodiscard]] auto plugin() const noexcept -> NativePlugin& {
        return *mPlugin;
    }

    [[nodiscard]] auto name() const noexcept -> std::string_view {
        return mPlugin->name();
    }

    [[nodiscard]] auto ownerKey() const -> std::string {
        return mPlugin->ownerKey();
    }

    [[nodiscard]] auto manifest() const noexcept -> Manifest const& {
        return mPlugin->manifest();
    }

    [[nodiscard]] auto directory() const noexcept -> std::filesystem::path const& {
        return mPlugin->directory();
    }

    [[nodiscard]] auto dataDir() const -> std::filesystem::path {
        return Host::GetPluginDataDirectory(name());
    }

    [[nodiscard]] auto configDir() const -> std::filesystem::path {
        return Host::GetPluginConfigDirectory(name());
    }

    [[nodiscard]] auto env() const -> Host::EnvironmentInfo {
        return mPlugin->env();
    }

    [[nodiscard]] auto logger() const -> Logger& {
        return mPlugin->logger();
    }

    [[nodiscard]] auto storage() const -> Storage::PluginStorage& {
        return *Storage::PluginStorage::forPlugin(name());
    }

    [[nodiscard]] auto storage(const Storage::StorageBackend backend) const -> Storage::PluginStorage& {
        return *Storage::PluginStorage::forPlugin(name(), backend);
    }

    [[nodiscard]] auto sqlite(const std::string_view filename = {}) const
            -> Expected<std::shared_ptr<Storage::SqliteDatabase>> {
        if (filename.empty()) {
            return storage(Storage::StorageBackend::Sqlite).sqlite();
        }
        return Storage::SqliteDatabase::open(dataDir() / std::filesystem::path(filename));
    }

    template <class T>
    [[nodiscard]] auto config(T defaults = {}) const -> Storage::PluginConfig<T> {
        return Storage::PluginConfig<T>{name(), std::move(defaults)};
    }

    template <class EventBusT = Event::EventBus>
    [[nodiscard]] auto events() const -> ScopedEventsFacade<EventBusT> {
        return mPlugin->events<EventBusT>();
    }

    template <class BridgeT = Bridge::Bridge>
    [[nodiscard]] auto bridge() const -> ScopedBridgeFacade<BridgeT> {
        return mPlugin->bridge<BridgeT>();
    }

    template <class CommandRegistryT = Command::CommandRegistry>
    [[nodiscard]] auto commands() const -> ScopedCommandsFacade<CommandRegistryT> {
        return mPlugin->commands<CommandRegistryT>();
    }

    template <class InlineT = JsHook::Inline, class PatchT = JsHook::Patch>
    [[nodiscard]] auto jsHook() const -> ScopedJsHookFacade<InlineT, PatchT> {
        return mPlugin->jsHook<InlineT, PatchT>();
    }

private:
    NativePlugin* mPlugin{};
};

} // namespace CloverNT::Plugin
