#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>
#include <CloverNT/Core/PluginOwner.hpp>

#include <Alka/Alka.hpp>

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace CloverNT::Core::Modules::bridge {
namespace {

    struct StateBindings {
        std::unique_ptr<PluginManagerApi>                                  pluginManager;
        std::unique_ptr<PacketApi>                                         packet;
        std::unique_ptr<NtClientApi>                                       ntClient;
        std::unordered_map<std::string, std::unique_ptr<JsLogger>>         loggers;
        std::unordered_map<std::string, std::unique_ptr<EventsApi>>        events;
        std::unordered_map<std::string, std::unique_ptr<BridgeApi>>        bridges;
        std::unordered_map<std::string, std::unique_ptr<BridgePeerApi>>    bridgePeers;
        std::unordered_map<std::string, std::unique_ptr<PluginStorageApi>> storages;
        std::unordered_map<std::string, std::unique_ptr<PluginConfigApi>>  configs;
    };

    struct ImmortalRegistry {
        std::mutex                                           mutex;
        std::unordered_map<JsRuntime::State*, StateBindings> instances;
    };

    auto registry() -> ImmortalRegistry& {
        static auto* const sInstance = new ImmortalRegistry{};
        return *sInstance;
    }

    template <class Api>
    auto toJsValue(const v8::Local<v8::Context> context, Api* api) -> v8::Local<v8::Value> {
        Alka::ConvertCtx cx{v8::Isolate::GetCurrent(), context};
        return Alka::toJs(cx, api);
    }

    template <class Api, class Factory>
    auto mintSingleton(std::unique_ptr<Api> StateBindings::* slot,
                       const v8::Local<v8::Context>          context,
                       JsRuntime::State&                     state,
                       Factory&&                             make) -> v8::Local<v8::Value> {
        Api* api;
        {
            auto&                 reg = registry();
            const std::lock_guard lock(reg.mutex);
            auto&                 slotRef = reg.instances[&state].*slot;
            if (!slotRef) {
                slotRef = make();
            }
            api = slotRef.get();
        }
        return toJsValue(context, api);
    }

    template <class Api, class Factory>
    auto mintKeyed(std::unordered_map<std::string, std::unique_ptr<Api>> StateBindings::* map,
                   const v8::Local<v8::Context>                                           context,
                   JsRuntime::State&                                                      state,
                   const std::string&                                                     key,
                   Factory&& make) -> v8::Local<v8::Value> {
        Api* api;
        {
            auto& [mutex, instances] = registry();
            const std::lock_guard lock(mutex);
            auto&                 slot = instances[&state].*map;
            auto                  it   = slot.find(key);
            if (it == slot.end()) {
                it = slot.emplace(key, make()).first;
            }
            api = it->second.get();
        }
        return toJsValue(context, api);
    }

} // namespace

void ensureAlkaClasses(v8::Isolate* isolate) {
    const v8::HandleScope scope(isolate);
    Alka::registerClass<JsLogger,
                        PluginManagerApi,
                        EventsApi,
                        BridgePeerApi,
                        BridgeApi,
                        PacketApi,
                        PluginStorageApi,
                        PluginConfigApi,
                        JsEventControl,
                        NtAuthApi,
                        NtTicketApi,
                        NtMsgApi,
                        NtRichMediaApi,
                        NtGroupApi,
                        NtFriendApi,
                        NtFileApi,
                        NtUserApi,
                        NtOnlineStatusApi,
                        NtRecentApi,
                        NtAvatarApi,
                        NtEmojiApi,
                        NtSearchApi,
                        NtCollectionApi,
                        NtAlbumApi,
                        NtFileAssistantApi,
                        NtFlashTransferApi,
                        NtSettingApi,
                        NtStorageApi,
                        NtRobotApi,
                        NtGuildApi,
                        NtVasApi,
                        NtSystemApi,
                        NtClientApi>(isolate);
}

auto mintHostEnv(const v8::Local<v8::Context> context, const JsRuntime::State& state) -> v8::Local<v8::Value> {
    std::string coreDir;
    {
        std::lock_guard lock(state.mMutex);
        coreDir = state.mCoreDir.string();
    }
    Alka::ConvertCtx cx{v8::Isolate::GetCurrent(), context};
    return Alka::toJs(cx, Host::environment(coreDir));
}

auto mintPluginManager(const v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value> {
    return mintSingleton(
            &StateBindings::pluginManager, context, state, [&] { return std::make_unique<PluginManagerApi>(&state); });
}

auto mintPacket(const v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value> {
    return mintSingleton(&StateBindings::packet, context, state, [&] { return std::make_unique<PacketApi>(&state); });
}

auto mintNtClient(const v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value> {
    return mintSingleton(&StateBindings::ntClient, context, state, [] { return std::make_unique<NtClientApi>(); });
}

auto mintLogger(const v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& scope)
        -> v8::Local<v8::Value> {
    return mintKeyed(&StateBindings::loggers, context, state, scope, [&] {
        return std::make_unique<JsLogger>(state.resolveLogger(scope));
    });
}

auto mintEvents(const v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return mintKeyed(&StateBindings::events, context, state, ownerName, [&] {
        return std::make_unique<EventsApi>(&state, ownerName);
    });
}

auto mintBridge(const v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return mintKeyed(&StateBindings::bridges, context, state, ownerName, [&] {
        return std::make_unique<BridgeApi>(&state, ownerName);
    });
}

auto mintStorage(const v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& pluginName)
        -> v8::Local<v8::Value> {
    const std::string logical{Plugin::Detail::logicalNameOf(pluginName)};
    return mintKeyed(&StateBindings::storages, context, state, logical, [&] {
        return std::make_unique<PluginStorageApi>(Storage::PluginStorage::forPlugin(logical));
    });
}

auto mintConfig(const v8::Local<v8::Context>               context,
                JsRuntime::State&                          state,
                const std::string&                         pluginName,
                const std::optional<Reflect::BridgeValue>& defaults) -> v8::Local<v8::Value> {
    const std::string logical{Plugin::Detail::logicalNameOf(pluginName)};
    PluginConfigApi*  api;
    {
        auto& [mutex, instances] = registry();
        const std::lock_guard lock(mutex);
        auto&                 slot = instances[&state].configs;
        auto                  it   = slot.find(logical);
        if (it == slot.end()) {
            it = slot.emplace(logical, std::make_unique<PluginConfigApi>(Storage::RawPluginConfig::forPlugin(logical)))
                         .first;
        }
        api = it->second.get();
        if (defaults.has_value() && api != nullptr) {
            api->setDefaults(*defaults);
        }
    }
    return toJsValue(context, api);
}

auto acquireBridgePeer(JsRuntime::State* state, const std::string& callerOwner, std::string targetPlugin)
        -> BridgePeerApi* {
    if (state == nullptr) {
        return nullptr;
    }
    if (targetPlugin.empty()) {
        throw Alka::JsException("peer plugin name cannot be empty");
    }
    std::string key;
    key.reserve(callerOwner.size() + 1 + targetPlugin.size());
    key.append(callerOwner);
    key.push_back('\0');
    key.append(targetPlugin);

    auto&                 reg = registry();
    const std::lock_guard lock(reg.mutex);
    auto&                 peers = reg.instances[state].bridgePeers;
    auto                  it    = peers.find(key);
    if (it == peers.end()) {
        it = peers.emplace(std::move(key), std::make_unique<BridgePeerApi>(state, callerOwner, std::move(targetPlugin)))
                     .first;
    }
    return it->second.get();
}

void clearBindings(JsRuntime::State& state) {
    auto&                 reg = registry();
    const std::lock_guard lock(reg.mutex);
    reg.instances.erase(&state);
}

} // namespace CloverNT::Core::Modules::bridge
