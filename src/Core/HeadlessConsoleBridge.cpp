#include <CloverNT/Core/HeadlessConsoleBridge.hpp>

#include <CloverNT/API/Command/Command.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::HeadlessConsoleBridge {

namespace {

    enum HostHighlightKind : std::int32_t {
        kHlDefault        = 0,
        kHlValidCommand   = 1,
        kHlInvalidCommand = 2,
        kHlSubcommand     = 3,
        kHlFlag           = 4,
        kHlString         = 5,
        kHlNumber         = 6,
        kHlDuration       = 7,
        kHlEnum           = 8,
        kHlMention        = 9,
        kHlError          = 10,
    };

    using HostCompletionEmitFn = void(CloverNT_KERNEL_CALL*)(const char* value,
                                                             const char* display,
                                                             const char* description,
                                                             const char* badge,
                                                             std::size_t replaceStartByte,
                                                             std::size_t replaceLengthBytes,
                                                             CloverBool  appendSpace,
                                                             void*       emitCtx);

    using HostHighlightEmitFn = void(CloverNT_KERNEL_CALL*)(std::size_t       startByte,
                                                            std::size_t       lengthBytes,
                                                            HostHighlightKind kind,
                                                            void*             emitCtx);

    using HostHintEmitFn = void(CloverNT_KERNEL_CALL*)(const char* ghostHintUtf8,
                                                       CloverBool  acceptsOnRight,
                                                       void*       emitCtx);

    struct HostConsoleProvider {
        void(CloverNT_KERNEL_CALL* onExecute)(const char* lineUtf8, void* user);
        void(CloverNT_KERNEL_CALL* onComplete)(
                const char* lineUtf8, std::size_t cursorBytes, HostCompletionEmitFn emit, void* emitCtx, void* user);
        void(CloverNT_KERNEL_CALL* onAnalyze)(const char*         lineUtf8,
                                              std::size_t         cursorBytes,
                                              HostHighlightEmitFn emitSpan,
                                              HostHintEmitFn      emitHint,
                                              void*               emitCtx,
                                              void*               user);
        void* user;
    };

    using RequestShutdownFn    = void(CloverNT_KERNEL_CALL*)(std::int32_t exitCode);
    using ConsoleWriteFn       = void(CloverNT_KERNEL_CALL*)(const char* textUtf8, CloverBool mirrorToLog);
    using ConsoleClearFn       = void(CloverNT_KERNEL_CALL*)();
    using RegisterProviderFn   = CloverBool(CloverNT_KERNEL_CALL*)(const HostConsoleProvider* provider);
    using UnregisterProviderFn = void(CloverNT_KERNEL_CALL*)();
    using StringItemCb         = void(CloverNT_KERNEL_CALL*)(const char* value, void* user);
    using EnumLoggersFn        = std::size_t(CloverNT_KERNEL_CALL*)(StringItemCb cb, void* user);
    using SetLoggerLevelFn     = CloverBool(CloverNT_KERNEL_CALL*)(const char* categoryOrStar, CloverLogLevel level);

    struct HostConsoleSymbols {
        RequestShutdownFn    requestShutdown{};
        ConsoleWriteFn       consoleWrite{};
        ConsoleClearFn       consoleClear{};
        RegisterProviderFn   registerProvider{};
        UnregisterProviderFn unregisterProvider{};
        EnumLoggersFn        enumLoggers{};
        SetLoggerLevelFn     setLoggerLevel{};
    };

    auto ResolveSymbols() noexcept -> const HostConsoleSymbols& {
        static const HostConsoleSymbols s{
                .requestShutdown = reinterpret_cast<RequestShutdownFn>(
                        ::CloverNT::Host::ResolveHostSymbol("CloverHostRequestShutdown")),
                .consoleWrite =
                        reinterpret_cast<ConsoleWriteFn>(::CloverNT::Host::ResolveHostSymbol("CloverHostConsoleWrite")),
                .consoleClear =
                        reinterpret_cast<ConsoleClearFn>(::CloverNT::Host::ResolveHostSymbol("CloverHostConsoleClear")),
                .registerProvider = reinterpret_cast<RegisterProviderFn>(
                        ::CloverNT::Host::ResolveHostSymbol("CloverHostRegisterConsoleProvider")),
                .unregisterProvider = reinterpret_cast<UnregisterProviderFn>(
                        ::CloverNT::Host::ResolveHostSymbol("CloverHostUnregisterConsoleProvider")),
                .enumLoggers =
                        reinterpret_cast<EnumLoggersFn>(::CloverNT::Host::ResolveHostSymbol("CloverHostEnumLoggers")),
                .setLoggerLevel = reinterpret_cast<SetLoggerLevelFn>(
                        ::CloverNT::Host::ResolveHostSymbol("CloverHostSetLoggerLevel")),
        };
        return s;
    }

    struct BridgeState {
        std::mutex                                        mutex;
        bool                                              attached{false};
        std::vector<::CloverNT::Command::CommandHandleId> commandIds;
    };

    auto State() -> BridgeState& {
        static BridgeState instance;
        return instance;
    }

    constexpr std::string_view kOwnerKey        = "CloverCore";
    constexpr std::string_view kPluginsSoftEnum = "clover:plugins";
    constexpr std::string_view kLoggersSoftEnum = "clover:loggers";

    void WriteConsoleLine(const std::string_view text, const bool mirrorToLog = true) noexcept {
        if (text.empty()) {
            return;
        }
        const auto& syms = ResolveSymbols();
        if (syms.consoleWrite != nullptr) {
            const std::string owned(text);
            syms.consoleWrite(owned.c_str(), mirrorToLog ? 1 : 0);
            return;
        }
        if (const auto emit = reinterpret_cast<void(CloverNT_KERNEL_CALL*)(const char*)>(
                    ::CloverNT::Host::ResolveHostSymbol("CloverConsoleEmit"));
            emit != nullptr) {
            std::string owned(text);
            if (owned.back() != '\n') {
                owned.push_back('\n');
            }
            emit(owned.c_str());
        }
    }

    auto CollectLoggerNames() -> std::vector<std::string> {
        std::set<std::string> names;
        names.insert("*");
        const auto& syms = ResolveSymbols();
        if (syms.enumLoggers != nullptr) {
            auto collect = +[](const char* const title, void* const user) {
                if (title != nullptr && title[0] != '\0' && user != nullptr) {
                    static_cast<std::set<std::string>*>(user)->emplace(title);
                }
            };
            (void) syms.enumLoggers(collect, &names);
        }
        for (const auto& logger: ::CloverNT::LoggerRegistry::getInstance().loggers()) {
            if (logger) {
                if (auto title = logger->title(); !title.empty()) {
                    names.insert(std::move(title));
                }
            }
        }
        return std::vector<std::string>(names.begin(), names.end());
    }

    void RefreshDynamicSoftEnums() noexcept {
        try {
            if (const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                        .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>()) {
                const auto               listings = pr->scan();
                std::vector<std::string> pluginNames;
                pluginNames.reserve(listings.size());
                for (const auto& item: listings) {
                    if (!item.name.empty()) {
                        pluginNames.push_back(item.name);
                    }
                }
                (void) ::CloverNT::Command::CommandRegistry::setSoftEnumValues(kPluginsSoftEnum,
                                                                               std::move(pluginNames));
            }
            (void) ::CloverNT::Command::CommandRegistry::setSoftEnumValues(kLoggersSoftEnum, CollectLoggerNames());
        } catch (...) {}
    }

    [[nodiscard]] auto FormatUptime(const std::int64_t ms) -> std::string {
        const auto totalSec = ms / 1000;
        const auto days     = totalSec / 86400;
        const auto hours    = (totalSec % 86400) / 3600;
        const auto mins     = (totalSec % 3600) / 60;
        const auto secs     = totalSec % 60;
        if (days > 0) {
            return std::format("{}d {}h {}m {}s", days, hours, mins, secs);
        }
        if (hours > 0) {
            return std::format("{}h {}m {}s", hours, mins, secs);
        }
        if (mins > 0) {
            return std::format("{}m {}s", mins, secs);
        }
        return std::format("{}s", secs);
    }

    [[nodiscard]] auto MapHighlightKind(const ::CloverNT::Command::CommandHighlightKind kind) noexcept
            -> HostHighlightKind {
        using ::CloverNT::Command::CommandHighlightKind;
        switch (kind) {
        case CommandHighlightKind::ValidCommand:
            return kHlValidCommand;
        case CommandHighlightKind::InvalidCommand:
            return kHlInvalidCommand;
        case CommandHighlightKind::Subcommand:
            return kHlSubcommand;
        case CommandHighlightKind::Flag:
            return kHlFlag;
        case CommandHighlightKind::String:
            return kHlString;
        case CommandHighlightKind::Number:
            return kHlNumber;
        case CommandHighlightKind::Duration:
            return kHlDuration;
        case CommandHighlightKind::Enum:
            return kHlEnum;
        case CommandHighlightKind::Mention:
            return kHlMention;
        case CommandHighlightKind::Error:
            return kHlError;
        case CommandHighlightKind::Default:
        default:
            return kHlDefault;
        }
    }

    void
    PrintExecutionResult(const ::CloverNT::Expected<::CloverNT::Command::CommandExecutionResult>& result) noexcept {
        try {
            if (!result) {
                WriteConsoleLine(std::format("\x1b[91mError: {}\x1b[0m", result.error().message), true);
                return;
            }
            const auto& r = *result;
            if (!r.entries.empty()) {
                std::string out;
                for (std::size_t i = 0; i < r.entries.size(); ++i) {
                    if (i > 0) {
                        out.push_back('\n');
                    }
                    const auto& entry = r.entries[i];
                    switch (entry.level) {
                    case ::CloverNT::Command::CommandOutputLevel::Success:
                        out += "\x1b[92m" + entry.text + "\x1b[0m";
                        break;
                    case ::CloverNT::Command::CommandOutputLevel::Warn:
                        out += "\x1b[93m" + entry.text + "\x1b[0m";
                        break;
                    case ::CloverNT::Command::CommandOutputLevel::Error:
                        out += "\x1b[91m" + entry.text + "\x1b[0m";
                        break;
                    case ::CloverNT::Command::CommandOutputLevel::Info:
                    default:
                        out += entry.text;
                        break;
                    }
                }
                WriteConsoleLine(out, true);
                return;
            }
            if (!r.plainText.empty()) {
                if (r.ok()) {
                    WriteConsoleLine(r.plainText, true);
                } else {
                    WriteConsoleLine(std::format("\x1b[91m{}\x1b[0m", r.plainText), true);
                }
                return;
            }
            if (!r.ok() && r.error.has_value()) {
                WriteConsoleLine(std::format("\x1b[91m{}\x1b[0m", r.error->message), true);
            }
        } catch (...) {}
    }

    void RegisterBuiltinConsoleCommands(std::vector<::CloverNT::Command::CommandHandleId>& registeredIds) {
        using namespace ::CloverNT::Command;

        (void) CommandRegistry::registerSoftEnum(kPluginsSoftEnum, {}, kOwnerKey);
        (void) CommandRegistry::registerSoftEnum(kLoggersSoftEnum, {"*"}, kOwnerKey);
        RefreshDynamicSoftEnums();

        auto track = [&](const CommandHandle& h) {
            if (h.valid()) {
                registeredIds.push_back(h.id());
            }
        };

        // stop [exitCode]
        {
            auto cmd = CommandRegistry::command("stop", "Gracefully shut down headless CloverNT", kOwnerKey);
            cmd.aliases({"exit", "quit", "shutdown"})
                    .scopes(CommandScope::System)
                    .role(CommandRole::System)
                    .overload()
                    .optionalParam<std::int32_t>("exitCode", 0, "Process exit code (default 0)")
                    .execute([](CommandContext& ctx, const std::int32_t exitCode) {
                        ctx.output().info("Initiating graceful shutdown (exitCode={})...", exitCode);
                        if (const auto fn = ResolveSymbols().requestShutdown; fn != nullptr) {
                            fn(exitCode);
                        } else {
                            ctx.output().error("Host does not expose CloverHostRequestShutdown.");
                        }
                    });
            track(cmd);
        }

        // clear
        {
            auto cmd = CommandRegistry::command("clear", "Clear the console screen", kOwnerKey);
            cmd.aliases({"cls"}).scopes(CommandScope::System).role(CommandRole::System).execute([](CommandContext&) {
                if (const auto fn = ResolveSymbols().consoleClear; fn != nullptr) {
                    fn();
                }
            });
            track(cmd);
        }

        // status
        {
            auto cmd =
                    CommandRegistry::command("status", "Show headless runtime, account, and plugin status", kOwnerKey);
            cmd.aliases({"info"})
                    .scopes(CommandScope::System)
                    .role(CommandRole::System)
                    .execute([](CommandContext& ctx) {
                        const auto  env     = ::CloverNT::Host::GetEnvironment();
                        const auto  phase   = ::CloverNT::Host::GetPhase();
                        const auto& store   = ::CloverNT::Core::Nt::NtStore::instance();
                        const auto  account = store.getSelfAccount();
                        const auto  online  = store.isOnline();

                        std::size_t totalPlugins    = 0;
                        std::size_t loadedPlugins   = 0;
                        std::size_t disabledPlugins = 0;
                        if (const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                                    .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>()) {
                            const auto listings = pr->scan();
                            totalPlugins        = listings.size();
                            for (const auto& item: listings) {
                                if (item.loaded) {
                                    ++loadedPlugins;
                                }
                                if (item.disabled) {
                                    ++disabledPlugins;
                                }
                            }
                        }

                        const auto cfg      = CommandRegistry::config();
                        const auto effMode  = CommandRegistry::effectiveChatMode();
                        const auto cmdCount = CommandRegistry::list().size();

                        std::string accountDesc = "not logged in";
                        if (account.uin > 0) {
                            accountDesc = std::format("{} ({}) [{}]",
                                                      account.nickname.empty() ? "QQ" : account.nickname,
                                                      account.uin,
                                                      online ? "online" : "offline");
                        }

                        const std::string text = std::format("Runtime:  {} ({}/{}) | phase: {}\n"
                                                             "QQNT:     {} (build {})\n"
                                                             "Account:  {}\n"
                                                             "Uptime:   {} | messages: {} recv / {} sent\n"
                                                             "Plugins:  {} loaded / {} total ({} disabled)\n"
                                                             "Commands: {} registered | chatMode: {} (effective: {})",
                                                             env.mode,
                                                             env.platform,
                                                             env.arch,
                                                             phase.empty() ? "unknown" : phase,
                                                             env.qqVersion.empty() ? "-" : env.qqVersion,
                                                             env.buildId.empty() ? "-" : env.buildId,
                                                             accountDesc,
                                                             FormatUptime(store.uptimeMs()),
                                                             store.messagesReceived(),
                                                             store.messagesSent(),
                                                             loadedPlugins,
                                                             totalPlugins,
                                                             disabledPlugins,
                                                             cmdCount,
                                                             CommandChatModeName(cfg.chatMode),
                                                             CommandChatModeName(effMode));

                        ctx.output().info(text);

                        ::CloverNT::Reflect::BridgeValue::Object data;
                        data.emplace_back("mode", ::CloverNT::Reflect::BridgeValue{env.mode});
                        data.emplace_back("phase", ::CloverNT::Reflect::BridgeValue{phase});
                        data.emplace_back("uin", ::CloverNT::Reflect::BridgeValue{account.uin});
                        data.emplace_back("nickname", ::CloverNT::Reflect::BridgeValue{account.nickname});
                        data.emplace_back("online", ::CloverNT::Reflect::BridgeValue{online});
                        data.emplace_back("uptimeMs", ::CloverNT::Reflect::BridgeValue{store.uptimeMs()});
                        data.emplace_back("loadedPlugins",
                                          ::CloverNT::Reflect::BridgeValue{static_cast<std::int64_t>(loadedPlugins)});
                        data.emplace_back("totalPlugins",
                                          ::CloverNT::Reflect::BridgeValue{static_cast<std::int64_t>(totalPlugins)});
                        data.emplace_back("disabledPlugins",
                                          ::CloverNT::Reflect::BridgeValue{static_cast<std::int64_t>(disabledPlugins)});
                        data.emplace_back("commandCount",
                                          ::CloverNT::Reflect::BridgeValue{static_cast<std::int64_t>(cmdCount)});
                        data.emplace_back(
                                "chatMode",
                                ::CloverNT::Reflect::BridgeValue{std::string(CommandChatModeName(cfg.chatMode))});
                        data.emplace_back("effectiveChatMode",
                                          ::CloverNT::Reflect::BridgeValue{std::string(CommandChatModeName(effMode))});
                        ctx.output().setData(::CloverNT::Reflect::BridgeValue{std::move(data)});
                    });
            track(cmd);
        }

        // plugins (list / load / unload / reload / enable / disable / rescan)
        {
            auto listPluginsFn = [](CommandContext& ctx) {
                const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                        .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>();
                if (!pr) {
                    ctx.output().error("PluginRuntime is not available.");
                    return;
                }
                const auto listings = pr->scan();
                if (listings.empty()) {
                    ctx.output().info("No plugins found.");
                    return;
                }
                std::string out = std::format("Plugins ({}):", listings.size());
                for (const auto& item: listings) {
                    const std::string_view status = item.loaded ? "loaded" : (item.disabled ? "disabled" : "unloaded");
                    const std::string      ver    = item.version.has_value() ? item.version->toString() : "-";
                    out += std::format("\n  [{}] {} ({}, v{})", status, item.name, item.type, ver);
                    if (!item.description.empty()) {
                        out += " - " + item.description;
                    }
                }
                ctx.output().info(out);
            };

            auto cmd = CommandRegistry::command("plugins", "Manage CloverNT plugins", kOwnerKey);
            cmd.aliases({"pl"}).scopes(CommandScope::System).role(CommandRole::System).execute(listPluginsFn);

            cmd.subcommand("list", "List discovered plugins").execute(listPluginsFn);

            cmd.subcommand("load", "Load a plugin by name")
                    .overload()
                    .param<SoftEnum<"clover:plugins">>("name", "Plugin name")
                    .execute([](CommandContext& ctx, const SoftEnum<"clover:plugins">& name) {
                        const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                                .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>();
                        if (!pr) {
                            ctx.output().error("PluginRuntime is not available.");
                            return;
                        }
                        if (auto res = pr->loadPlugin(name.value); !res) {
                            ctx.output().error("Failed to load '{}': {}", name.value, res.error().message);
                            return;
                        }
                        RefreshDynamicSoftEnums();
                        ctx.output().success("Loaded plugin '{}'.", name.value);
                    });

            cmd.subcommand("unload", "Unload a loaded plugin")
                    .overload()
                    .param<SoftEnum<"clover:plugins">>("name", "Plugin name")
                    .execute([](CommandContext& ctx, const SoftEnum<"clover:plugins">& name) {
                        const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                                .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>();
                        if (!pr) {
                            ctx.output().error("PluginRuntime is not available.");
                            return;
                        }
                        if (auto res = pr->unloadPlugin(name.value); !res) {
                            ctx.output().error("Failed to unload '{}': {}", name.value, res.error().message);
                            return;
                        }
                        RefreshDynamicSoftEnums();
                        ctx.output().success("Unloaded plugin '{}'.", name.value);
                    });

            cmd.subcommand("reload", "Reload a plugin")
                    .overload()
                    .param<SoftEnum<"clover:plugins">>("name", "Plugin name")
                    .execute([](CommandContext& ctx, const SoftEnum<"clover:plugins">& name) {
                        const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                                .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>();
                        if (!pr) {
                            ctx.output().error("PluginRuntime is not available.");
                            return;
                        }
                        if (auto res = pr->reloadPlugin(name.value); !res) {
                            ctx.output().error("Failed to reload '{}': {}", name.value, res.error().message);
                            return;
                        }
                        RefreshDynamicSoftEnums();
                        ctx.output().success("Reloaded plugin '{}'.", name.value);
                    });

            cmd.subcommand("enable", "Enable a disabled plugin")
                    .overload()
                    .param<SoftEnum<"clover:plugins">>("name", "Plugin name")
                    .execute([](CommandContext& ctx, const SoftEnum<"clover:plugins">& name) {
                        const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                                .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>();
                        if (!pr) {
                            ctx.output().error("PluginRuntime is not available.");
                            return;
                        }
                        if (auto res = pr->enablePlugin(name.value); !res) {
                            ctx.output().error("Failed to enable '{}': {}", name.value, res.error().message);
                            return;
                        }
                        RefreshDynamicSoftEnums();
                        ctx.output().success("Enabled plugin '{}'.", name.value);
                    });

            cmd.subcommand("disable", "Disable a plugin")
                    .overload()
                    .param<SoftEnum<"clover:plugins">>("name", "Plugin name")
                    .execute([](CommandContext& ctx, const SoftEnum<"clover:plugins">& name) {
                        const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                                .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>();
                        if (!pr) {
                            ctx.output().error("PluginRuntime is not available.");
                            return;
                        }
                        if (auto res = pr->disablePlugin(name.value); !res) {
                            ctx.output().error("Failed to disable '{}': {}", name.value, res.error().message);
                            return;
                        }
                        RefreshDynamicSoftEnums();
                        ctx.output().success("Disabled plugin '{}'.", name.value);
                    });

            cmd.subcommand("rescan", "Rescan plugins directory for newly added plugins")
                    .execute([](CommandContext& ctx) {
                        const auto pr = ::CloverNT::Core::Subsystems::SubsystemManager::getInstance()
                                                .getSubsystem<::CloverNT::Core::Plugin::PluginRuntime>();
                        if (!pr) {
                            ctx.output().error("PluginRuntime is not available.");
                            return;
                        }
                        const auto res = pr->rescan();
                        if (!res) {
                            ctx.output().error("Rescan failed: {}", res.error().message);
                            return;
                        }
                        RefreshDynamicSoftEnums();
                        ctx.output().success("Rescan finished ({} new plugins loaded).", *res);
                    });

            track(cmd);
        }

        // log (list / level <logger> <level>)
        {
            auto cmd = CommandRegistry::command("log", "Inspect and adjust logger verbosity", kOwnerKey);
            cmd.scopes(CommandScope::System).role(CommandRole::System);

            cmd.subcommand("list", "List active logger categories").execute([](CommandContext& ctx) {
                const auto  names = CollectLoggerNames();
                std::string out   = std::format("Loggers ({}):", names.size());
                for (const auto& name: names) {
                    out += "\n  " + name;
                }
                ctx.output().info(out);
            });

            Command::Detail::DynamicOverloadSpec lvlSpec;
            lvlSpec.description = "Set minimum log level for a logger category (or '*' for all)";
            lvlSpec.params.push_back(CommandParamSchema{
                    .name         = "logger",
                    .description  = "Logger name or '*'",
                    .kind         = CommandParamKind::SoftEnum,
                    .typeName     = std::string(kLoggersSoftEnum),
                    .softEnumName = std::string(kLoggersSoftEnum),
            });
            lvlSpec.params.push_back(CommandParamSchema{
                    .name        = "level",
                    .description = "Log level",
                    .kind        = CommandParamKind::Enum,
                    .typeName    = "debug|info|warn|error|fatal",
                    .enumValues  = {"debug", "info", "warn", "error", "fatal"},
            });
            lvlSpec.execute = [](CommandContext&                                 ctx,
                                 std::vector<::CloverNT::Reflect::BridgeValue>&& args,
                                 ::CloverNT::Utils::StringMap<::CloverNT::Reflect::BridgeValue>&&)
                    -> ::CloverNT::Async::Future<> {
                const auto loggerName = ::CloverNT::Reflect::FromBridge<std::string>(args[0]).value_or("*");
                const auto levelStr   = ::CloverNT::Reflect::FromBridge<std::string>(args[1]).value_or("info");

                CloverLogLevel       hostLevel = CLOVER_LOG_INFO;
                ::CloverNT::LogLevel coreLevel = ::CloverNT::LogLevel::Info;
                if (::CloverNT::Utils::IequalsAscii(levelStr, "debug")) {
                    hostLevel = CLOVER_LOG_DEBUG;
                    coreLevel = ::CloverNT::LogLevel::Debug;
                } else if (::CloverNT::Utils::IequalsAscii(levelStr, "warn")) {
                    hostLevel = CLOVER_LOG_WARN;
                    coreLevel = ::CloverNT::LogLevel::Warning;
                } else if (::CloverNT::Utils::IequalsAscii(levelStr, "error")) {
                    hostLevel = CLOVER_LOG_ERROR;
                    coreLevel = ::CloverNT::LogLevel::Error;
                } else if (::CloverNT::Utils::IequalsAscii(levelStr, "fatal")) {
                    hostLevel = CLOVER_LOG_FATAL;
                    coreLevel = ::CloverNT::LogLevel::Fatal;
                }

                bool updated = false;
                if (const auto fn = ResolveSymbols().setLoggerLevel; fn != nullptr) {
                    updated = fn(loggerName.c_str(), hostLevel) != 0;
                }
                if (loggerName == "*" || ::CloverNT::Utils::IequalsAscii(loggerName, "all")) {
                    for (const auto& logger: ::CloverNT::LoggerRegistry::getInstance().loggers()) {
                        if (logger) {
                            logger->setMinLevel(coreLevel);
                            updated = true;
                        }
                    }
                } else if (const auto logger = ::CloverNT::LoggerRegistry::getInstance().tryGet(loggerName)) {
                    logger->setMinLevel(coreLevel);
                    updated = true;
                }

                if (!updated) {
                    ctx.output().warn("Logger '{}' not found.", loggerName);
                } else {
                    ctx.output().success("Set log level for '{}' to {}.", loggerName, levelStr);
                }
                co_return {};
            };
            const auto lvlSub = cmd.subcommand("level", "Set minimum log level");
            (void) Command::Detail::AddDynamicOverloadToNode(lvlSub.id(), std::move(lvlSpec));
            track(cmd);
        }

        // chatmode [auto|off|selfOnly|all]
        {
            auto cmd = CommandRegistry::command("chatmode", "View or hot-switch chat command response mode", kOwnerKey);
            cmd.scopes(CommandScope::System).role(CommandRole::System).execute([](CommandContext& ctx) {
                const auto cfg = CommandRegistry::config();
                const auto eff = CommandRegistry::effectiveChatMode();
                ctx.output().info("chatMode: {} (effective: {}, chatEnabled: {})",
                                  CommandChatModeName(cfg.chatMode),
                                  CommandChatModeName(eff),
                                  CommandRegistry::isChatEnabled() ? "true" : "false");
            });

            Command::Detail::DynamicOverloadSpec setSpec;
            setSpec.description = "Set chat command mode and persist to commands.json";
            setSpec.params.push_back(CommandParamSchema{
                    .name        = "mode",
                    .description = "Chat trigger mode",
                    .kind        = CommandParamKind::Enum,
                    .typeName    = "auto|off|selfOnly|all",
                    .enumValues  = {"auto", "off", "selfOnly", "all"},
            });
            setSpec.execute = [](CommandContext&                                 ctx,
                                 std::vector<::CloverNT::Reflect::BridgeValue>&& args,
                                 ::CloverNT::Utils::StringMap<::CloverNT::Reflect::BridgeValue>&&)
                    -> ::CloverNT::Async::Future<> {
                const auto modeStr = ::CloverNT::Reflect::FromBridge<std::string>(args[0]).value_or("");
                const auto parsed  = ParseCommandChatMode(modeStr);
                if (!parsed.has_value()) {
                    ctx.output().error("Invalid chatMode '{}'. Expected auto, off, selfOnly, or all.", modeStr);
                    co_return {};
                }
                auto cfg     = CommandRegistry::config();
                cfg.chatMode = *parsed;
                if (auto res = CommandRegistry::setConfig(std::move(cfg), true); !res) {
                    ctx.output().error("Failed to update chatMode: {}", res.error().message);
                    co_return {};
                }
                const auto eff = CommandRegistry::effectiveChatMode();
                ctx.output().success(
                        "chatMode set to {} (effective: {}).", CommandChatModeName(*parsed), CommandChatModeName(eff));
                co_return {};
            };
            (void) Command::Detail::AddDynamicOverloadToNode(cmd.id(), std::move(setSpec));
            track(cmd);
        }
    }

    void CloverNT_KERNEL_CALL OnHostExecute(const char* const lineUtf8, void*) {
        if (lineUtf8 == nullptr || lineUtf8[0] == '\0') {
            return;
        }
        RefreshDynamicSoftEnums();

        auto fut =
                ::CloverNT::Command::CommandRegistry::execute(lineUtf8, ::CloverNT::Command::CommandOrigin::Console());
        if (fut.ready()) {
            PrintExecutionResult(fut.get());
            return;
        }

        struct WaitLatch {
            std::mutex              mutex;
            std::condition_variable cv;
            bool                    done{false};
        };
        auto latch = std::make_shared<WaitLatch>();
        std::move(fut).then([latch](::CloverNT::Expected<::CloverNT::Command::CommandExecutionResult> res) {
            PrintExecutionResult(res);
            {
                std::lock_guard lock(latch->mutex);
                latch->done = true;
            }
            latch->cv.notify_all();
        });

        std::unique_lock lock(latch->mutex);
        (void) latch->cv.wait_for(lock, std::chrono::milliseconds(250), [&] { return latch->done; });
    }

    void CloverNT_KERNEL_CALL OnHostComplete(const char* const          lineUtf8,
                                             const std::size_t          cursorBytes,
                                             HostCompletionEmitFn const emit,
                                             void* const                emitCtx,
                                             void*) {
        if (lineUtf8 == nullptr || emit == nullptr) {
            return;
        }
        RefreshDynamicSoftEnums();

        const auto completions = ::CloverNT::Command::CommandRegistry::complete(
                lineUtf8, cursorBytes, ::CloverNT::Command::CommandOrigin::Console());
        constexpr std::size_t kNpos = (std::numeric_limits<std::size_t>::max)();
        for (const auto& item: completions) {
            emit(item.value.c_str(),
                 item.display.empty() ? item.value.c_str() : item.display.c_str(),
                 item.description.c_str(),
                 item.kind.c_str(),
                 kNpos,
                 kNpos,
                 1,
                 emitCtx);
        }
    }

    void CloverNT_KERNEL_CALL OnHostAnalyze(const char* const         lineUtf8,
                                            const std::size_t         cursorBytes,
                                            HostHighlightEmitFn const emitSpan,
                                            HostHintEmitFn const      emitHint,
                                            void* const               emitCtx,
                                            void*) {
        if (lineUtf8 == nullptr) {
            return;
        }
        const auto analysis = ::CloverNT::Command::CommandRegistry::analyzeLine(
                lineUtf8, cursorBytes, ::CloverNT::Command::CommandOrigin::Console());
        if (emitSpan != nullptr) {
            for (const auto& span: analysis.spans) {
                emitSpan(span.startByte, span.lengthBytes, MapHighlightKind(span.kind), emitCtx);
            }
        }
        if (emitHint != nullptr && !analysis.ghostHint.empty()) {
            emitHint(analysis.ghostHint.c_str(), analysis.ghostAcceptsOnRight ? 1 : 0, emitCtx);
        }
    }

} // namespace

void Attach() {
    if (!::CloverNT::Host::IsHeadless()) {
        return;
    }

    std::vector<::CloverNT::Command::CommandHandleId> registered;
    {
        auto&           st = State();
        std::lock_guard lock(st.mutex);
        if (st.attached) {
            return;
        }
        st.attached = true;
    }

    RegisterBuiltinConsoleCommands(registered);
    {
        auto&           st = State();
        std::lock_guard lock(st.mutex);
        st.commandIds = std::move(registered);
    }

    if (const auto regFn = ResolveSymbols().registerProvider; regFn != nullptr) {
        const HostConsoleProvider provider{
                .onExecute  = &OnHostExecute,
                .onComplete = &OnHostComplete,
                .onAnalyze  = &OnHostAnalyze,
                .user       = nullptr,
        };
        (void) regFn(&provider);
    }
}

void Detach() noexcept {
    std::vector<::CloverNT::Command::CommandHandleId> doomed;
    {
        auto&           st = State();
        std::lock_guard lock(st.mutex);
        if (!st.attached) {
            return;
        }
        st.attached = false;
        doomed.swap(st.commandIds);
    }

    if (const auto unregFn = ResolveSymbols().unregisterProvider; unregFn != nullptr) {
        unregFn();
    }

    for (const auto id: doomed) {
        try {
            (void) ::CloverNT::Command::CommandRegistry::unregisterCommandById(id);
        } catch (...) {}
    }
}

} // namespace CloverNT::Core::HeadlessConsoleBridge
