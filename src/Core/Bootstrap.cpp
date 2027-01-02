#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Bootstrap.hpp>
#include <CloverNT/Core/JsHost/JsRuntime.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Platform/DllEventSource.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

namespace CloverNT::Memory {
void FlushAndReleaseScanCache() noexcept;
}
#include <CloverNT/Nt/Services.hpp>

#include <chrono>
#include <optional>
#include <string>

namespace CloverNT::Core::Bootstrap {
namespace {

    auto RegisterCoreSubsystems(Subsystems::SubsystemManager& manager) -> Expected<void> {
        if (auto r = manager.registerSubsystem<Subsystems::EventRuntime>("EventRuntime", "CloverNT event bus."); !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Subsystems::BridgeRuntime>(
                    "BridgeRuntime",
                    "Manage CloverNT cross-language bridge, streams, and shared memory.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Subsystems::HookRuntime>(
                    "HookRuntime",
                    "Manage CloverNT memory hooks and patches.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Subsystems::JsHookRuntime>(
                    "JsHookRuntime",
                    "Deep V8 Ignition bytecode inline hooking and patching.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime, Subsystems::HookRuntime>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Nt::NtSubsystem>(
                    "NtSubsystem",
                    "QQNT session bridge, event router, callback correlator, packet adapter, and async IO pool.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime, Subsystems::BridgeRuntime>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Subsystems::CommandRuntime>(
                    "CommandRuntime",
                    "Unified QQ chat, programmatic, and remote debug command subsystem.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime, Nt::NtSubsystem>());
            !r) {
            return r;
        }
        if (auto r = manager.registerSubsystem<Plugin::PluginRuntime>(
                    "PluginRuntime",
                    "Load and unload CloverNT native, JS/TS plugins.",
                    Subsystems::SubsystemDeps<Subsystems::EventRuntime,
                                              Subsystems::BridgeRuntime,
                                              Subsystems::HookRuntime,
                                              Nt::NtSubsystem,
                                              Subsystems::CommandRuntime>());
            !r) {
            return r;
        }
        return {};
    }

    auto EnableCoreRuntimes(Subsystems::SubsystemManager& manager) -> Expected<void> {
        if (auto r = manager.enableSubsystem<Subsystems::EventRuntime>(); !r) {
            return r;
        }
        if (auto r = manager.enableSubsystem<Subsystems::BridgeRuntime>(); !r) {
            return r;
        }
        if (auto r = manager.enableSubsystem<Subsystems::HookRuntime>(); !r) {
            return r;
        }
        if (auto r = manager.enableSubsystem<Subsystems::JsHookRuntime>(); !r) {
            return r;
        }
        if (auto r = manager.enableSubsystem<Nt::NtSubsystem>(); !r) {
            return r;
        }
        if (auto r = manager.enableSubsystem<Subsystems::CommandRuntime>(); !r) {
            return r;
        }
        if (auto cmdRuntime = manager.getSubsystem<Subsystems::CommandRuntime>()) {
            cmdRuntime->setChatSender([](CloverNT::Nt::Peer peer, CloverNT::Nt::SendableMessage msg) {
                return CloverNT::Nt::Client().message().sendMessage(std::move(peer), std::move(msg));
            });
            cmdRuntime->setForwardSender([](CloverNT::Nt::Peer                     peer,
                                            std::vector<CloverNT::Nt::ForwardNode> nodes,
                                            std::string                            prompt,
                                            std::string                            summary,
                                            std::string                            source) {
                return CloverNT::Nt::Client().message().sendForwardNodes(
                        std::move(peer), std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
            });
            cmdRuntime->setReactionSender(
                    [](CloverNT::Nt::Peer peer, std::string msgId, std::string emojiId, const bool set) {
                        return CloverNT::Nt::Client().message().setEmojiLike(
                                std::move(peer), std::move(msgId), std::move(emojiId), set);
                    });
            cmdRuntime->setQuotedMessageFetcher([](CloverNT::Nt::Peer peer, std::string msgId) {
                return CloverNT::Nt::Client().message().getMessage(std::move(peer), std::move(msgId));
            });
            cmdRuntime->setQuotedMessageBySeqFetcher([](CloverNT::Nt::Peer peer, const std::int64_t msgSeq) {
                return CloverNT::Nt::Client().message().getSingleMessageBySeq(std::move(peer), msgSeq);
            });
            cmdRuntime->setGroupMemberRoleResolver(
                    [](const std::int64_t groupId,
                       std::int64_t       senderUin,
                       std::string        senderUid) -> CloverNT::Async::Future<std::optional<std::string>> {
                        constexpr auto kRoleCacheTtl = std::chrono::seconds(60);
                        auto&          store         = CloverNT::Core::Nt::NtStore::instance();

                        if (senderUin <= 0 && !senderUid.empty()) {
                            senderUin = store.getUin(senderUid);
                        }
                        if (senderUid.empty() && senderUin > 0) {
                            senderUid = store.getUid(senderUin);
                        }

                        if (auto cached = store.getFreshGroupMemberRole(groupId, senderUid, senderUin, kRoleCacheTtl);
                            cached && !cached->empty()) {
                            co_return cached;
                        }

                        auto groupSvc = CloverNT::Nt::Client().group();
                        if (senderUin <= 0 && !senderUid.empty()) {
                            if (auto uinRes = co_await CloverNT::Nt::Client().user().resolveUin(senderUid);
                                uinRes && *uinRes > 0) {
                                senderUin = *uinRes;
                            }
                        }

                        if (senderUin > 0) {
                            if (auto fresh = co_await groupSvc.getMemberInfo(groupId, senderUin, true);
                                fresh && fresh->has_value() && !(*fresh)->role.empty()) {
                                co_return (*fresh)->role;
                            }
                            if (auto local = co_await groupSvc.getMemberInfo(groupId, senderUin, false);
                                local && local->has_value() && !(*local)->role.empty()) {
                                co_return (*local)->role;
                            }
                        } else if (!senderUid.empty()) {
                            if (auto list = co_await groupSvc.getMemberList(groupId, true); list) {
                                for (const auto& m: *list) {
                                    if (m.uid == senderUid && !m.role.empty()) {
                                        co_return m.role;
                                    }
                                }
                            }
                        }

                        if (auto stale = store.getFreshGroupMemberRole(
                                    groupId, senderUid, senderUin, std::chrono::milliseconds::zero());
                            stale && !stale->empty()) {
                            co_return stale;
                        }
                        if (const auto grp = store.getGroup(groupId)) {
                            if ((!grp->ownerUid.empty() && grp->ownerUid == senderUid) ||
                                (grp->ownerUin > 0 && grp->ownerUin == senderUin)) {
                                co_return std::optional<std::string>{"owner"};
                            }
                        }
                        co_return std::nullopt;
                    });
        }
        return {};
    }

} // namespace

auto InitializeCoreRuntime() -> Expected<void> {
    Utils::System::InitializeProcessShutdownProbe();
    (void) CoreLogger();
    JsHost::JsRuntime::ensureStaticPools();

    auto& manager     = Subsystems::SubsystemManager::getInstance();
    auto  initialized = manager.initialize();
    if (!initialized) {
        return Unexpected(initialized.error());
    }
    if (*initialized) {
        if (auto r = RegisterCoreSubsystems(manager); !r) {
            return r;
        }
    }
    if (auto r = manager.loadAll(); !r) {
        return r;
    }
    if (auto r = EnableCoreRuntimes(manager); !r) {
        return r;
    }

    Memory::FlushAndReleaseScanCache();
    Platform::StartDllEventSource();
    return {};
}

auto AttachNodeEnvironment(const Platform::EnvironmentContext& environment) -> Expected<void> {
    Platform::NodeEnvironment::publish(environment);
    JsHost::InstallReflectBufferAllocator(environment.isolate);
    if (auto* const jsHookRt = Subsystems::JsHookRuntime::Current();
        jsHookRt != nullptr && environment.isolate != nullptr) {
        const v8::HandleScope scope(environment.isolate);
        if (const auto ctx = environment.isolate->GetCurrentContext(); !ctx.IsEmpty()) {
            (void) jsHookRt->ensureAttached(environment.isolate, ctx, /*installCompilerHooks=*/true);
        }
    }
    if (auto* const ntSub = Nt::NtSubsystem::Current(); ntSub != nullptr) {
        ntSub->onNodeEnvironmentAttached();
    }
    return Subsystems::SubsystemManager::getInstance().enableAll();
}

void StopNodeBridge() noexcept {
    if (const auto* const jsHookRt = Subsystems::JsHookRuntime::Current(); jsHookRt != nullptr) {
        jsHookRt->detachIsolate();
    }
    if (auto* const ntSub = Nt::NtSubsystem::Current(); ntSub != nullptr) {
        ntSub->onNodeEnvironmentDetaching();
    }
    Platform::NodeEnvironment::markStopped();
}

auto ShutdownCoreRuntime() -> Expected<void> {
    StopNodeBridge();
    Platform::StopDllEventSource();
    auto destroyed = Subsystems::SubsystemManager::getInstance().destroy();
    Platform::NodeEnvironment::clear();
    Logger::flushAll();
    return destroyed;
}

} // namespace CloverNT::Core::Bootstrap
