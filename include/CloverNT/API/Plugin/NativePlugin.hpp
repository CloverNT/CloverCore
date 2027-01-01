#pragma once

#include <filesystem>
#include <memory>
#include <optional>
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
namespace Command {
    class CommandRegistry;
} // namespace Command
namespace JsHook {
    struct Inline;
    struct Patch;
} // namespace JsHook
} // namespace CloverNT

namespace CloverNT::Plugin {

class NativePlugin;

namespace Detail {
    void SetUnloadHandler(NativePlugin& plugin, bool (*fn)()) noexcept;
} // namespace Detail

template <class EventBusT>
class ScopedEventsFacade {
public:
    explicit ScopedEventsFacade(std::string ownerKey) noexcept : mOwnerKey(std::move(ownerKey)) {}

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto on(Callback&&                 callback,
                          const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template on<Topic>(std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    auto listen(Callback&& callback, const Event::EventPriority priority = Event::EventPriority::Normal) const
            -> Expected<std::uint64_t> {
        auto sub = on<Topic>(std::forward<Callback>(callback), priority);
        if (!sub) {
            return Unexpected(std::move(sub).error());
        }
        return sub->release();
    }

    template <class Callback>
    [[nodiscard]] auto on(const std::string_view     topic,
                          Callback&&                 callback,
                          const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::on(topic, std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto once(Callback&&                 callback,
                            const Event::EventPriority priority = Event::EventPriority::Normal) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template once<Topic>(std::forward<Callback>(callback), priority, mOwnerKey);
    }

    template <Event::Detail::IsEventTopic Topic, class Callback>
    [[nodiscard]] auto monitor(Callback&& callback) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return EventBusT::template monitor<Topic>(std::forward<Callback>(callback), mOwnerKey);
    }

    template <class... Args>
    auto emit(const std::string_view topic, Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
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
        const ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::expose(name, std::forward<T>(value), options);
    }

    template <class T>
    auto expose(const std::string_view name, T&& value) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::expose(name, std::forward<T>(value));
    }

    template <class Fn, class Opts>
    [[nodiscard]] auto handle(const std::string_view name, Fn&& fn, const Opts& options) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::handle(name, std::forward<Fn>(fn), options);
    }

    template <class Fn>
    [[nodiscard]] auto handle(const std::string_view name, Fn&& fn) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::handle(name, std::forward<Fn>(fn));
    }

    [[nodiscard]] auto peer(const std::string_view targetPlugin) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return BridgeT::peer(targetPlugin);
    }

private:
    std::string mOwnerKey;
};

template <class CommandRegistryT>
class ScopedCommandsFacade {
public:
    explicit ScopedCommandsFacade(std::string ownerKey) noexcept : mOwnerKey(std::move(ownerKey)) {}

    [[nodiscard]] auto command(const std::string_view name, const std::string_view description = {}) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::command(name, description, mOwnerKey);
    }

    [[nodiscard]] auto registerCommand(const std::string_view name, const std::string_view description = {}) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::registerCommand(name, description, mOwnerKey);
    }

    bool unregisterCommand(const std::string_view nameOrQualified) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::unregisterCommand(nameOrQualified, mOwnerKey);
    }

    bool unregisterCommandById(const std::uint64_t id) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::unregisterCommandById(id);
    }

    template <class Values = std::vector<std::string>>
    [[nodiscard]] auto registerSoftEnum(const std::string_view name, Values&& initialValues = {}) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::registerSoftEnum(name, std::forward<Values>(initialValues), mOwnerKey);
    }

    template <class Values = std::vector<std::string>>
    [[nodiscard]] auto softEnum(const std::string_view name, Values&& initialValues = {}) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::softEnum(name, std::forward<Values>(initialValues), mOwnerKey);
    }

    template <class Fn>
    auto use(const std::int32_t priority, Fn&& middleware) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::use(priority, std::forward<Fn>(middleware), mOwnerKey);
    }

    template <class Fn>
    auto use(Fn&& middleware) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::use(0, std::forward<Fn>(middleware), mOwnerKey);
    }

    bool removeMiddleware(const std::uint64_t id) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::removeMiddleware(id);
    }

    template <class Fn>
    auto setPermissionResolver(const std::int32_t priority, Fn&& resolver) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::setPermissionResolver(priority, std::forward<Fn>(resolver), mOwnerKey);
    }

    template <class Fn>
    auto setPermissionResolver(Fn&& resolver) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::setPermissionResolver(0, std::forward<Fn>(resolver), mOwnerKey);
    }

    bool removePermissionResolver(const std::uint64_t id) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::removePermissionResolver(id);
    }

    template <class... Args>
    [[nodiscard]] auto execute(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::execute(std::forward<Args>(args)...);
    }

    template <class... Args>
    [[nodiscard]] auto executeSegments(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::executeSegments(std::forward<Args>(args)...);
    }

    template <class... Args>
    [[nodiscard]] auto complete(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::complete(std::forward<Args>(args)...);
    }

    template <class... Args>
    [[nodiscard]] auto list(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::list(std::forward<Args>(args)...);
    }

    template <class... Args>
    [[nodiscard]] auto find(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::find(std::forward<Args>(args)...);
    }

    [[nodiscard]] auto config() const {
        return CommandRegistryT::config();
    }

    template <class... Args>
    auto setConfig(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::setConfig(std::forward<Args>(args)...);
    }

    auto reloadConfig() const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return CommandRegistryT::reloadConfig();
    }

    [[nodiscard]] auto effectiveChatMode() const {
        return CommandRegistryT::effectiveChatMode();
    }

    [[nodiscard]] bool isChatEnabled() const {
        return CommandRegistryT::isChatEnabled();
    }

private:
    std::string mOwnerKey;
};

template <class InlineT, class PatchT>
class ScopedJsHookFacade {
public:
    explicit ScopedJsHookFacade(std::string ownerKey) noexcept : mOwnerKey(std::move(ownerKey)) {}

    template <class... Args>
    [[nodiscard]] auto inlineHook(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return InlineT::Create(std::forward<Args>(args)...);
    }

    template <class Sig, class... Args>
    [[nodiscard]] auto inlineHook(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return InlineT::template Create<Sig>(std::forward<Args>(args)...);
    }

    template <class... Args>
    [[nodiscard]] auto patch(Args&&... args) const {
        const ScopedOwnerPlugin guard(mOwnerKey);
        return PatchT::Create(std::forward<Args>(args)...);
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

    [[nodiscard]] auto directory() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] auto entryPath() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] bool hasMainEntry() const noexcept {
        return !mEntryPath.empty();
    }
    [[nodiscard]] auto rendererEntryPath() const noexcept -> std::optional<std::filesystem::path> const&;
    [[nodiscard]] auto rendererStagedPath() const noexcept -> std::optional<std::filesystem::path> const&;
    [[nodiscard]] auto rendererGeneration() const noexcept -> std::uint64_t {
        return mRendererGeneration;
    }
    [[nodiscard]] void* nativeHandle() const noexcept;

    [[nodiscard]] auto ownerKey() const -> std::string;
    [[nodiscard]] auto logger() const -> Logger&;
    [[nodiscard]] auto env() const -> Host::EnvironmentInfo;
    [[nodiscard]] auto storage() const -> Storage::PluginStorage&;
    [[nodiscard]] auto storage(Storage::StorageBackend backend) const -> Storage::PluginStorage&;
    [[nodiscard]] auto sqlite(std::string_view filename = {}) const
            -> Expected<std::shared_ptr<Storage::SqliteDatabase>>;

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

    template <class CommandRegistryT = Command::CommandRegistry>
    [[nodiscard]] auto commands() const -> ScopedCommandsFacade<CommandRegistryT> {
        return ScopedCommandsFacade<CommandRegistryT>{ownerKey()};
    }

    template <class InlineT = JsHook::Inline, class PatchT = JsHook::Patch>
    [[nodiscard]] auto jsHook() const -> ScopedJsHookFacade<InlineT, PatchT> {
        return ScopedJsHookFacade<InlineT, PatchT>{ownerKey()};
    }

    [[nodiscard]] bool hasUnloadHandler() const noexcept {
        return mUnloadFn != nullptr;
    }
    [[nodiscard]] bool invokeUnloadHandler() const {
        return mUnloadFn != nullptr ? mUnloadFn() : true;
    }

private:
    std::filesystem::path                mDirectory;
    std::filesystem::path                mEntryPath;
    std::optional<std::filesystem::path> mRendererEntryPath;
    std::optional<std::filesystem::path> mRendererStagedPath;
    std::filesystem::path                mRendererImageDirectory;
    std::uint64_t                        mRendererGeneration{0};
    Utils::DynamicLibrary                mLibrary;
    Callback                             mLoadCallback{};
    UnloadFn                             mUnloadFn{};
    bool                                 mRegistrationOpen{false};
    std::filesystem::path                mImageDirectory;
    std::shared_ptr<Logger>              mLogger;

    friend void Detail::SetUnloadHandler(NativePlugin& plugin, UnloadFn fn) noexcept;
    friend class PluginManager;
    friend struct Detail::PluginAccess;
};

namespace Detail {

    inline void SetUnloadHandler(NativePlugin& plugin, const NativePlugin::UnloadFn fn) noexcept {
        if (plugin.mRegistrationOpen && plugin.mUnloadFn == nullptr && fn != nullptr) {
            plugin.mUnloadFn = fn;
        }
    }

} // namespace Detail

using NativePluginPtr = std::shared_ptr<NativePlugin>;

} // namespace CloverNT::Plugin
