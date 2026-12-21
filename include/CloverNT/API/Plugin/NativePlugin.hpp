#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <CloverNT/API/Events/EventTopic.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/API/Utils/DynamicLibrary.hpp>

namespace CloverNT {
class Logger;
namespace Event {
    class EventBus;
} // namespace Event
namespace Bridge {
    class Bridge;
} // namespace Bridge
namespace Nt {
    class NtClient;
    [[nodiscard]] CloverNT_API auto client() noexcept -> NtClient&;
} // namespace Nt
namespace Core::Modules {
    class PluginRuntime;
} // namespace Core::Modules
} // namespace CloverNT

namespace CloverNT::Plugin {

template <class EventBusT>
class ScopedEventsFacade {
public:
    explicit ScopedEventsFacade(std::string ownerKey) noexcept : mOwnerKey(std::move(ownerKey)) {}

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto on(Callback&&                 callback,
                          const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template on<Topic>(std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    auto listen(Callback&& callback, const Event::EventPriority priority = Event::EventPriority::Normal) const
            -> Expected<std::uint64_t> {
        auto sub = on<Topic>(std::forward<Callback>(callback), priority);
        if (!sub) {
            return unexpected(std::move(sub).error());
        }
        return sub->detachToPlugin();
    }

    template <class Callback>
    [[nodiscard]] auto on(const std::string_view     topic,
                          Callback&&                 callback,
                          const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::on(topic, std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto once(Callback&&                 callback,
                            const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template once<Topic>(std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto monitor(Callback&& callback) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template monitor<Topic>(std::forward<Callback>(callback), mOwnerKey);
    }

    template <class... Args>
    auto emit(const std::string_view topic, Args&&... args) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::emit(topic, std::forward<Args>(args)...);
    }

private:
    std::string mOwnerKey;
};

template <class BridgeT>
class ScopedBridgeFacade {
public:
    explicit ScopedBridgeFacade(std::string ownerKey) noexcept : mOwnerKey(std::move(ownerKey)) {}

    template <class T, class Opts>
    auto expose(const std::string_view name, T&& value, const Opts& options) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::expose(name, std::forward<T>(value), options);
    }

    template <class T>
    auto expose(const std::string_view name, T&& value) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::expose(name, std::forward<T>(value));
    }

    template <class Fn, class Opts>
    [[nodiscard]] auto handle(const std::string_view name, Fn&& fn, const Opts& options) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::handle(name, std::forward<Fn>(fn), options);
    }

    template <class Fn>
    [[nodiscard]] auto handle(const std::string_view name, Fn&& fn) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::handle(name, std::forward<Fn>(fn));
    }

    [[nodiscard]] auto peer(const std::string_view targetPlugin) const {
        const Reflect::ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::peer(targetPlugin);
    }

private:
    std::string mOwnerKey;
};

class CloverNT_API NativePlugin : public Plugin {
public:
    using Callback = bool (*)(NativePlugin&);
    using UnloadFn = bool (*)();

    NativePlugin(Manifest manifest, std::filesystem::path directory, std::filesystem::path entryPath);
    ~NativePlugin() override;

    [[nodiscard]] auto  directory() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] auto  entryPath() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] void* nativeHandle() const noexcept;

    [[nodiscard]] auto ownerKey() const -> std::string;
    [[nodiscard]] auto logger() const -> Logger&;
    [[nodiscard]] auto env() const -> Host::EnvironmentInfo;
    [[nodiscard]] auto storage() const -> Storage::PluginStorage&;
    [[nodiscard]] auto storage(Storage::StorageBackend backend) const -> Storage::PluginStorage&;
    [[nodiscard]] auto sqlite(std::string_view filename = {}) const
            -> Expected<std::shared_ptr<Storage::SqliteDatabase>>;
    template <class NtClientT = Nt::NtClient>
    [[nodiscard]] auto nt() const noexcept -> NtClientT& {
        return Nt::client();
    }

    template <class T>
    [[nodiscard]] auto config(T defaults = {}) const -> Storage::PluginConfig<T> {
        return Storage::PluginConfig<T>{name(), std::move(defaults)};
    }

    template <class EventBusT = Event::EventBus>
    [[nodiscard]] auto events() const -> ScopedEventsFacade<EventBusT> {
        return ScopedEventsFacade<EventBusT>{ownerKey()};
    }

    template <class BridgeT = Bridge::Bridge>
    [[nodiscard]] auto bridge() const -> ScopedBridgeFacade<BridgeT> {
        return ScopedBridgeFacade<BridgeT>{ownerKey()};
    }

    [[nodiscard]] bool hasUnloadHandler() const noexcept {
        return mUnloadFn != nullptr;
    }
    [[nodiscard]] bool invokeUnloadHandler() const {
        return mUnloadFn != nullptr ? mUnloadFn() : true;
    }

private:
    std::filesystem::path mDirectory;
    std::filesystem::path mEntryPath;
    Utils::DynamicLibrary mLibrary;
    Callback              mLoadCallback{};
    UnloadFn              mUnloadFn{};
    std::filesystem::path mImageDirectory;

    friend void setUnloadHandler(NativePlugin& plugin, UnloadFn fn) noexcept;
    friend class PluginManager;
    friend class Core::Modules::PluginRuntime;
};

inline void setUnloadHandler(NativePlugin& plugin, const NativePlugin::UnloadFn fn) noexcept {
    plugin.mUnloadFn = fn;
}

using NativePluginPtr = std::shared_ptr<NativePlugin>;

} // namespace CloverNT::Plugin
