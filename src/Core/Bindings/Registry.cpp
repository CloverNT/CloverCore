#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bindings/BridgeBinding.hpp>
#include <CloverNT/Core/Bindings/CommandBinding.hpp>
#include <CloverNT/Core/Bindings/EventBinding.hpp>
#include <CloverNT/Core/Bindings/JsHookBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/SystemBinding.hpp>
#include <CloverNT/Core/Bindings/PacketBinding.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Bindings/RuntimeBinding.hpp>
#include <CloverNT/Core/Bindings/StorageBinding.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>
#include <CloverNT/Core/Nt/Bindings/NtModuleBindings.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>

#include <Alka/Alka.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::Bindings {
namespace {

    struct StateBindings {
        std::unique_ptr<PluginManagerApi>                    pluginManager;
        std::unique_ptr<PacketApi>                           packet;
        std::unique_ptr<NtClientApi>                         ntClient;
        Utils::StringMap<std::unique_ptr<JsLogger>>          loggers;
        Utils::StringMap<std::unique_ptr<EventsApi>>         events;
        Utils::StringMap<std::unique_ptr<BridgeApi>>         bridges;
        Utils::StringMap<std::unique_ptr<CommandsApi>>       commands;
        Utils::StringMap<std::unique_ptr<JsHookApi>>         jsHooks;
        Utils::StringMap<std::unique_ptr<BridgePeerApi>>     bridgePeers;
        Utils::StringMap<std::unique_ptr<PluginStorageApi>>  storages;
        Utils::StringMap<std::unique_ptr<PluginStorageApi>>  customStorages;
        Utils::StringMap<std::unique_ptr<SqliteDatabaseApi>> sqliteDatabases;
        Utils::StringMap<std::unique_ptr<PluginConfigApi>>   configs;
    };

    struct BindingRegistry {
        std::mutex                                                 mutex;
        std::unordered_map<JsHost::JsRuntimeState*, StateBindings> instances;
    };

    auto Registry() -> BindingRegistry& {
        static BindingRegistry instance{};
        return instance;
    }

    template <class Api>
    auto ToJsValue(const v8::Local<v8::Context> context, Api* api) -> v8::Local<v8::Value> {
        Alka::ConvertCtx cx{v8::Isolate::GetCurrent(), context};
        return Alka::toJs(cx, api);
    }

    template <class Api, class Factory>
    auto MintSingleton(std::unique_ptr<Api> StateBindings::* slot,
                       const v8::Local<v8::Context>          context,
                       JsHost::JsRuntimeState&               state,
                       Factory&&                             make) -> v8::Local<v8::Value> {
        Api* api;
        {
            auto&                 reg = Registry();
            const std::lock_guard lock(reg.mutex);
            auto&                 slotRef = reg.instances[&state].*slot;
            if (!slotRef) {
                slotRef = make();
            }
            api = slotRef.get();
        }
        return ToJsValue(context, api);
    }

    template <class Api, class Factory>
    auto MintKeyed(Utils::StringMap<std::unique_ptr<Api>> StateBindings::* map,
                   const v8::Local<v8::Context>                            context,
                   JsHost::JsRuntimeState&                                 state,
                   const std::string&                                      key,
                   Factory&&                                               make) -> v8::Local<v8::Value> {
        Api* api;
        {
            auto& [mutex, instances] = Registry();
            const std::lock_guard lock(mutex);
            auto&                 slot = instances[&state].*map;
            auto                  it   = slot.find(key);
            if (it == slot.end()) {
                it = slot.emplace(key, make()).first;
            }
            api = it->second.get();
        }
        return ToJsValue(context, api);
    }

    [[nodiscard]] auto MakeBindingKey(const std::initializer_list<std::string_view> parts) -> std::string {
        std::size_t totalSize = parts.size() > 1 ? parts.size() - 1 : 0;
        for (const auto part: parts) {
            totalSize += part.size();
        }
        std::string key;
        key.reserve(totalSize);
        bool first = true;
        for (const auto part: parts) {
            if (!first) {
                key.push_back('\0');
            }
            first = false;
            key.append(part);
        }
        return key;
    }

    [[nodiscard]] bool KeyMatchesLogicalPlugin(const std::string_view key,
                                               const std::string_view logicalPlugin) noexcept {
        if (key == logicalPlugin) {
            return true;
        }
        return key.size() > logicalPlugin.size() && key.starts_with(logicalPlugin) && key[logicalPlugin.size()] == '\0';
    }

    [[nodiscard]] bool OwnerKeyMatchesLogicalPlugin(const std::string_view ownerKey,
                                                    const std::string_view logicalPlugin) noexcept {
        return CloverNT::Plugin::Detail::LogicalNameOf(ownerKey) == logicalPlugin;
    }

} // namespace

void EnsureAlkaClasses(v8::Isolate* isolate) {
    const v8::HandleScope scope(isolate);
    Alka::registerClass<JsLogger,
                        PluginManagerApi,
                        EventsApi,
                        BridgePeerApi,
                        BridgeApi,
                        JsCommandOutput,
                        CommandsApi,
                        JsHookHandleApi,
                        JsHookApi,
                        PacketApi,
                        StorageCollectionApi,
                        SqliteDatabaseApi,
                        PluginStorageApi,
                        PluginConfigApi,
                        JsEventControl>(isolate);
    RegisterNtAlkaClasses(isolate);
}

auto MintHostEnv(const v8::Local<v8::Context> context, const JsHost::JsRuntimeState& state) -> v8::Local<v8::Value> {
    std::string coreDir;
    {
        std::lock_guard lock(state.mMutex);
        coreDir = state.mCoreDir.string();
    }
    Alka::ConvertCtx cx{v8::Isolate::GetCurrent(), context};
    return Alka::toJs(cx, Host::GetEnvironment(coreDir));
}

auto MintPluginManager(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state) -> v8::Local<v8::Value> {
    return MintSingleton(
            &StateBindings::pluginManager, context, state, [&] { return std::make_unique<PluginManagerApi>(&state); });
}

auto MintPacket(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state) -> v8::Local<v8::Value> {
    return MintSingleton(&StateBindings::packet, context, state, [&] { return std::make_unique<PacketApi>(&state); });
}

auto MintNtClient(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state) -> v8::Local<v8::Value> {
    return MintSingleton(&StateBindings::ntClient, context, state, [] { return std::make_unique<NtClientApi>(); });
}

auto MintLogger(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state, const std::string& scope)
        -> v8::Local<v8::Value> {
    return MintKeyed(&StateBindings::loggers, context, state, scope, [&] {
        return std::make_unique<JsLogger>(state.resolveLogger(scope));
    });
}

auto MintEvents(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return MintKeyed(&StateBindings::events, context, state, ownerName, [&] {
        return std::make_unique<EventsApi>(&state, ownerName);
    });
}

auto MintBridge(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return MintKeyed(&StateBindings::bridges, context, state, ownerName, [&] {
        return std::make_unique<BridgeApi>(&state, ownerName);
    });
}

auto MintCommands(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return MintKeyed(&StateBindings::commands, context, state, ownerName, [&] {
        return std::make_unique<CommandsApi>(&state, ownerName);
    });
}

auto MintJsHook(const v8::Local<v8::Context> context, JsHost::JsRuntimeState& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return MintKeyed(&StateBindings::jsHooks, context, state, ownerName, [&] {
        return std::make_unique<JsHookApi>(&state, ownerName);
    });
}

auto MintStorage(const v8::Local<v8::Context>             context,
                 JsHost::JsRuntimeState&                  state,
                 const std::string&                       pluginName,
                 const CloverNT::Storage::StorageOptions& options) -> v8::Local<v8::Value> {
    const std::string logical{CloverNT::Plugin::Detail::LogicalNameOf(pluginName)};
    if (options.filePath.empty()) {
        auto opened = CloverNT::Storage::PluginStorage::open(logical, options);
        if (!opened) {
            throw Alka::JsException(opened.error().message);
        }
        PluginStorageApi* api;
        {
            auto& [mutex, instances] = Registry();
            const std::lock_guard lock(mutex);
            auto&                 slot = instances[&state].storages;
            auto                  it   = slot.find(logical);
            if (it == slot.end() || !it->second || !it->second->isOpen() ||
                it->second->underlying().get() != opened->get()) {
                it = slot.insert_or_assign(logical, std::make_unique<PluginStorageApi>(std::move(*opened))).first;
            }
            api = it->second.get();
        }
        return ToJsValue(context, api);
    }

    CloverNT::Storage::StorageOptions resolvedOpts = options;
    if (!resolvedOpts.filePath.is_absolute()) {
        resolvedOpts.filePath = Host::GetPluginDataDirectory(logical) / resolvedOpts.filePath;
    }
    std::error_code ec;
    if (const auto normPath = std::filesystem::weakly_canonical(resolvedOpts.filePath, ec); !ec && !normPath.empty()) {
        resolvedOpts.filePath = normPath;
    } else {
        resolvedOpts.filePath = resolvedOpts.filePath.lexically_normal();
    }
    const std::string cacheKey = MakeBindingKey({logical,
                                                 Utils::PathToUtf8(resolvedOpts.filePath),
                                                 resolvedOpts.backend.has_value()
                                                         ? CloverNT::Storage::StorageBackendName(*resolvedOpts.backend)
                                                         : std::string_view{"auto"}});
    PluginStorageApi* api;
    {
        auto& [mutex, instances] = Registry();
        const std::lock_guard lock(mutex);
        auto&                 slot = instances[&state].customStorages;
        auto                  it   = slot.find(cacheKey);
        if (it == slot.end() || !it->second || !it->second->isOpen()) {
            auto opened = CloverNT::Storage::PluginStorage::open(logical, resolvedOpts);
            if (!opened) {
                throw Alka::JsException(opened.error().message);
            }
            it = slot.insert_or_assign(cacheKey, std::make_unique<PluginStorageApi>(std::move(*opened))).first;
        }
        api = it->second.get();
    }
    return ToJsValue(context, api);
}

auto MintSqlite(const v8::Local<v8::Context> context,
                JsHost::JsRuntimeState&      state,
                const std::string&           pluginName,
                const std::string&           filename,
                const bool                   readOnly) -> v8::Local<v8::Value> {
    const std::string logical{CloverNT::Plugin::Detail::LogicalNameOf(pluginName)};
    if (filename.empty() && !readOnly) {
        auto store = CloverNT::Storage::PluginStorage::forPlugin(logical);
        if (store && store->backend() == CloverNT::Storage::StorageBackend::Sqlite) {
            auto db = store->sqlite();
            if (!db) {
                throw Alka::JsException(db.error().message);
            }
            const std::string  key = MakeBindingKey({logical, "default", Utils::PathToUtf8((*db)->filePath())});
            SqliteDatabaseApi* api;
            {
                auto& [mutex, instances] = Registry();
                const std::lock_guard lock(mutex);
                auto&                 slot = instances[&state].sqliteDatabases;
                auto                  it   = slot.find(key);
                if (it == slot.end()) {
                    it = slot.emplace(key, std::make_unique<SqliteDatabaseApi>(std::move(*db))).first;
                } else {
                    it->second->setDatabase(std::move(*db));
                }
                api = it->second.get();
            }
            return ToJsValue(context, api);
        }
    }

    if (filename == ":memory:") {
        auto opened = CloverNT::Storage::SqliteDatabase::open(Utils::Utf8ToPath(":memory:"), readOnly);
        if (!opened) {
            throw Alka::JsException(opened.error().message);
        }
        static std::atomic<std::uint64_t> sMemSeq{0};
        const std::string                 memKey = MakeBindingKey({logical, ":memory:", std::to_string(++sMemSeq)});
        SqliteDatabaseApi*                api    = nullptr;
        {
            auto& [mutex, instances] = Registry();
            const std::lock_guard lock(mutex);
            auto&                 slot        = instances[&state].sqliteDatabases;
            const std::string     memPrefix   = MakeBindingKey({logical, ":memory:"}) + '\0';
            std::size_t           closedCount = 0;
            for (const auto& [k, v]: slot) {
                if (k.starts_with(memPrefix) && v && !v->isOpen()) {
                    ++closedCount;
                }
            }
            if (closedCount > 8) {
                std::vector<std::unique_ptr<SqliteDatabaseApi>> closedMemDbs;
                for (auto it = slot.begin(); it != slot.end() && closedCount > 8;) {
                    if (it->first.starts_with(memPrefix) && it->second && !it->second->isOpen()) {
                        closedMemDbs.push_back(std::move(it->second));
                        it = slot.erase(it);
                        --closedCount;
                    } else {
                        ++it;
                    }
                }
            }
            auto [it, inserted] = slot.emplace(memKey, std::make_unique<SqliteDatabaseApi>(std::move(*opened)));
            (void) inserted;
            api = it->second.get();
        }
        return ToJsValue(context, api);
    }

    std::filesystem::path targetPath;
    if (filename.empty()) {
        targetPath = Host::GetPluginDataDirectory(logical) / "storage.db";
    } else {
        const auto relOrAbs = Utils::Utf8ToPath(filename);
        targetPath          = relOrAbs.is_absolute() ? relOrAbs : Host::GetPluginDataDirectory(logical) / relOrAbs;
    }
    std::error_code ec;
    if (const auto norm = std::filesystem::weakly_canonical(targetPath, ec); !ec && !norm.empty()) {
        targetPath = norm;
    } else {
        targetPath = targetPath.lexically_normal();
    }

    const std::string cacheKey = MakeBindingKey({logical, Utils::PathToUtf8(targetPath), readOnly ? "ro" : "rw"});

    SqliteDatabaseApi* api;
    {
        auto& [mutex, instances] = Registry();
        const std::lock_guard lock(mutex);
        auto&                 slot = instances[&state].sqliteDatabases;
        auto                  it   = slot.find(cacheKey);
        if (it == slot.end() || !it->second->isOpen()) {
            auto opened = CloverNT::Storage::SqliteDatabase::open(targetPath, readOnly);
            if (!opened) {
                throw Alka::JsException(opened.error().message);
            }
            if (it == slot.end()) {
                it = slot.emplace(cacheKey, std::make_unique<SqliteDatabaseApi>(std::move(*opened))).first;
            } else {
                it->second->setDatabase(std::move(*opened));
            }
        }
        api = it->second.get();
    }
    return ToJsValue(context, api);
}

auto MintConfig(const v8::Local<v8::Context>               context,
                JsHost::JsRuntimeState&                    state,
                const std::string&                         pluginName,
                const std::optional<Reflect::BridgeValue>& defaults) -> v8::Local<v8::Value> {
    const std::string logical{CloverNT::Plugin::Detail::LogicalNameOf(pluginName)};
    PluginConfigApi*  api;
    {
        auto& [mutex, instances] = Registry();
        const std::lock_guard lock(mutex);
        auto&                 slot = instances[&state].configs;
        auto                  it   = slot.find(logical);
        if (it == slot.end()) {
            it = slot.emplace(logical,
                              std::make_unique<PluginConfigApi>(CloverNT::Storage::RawPluginConfig::forPlugin(logical)))
                         .first;
        }
        api = it->second.get();
        if (defaults.has_value() && api != nullptr) {
            api->setDefaults(*defaults);
        }
    }
    return ToJsValue(context, api);
}

auto AcquireBridgePeer(JsHost::JsRuntimeState* state, const std::string& callerOwner, std::string targetPlugin)
        -> BridgePeerApi* {
    if (state == nullptr) {
        return nullptr;
    }
    if (targetPlugin.empty()) {
        throw Alka::JsException("peer plugin name cannot be empty");
    }
    std::string key = MakeBindingKey({callerOwner, targetPlugin});

    auto& [mutex, instances] = Registry();
    const std::lock_guard lock(mutex);
    auto&                 peers = instances[state].bridgePeers;
    auto                  it    = peers.find(key);
    if (it == peers.end()) {
        it = peers.emplace(std::move(key), std::make_unique<BridgePeerApi>(state, callerOwner, std::move(targetPlugin)))
                     .first;
    }
    return it->second.get();
}

void EvictPluginBindings(JsHost::JsRuntimeState& state, v8::Isolate*, const std::string_view logicalPlugin) {
    if (logicalPlugin.empty()) {
        return;
    }
    std::vector<std::unique_ptr<JsLogger>>          doomedLoggers;
    std::vector<std::unique_ptr<PluginStorageApi>>  doomedStorages;
    std::vector<std::unique_ptr<SqliteDatabaseApi>> doomedSqlites;
    std::vector<std::unique_ptr<PluginConfigApi>>   doomedConfigs;
    std::vector<std::unique_ptr<EventsApi>>         doomedEvents;
    std::vector<std::unique_ptr<BridgeApi>>         doomedBridges;
    std::vector<std::unique_ptr<CommandsApi>>       doomedCommands;
    std::vector<std::unique_ptr<JsHookApi>>         doomedJsHooks;
    std::vector<std::unique_ptr<BridgePeerApi>>     doomedPeers;
    {
        auto& [mutex, instances] = Registry();
        const std::lock_guard lock(mutex);
        const auto            instIt = instances.find(&state);
        if (instIt == instances.end()) {
            return;
        }
        auto& sb = instIt->second;

        for (auto it = sb.loggers.begin(); it != sb.loggers.end();) {
            if (OwnerKeyMatchesLogicalPlugin(it->first, logicalPlugin)) {
                doomedLoggers.push_back(std::move(it->second));
                it = sb.loggers.erase(it);
            } else {
                ++it;
            }
        }

        if (const auto it = sb.storages.find(logicalPlugin); it != sb.storages.end()) {
            doomedStorages.push_back(std::move(it->second));
            sb.storages.erase(it);
        }
        for (auto it = sb.customStorages.begin(); it != sb.customStorages.end();) {
            if (KeyMatchesLogicalPlugin(it->first, logicalPlugin)) {
                doomedStorages.push_back(std::move(it->second));
                it = sb.customStorages.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = sb.sqliteDatabases.begin(); it != sb.sqliteDatabases.end();) {
            if (KeyMatchesLogicalPlugin(it->first, logicalPlugin)) {
                doomedSqlites.push_back(std::move(it->second));
                it = sb.sqliteDatabases.erase(it);
            } else {
                ++it;
            }
        }
        if (const auto it = sb.configs.find(logicalPlugin); it != sb.configs.end()) {
            doomedConfigs.push_back(std::move(it->second));
            sb.configs.erase(it);
        }
        for (auto it = sb.events.begin(); it != sb.events.end();) {
            if (OwnerKeyMatchesLogicalPlugin(it->first, logicalPlugin)) {
                doomedEvents.push_back(std::move(it->second));
                it = sb.events.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = sb.bridges.begin(); it != sb.bridges.end();) {
            if (OwnerKeyMatchesLogicalPlugin(it->first, logicalPlugin)) {
                doomedBridges.push_back(std::move(it->second));
                it = sb.bridges.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = sb.commands.begin(); it != sb.commands.end();) {
            if (OwnerKeyMatchesLogicalPlugin(it->first, logicalPlugin)) {
                doomedCommands.push_back(std::move(it->second));
                it = sb.commands.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = sb.jsHooks.begin(); it != sb.jsHooks.end();) {
            if (OwnerKeyMatchesLogicalPlugin(it->first, logicalPlugin)) {
                doomedJsHooks.push_back(std::move(it->second));
                it = sb.jsHooks.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = sb.bridgePeers.begin(); it != sb.bridgePeers.end();) {
            const auto nul = it->first.find('\0');
            const auto callerOwner =
                    nul == std::string::npos ? std::string_view{it->first} : std::string_view{it->first}.substr(0, nul);
            const auto targetPlugin =
                    nul == std::string::npos ? std::string_view{} : std::string_view{it->first}.substr(nul + 1);
            if (OwnerKeyMatchesLogicalPlugin(callerOwner, logicalPlugin) ||
                OwnerKeyMatchesLogicalPlugin(targetPlugin, logicalPlugin)) {
                doomedPeers.push_back(std::move(it->second));
                it = sb.bridgePeers.erase(it);
            } else {
                ++it;
            }
        }
    }
}

void ClearBindings(JsHost::JsRuntimeState& state) {
    {
        auto& [mutex, instances] = Registry();
        const std::lock_guard lock(mutex);
        if (const auto it = instances.find(&state); it != instances.end()) {
            StateBindings doomed = std::move(it->second);
            instances.erase(it);
        }
    }
}

} // namespace CloverNT::Core::Bindings
