#pragma once

#include <filesystem>
#include <string_view>
#include <utility>

#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/PluginContext.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>

namespace CloverNT {

class Logger;

namespace Plugin {

    class NativePlugin;
    struct Manifest;

    // Base class a native plugin author inherits. Inheriting it binds the plugin instance to its
    // framework-owned NativePlugin and exposes convenient, bound accessors (logger, name, paths, ...),
    // so the lifecycle methods can be written argument-free:
    //
    //   class MyPlugin : public CloverNT::Plugin::PluginBase {
    //   public:
    //       bool load()   { logger().info("loaded from {}", directory().string()); return true; }
    //       bool unload() { return true; }   // optional: defining it makes the plugin unloadable
    //   };
    //   CloverNT_REGISTER_PLUGIN(MyPlugin)
    //
    // The lifecycle (load / optional unload) is detected at compile time via concepts in
    // RegisterHelper.hpp, not through virtual functions.
    class CloverNT_API PluginBase {
    public:
        PluginBase() = default;

        PluginBase(PluginBase const&)            = delete;
        PluginBase& operator=(PluginBase const&) = delete;
        PluginBase(PluginBase&&)                 = delete;
        PluginBase& operator=(PluginBase&&)      = delete;

        // Wired by the registration macro: bindSelf on load, clearSelf on (successful) unload.
        void bindSelf(NativePlugin& plugin) noexcept;
        void clearSelf() noexcept;

        ~PluginBase() = default;

    protected:
        [[nodiscard]] auto self() const -> NativePlugin&; // throws if used before bindSelf

        [[nodiscard]] auto logger() const -> Logger&;
        [[nodiscard]] auto name() const -> std::string_view;
        [[nodiscard]] auto type() const -> std::string_view;
        [[nodiscard]] auto manifest() const -> Manifest const&;
        [[nodiscard]] auto directory() const -> std::filesystem::path const&;
        [[nodiscard]] auto dataDir() const
                -> std::filesystem::path; // Host::GetPluginDataDirectory(name())   -> <root>/data/<name>
        [[nodiscard]] auto configDir() const
                -> std::filesystem::path; // Host::GetPluginConfigDirectory(name()) -> <root>/config/<name>
        [[nodiscard]] auto env() const -> Host::EnvironmentInfo;
        [[nodiscard]] auto storage() const -> Storage::PluginStorage&;
        [[nodiscard]] auto storage(Storage::StorageBackend backend) const -> Storage::PluginStorage&;
        [[nodiscard]] auto sqlite(std::string_view filename = {}) const
                -> Expected<std::shared_ptr<Storage::SqliteDatabase>>;
        [[nodiscard]] auto context() const -> PluginContext {
            return PluginContext{self()};
        }

        template <class T>
        [[nodiscard]] auto config(T defaults = {}) const -> Storage::PluginConfig<T> {
            return Storage::PluginConfig<T>{name(), std::move(defaults)};
        }

        template <class EventBusT = Event::EventBus>
        [[nodiscard]] auto events() const -> ScopedEventsFacade<EventBusT> {
            return self().events<EventBusT>();
        }

        template <class BridgeT = Bridge::Bridge>
        [[nodiscard]] auto bridge() const -> ScopedBridgeFacade<BridgeT> {
            return self().bridge<BridgeT>();
        }

        template <class CommandRegistryT = Command::CommandRegistry>
        [[nodiscard]] auto commands() const -> ScopedCommandsFacade<CommandRegistryT> {
            return self().commands<CommandRegistryT>();
        }

        template <class InlineT = JsHook::Inline, class PatchT = JsHook::Patch>
        [[nodiscard]] auto jsHook() const -> ScopedJsHookFacade<InlineT, PatchT> {
            return self().jsHook<InlineT, PatchT>();
        }

    private:
        NativePlugin* mSelf{};
    };

} // namespace Plugin
} // namespace CloverNT
