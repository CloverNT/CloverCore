#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

namespace {

    [[nodiscard]] auto SerializeConfig(const Command::CommandConfig& cfg) -> nlohmann::json {
        return nlohmann::json{
                {"chatMode", std::string(Command::CommandChatModeName(cfg.chatMode))},
                {"prefixes", cfg.prefixes},
                {"triggerOnMention", cfg.triggerOnMention},
                {"allowSelfMessages", cfg.allowSelfMessages},
                {"botAdmins", cfg.botAdmins},
                {"enableBuiltinHelp", cfg.enableBuiltinHelp},
                {"quoteReplyInGroup", cfg.quoteReplyInGroup},
                {"quoteReplyInPrivate", cfg.quoteReplyInPrivate},
                {"replyOnError",
                 {
                         {"parseError", cfg.replyOnError.parseError},
                         {"permissionDenied", cfg.replyOnError.permissionDenied},
                         {"unknownCommand", cfg.replyOnError.unknownCommand},
                         {"conflict", cfg.replyOnError.conflict},
                 }},
                {"caseSensitive", cfg.caseSensitive},
        };
    }

    [[nodiscard]] auto ParseConfigJson(const nlohmann::json& j) -> Command::CommandConfig {
        Command::CommandConfig cfg{};
        if (!j.is_object()) {
            return cfg;
        }
        if (const auto it = j.find("chatMode"); it != j.end() && it->is_string()) {
            const auto raw = it->get<std::string>();
            if (const auto parsed = Command::ParseCommandChatMode(raw); parsed.has_value()) {
                cfg.chatMode = *parsed;
            } else {
                CoreLogger().warn("CommandRuntime: unrecognized chatMode '{}', falling back to 'auto'", raw);
            }
        }
        if (const auto it = j.find("prefixes"); it != j.end() && it->is_array()) {
            std::vector<std::string> parsed;
            for (const auto& item: *it) {
                if (item.is_string()) {
                    if (const auto s = item.get<std::string>(); !s.empty()) {
                        parsed.push_back(s);
                    }
                }
            }
            if (!parsed.empty()) {
                cfg.prefixes = std::move(parsed);
            }
        }
        if (const auto it = j.find("triggerOnMention"); it != j.end() && it->is_boolean()) {
            cfg.triggerOnMention = it->get<bool>();
        }
        if (const auto it = j.find("allowSelfMessages"); it != j.end() && it->is_boolean()) {
            cfg.allowSelfMessages = it->get<bool>();
        }
        if (const auto it = j.find("botAdmins"); it != j.end() && it->is_array()) {
            cfg.botAdmins.clear();
            for (const auto& item: *it) {
                if (item.is_number_integer()) {
                    cfg.botAdmins.push_back(item.get<std::int64_t>());
                } else if (item.is_string()) {
                    try {
                        if (const auto val = std::stoll(item.get<std::string>()); val > 0) {
                            cfg.botAdmins.push_back(val);
                        }
                    } catch (...) {}
                }
            }
        }
        if (const auto it = j.find("enableBuiltinHelp"); it != j.end() && it->is_boolean()) {
            cfg.enableBuiltinHelp = it->get<bool>();
        }
        if (const auto it = j.find("quoteReplyInGroup"); it != j.end() && it->is_boolean()) {
            cfg.quoteReplyInGroup = it->get<bool>();
        }
        if (const auto it = j.find("quoteReplyInPrivate"); it != j.end() && it->is_boolean()) {
            cfg.quoteReplyInPrivate = it->get<bool>();
        }
        if (const auto it = j.find("replyOnError"); it != j.end() && it->is_object()) {
            const auto& errObj = *it;
            if (const auto sub = errObj.find("parseError"); sub != errObj.end() && sub->is_boolean()) {
                cfg.replyOnError.parseError = sub->get<bool>();
            }
            if (const auto sub = errObj.find("permissionDenied"); sub != errObj.end() && sub->is_boolean()) {
                cfg.replyOnError.permissionDenied = sub->get<bool>();
            }
            if (const auto sub = errObj.find("unknownCommand"); sub != errObj.end() && sub->is_boolean()) {
                cfg.replyOnError.unknownCommand = sub->get<bool>();
            }
            if (const auto sub = errObj.find("conflict"); sub != errObj.end() && sub->is_boolean()) {
                cfg.replyOnError.conflict = sub->get<bool>();
            }
        }
        if (const auto it = j.find("caseSensitive"); it != j.end() && it->is_boolean()) {
            cfg.caseSensitive = it->get<bool>();
        }
        return cfg;
    }

} // namespace

void CommandRuntime::setConfigPathOverride(std::filesystem::path path) {
    std::unique_lock lock(mMutex);
    mConfigPathOverride = std::move(path);
}

auto CommandRuntime::configFilePath() const -> std::filesystem::path {
    if (mConfigPathOverride.has_value()) {
        return *mConfigPathOverride;
    }
    return Host::GetPluginConfigDirectory("CloverCore") / "commands.json";
}

auto CommandRuntime::loadConfigFromDisk() const -> Expected<Command::CommandConfig> {
    std::filesystem::path path;
    {
        std::shared_lock lock(mMutex);
        path = configFilePath();
    }
    if (std::error_code ec; !std::filesystem::exists(path, ec)) {
        return Command::CommandConfig{};
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return Unexpected(ErrorCategory::Filesystem,
                          CommonErrorCode::OperationFailed,
                          "failed to open command config: " + Utils::PathToUtf8(path));
    }
    try {
        nlohmann::json j;
        in >> j;
        return ParseConfigJson(j);
    } catch (const std::exception& e) {
        return Unexpected(ErrorCategory::Json,
                          CommonErrorCode::ParseFailed,
                          "failed to parse command config '" + Utils::PathToUtf8(path) + "': " + e.what());
    }
}

auto CommandRuntime::saveConfigToDisk(const Command::CommandConfig& cfg) const -> Expected<void> {
    std::filesystem::path path;
    {
        std::shared_lock lock(mMutex);
        path = configFilePath();
    }
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return Unexpected(FromStdErrorCode(ec, ErrorCategory::Filesystem, "create command config directory"));
        }
    }
    auto tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return Unexpected(ErrorCategory::Filesystem,
                              CommonErrorCode::OperationFailed,
                              "failed to write command config temp file: " + Utils::PathToUtf8(tmpPath));
        }
        out << SerializeConfig(cfg).dump(4) << '\n';
        if (!out) {
            return Unexpected(ErrorCategory::Filesystem,
                              CommonErrorCode::OperationFailed,
                              "failed to flush command config temp file: " + Utils::PathToUtf8(tmpPath));
        }
    }
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(path, rmEc);
        ec.clear();
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            std::filesystem::remove(tmpPath, rmEc);
            return Unexpected(FromStdErrorCode(ec, ErrorCategory::Filesystem, "replace command config"));
        }
    }
    return {};
}

auto CommandRuntime::config() const -> Command::CommandConfig {
    std::shared_lock lock(mMutex);
    return mConfig;
}

auto CommandRuntime::setConfig(Command::CommandConfig cfg, const bool persist) -> Expected<void> {
    if (cfg.prefixes.empty()) {
        cfg.prefixes.emplace_back("/");
    }
    if (persist) {
        if (auto saved = saveConfigToDisk(cfg); !saved) {
            return saved;
        }
    }
    const bool wantHelp = cfg.enableBuiltinHelp;
    {
        std::unique_lock lock(mMutex);
        mConfig = std::move(cfg);
    }
    if (isEnabled()) {
        if (wantHelp) {
            registerBuiltinHelpCommand();
        } else {
            unregisterBuiltinHelpCommand();
        }
        syncChatSubscriptions(true);
    }
    return {};
}

auto CommandRuntime::reloadConfig() -> Expected<Command::CommandConfig> {
    auto loaded = loadConfigFromDisk();
    if (!loaded) {
        CoreLogger().warn("CommandRuntime: {}", loaded.error().message);
        return loaded;
    }
    if (auto applied = setConfig(*loaded, false); !applied) {
        return Unexpected(std::move(applied).error());
    }
    return *loaded;
}

} // namespace CloverNT::Core::Subsystems
