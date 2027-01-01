#include <CloverNT/API/Command/CommandHandle.hpp>
#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/Core/Command/Internal.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::CommandInternal {

namespace {

    constexpr std::size_t kHelpPageSize = 8u;

    [[nodiscard]] auto EffectivePrefix(const Command::CommandOrigin& origin, const Command::CommandConfig& cfg)
            -> std::string {
        if (!origin.prefix.empty()) {
            return origin.prefix;
        }
        if (origin.kind == Command::CommandOriginKind::Console) {
            return {};
        }
        return cfg.prefixes.empty() ? "/" : cfg.prefixes.front();
    }

    [[nodiscard]] auto FormatCommandDetail(const Command::CommandMeta& meta,
                                           const std::string&          prefix,
                                           const std::string&          fullPath,
                                           const bool                  isRoot) -> std::string {
        std::string out = std::format("{} ({})", fullPath, meta.qualifiedName);
        if (!meta.description.empty()) {
            out += "\n" + meta.description;
        }
        if (!meta.aliases.empty()) {
            out += "\nAliases: ";
            for (std::size_t i = 0; i < meta.aliases.size(); ++i) {
                if (i > 0) {
                    out += ", ";
                }
                out += (isRoot ? prefix : "") + meta.aliases[i];
            }
        }
        if (!meta.overloads.empty()) {
            out += "\nUsage:";
            for (const auto& ov: meta.overloads) {
                out += "\n  " + fullPath;
                if (!ov.usage.empty()) {
                    out += " " + ov.usage;
                }
                if (!ov.description.empty()) {
                    out += " - " + ov.description;
                }
            }
            // Show parameter details if any param has description or enum candidates.
            bool printedHeader = false;
            for (const auto& ov: meta.overloads) {
                for (const auto& p: ov.params) {
                    if (p.description.empty() && p.enumValues.empty()) {
                        continue;
                    }
                    if (!printedHeader) {
                        out += "\nParameters:";
                        printedHeader = true;
                    }
                    out += "\n  " + p.name;
                    if (!p.description.empty()) {
                        out += ": " + p.description;
                    }
                    if (!p.enumValues.empty()) {
                        out += " [";
                        for (std::size_t i = 0; i < p.enumValues.size(); ++i) {
                            if (i > 0) {
                                out += '|';
                            }
                            out += p.enumValues[i];
                        }
                        out += ']';
                    }
                }
            }
        }
        if (!meta.subcommands.empty()) {
            out += "\nSubcommands:";
            for (const auto& sub: meta.subcommands) {
                if (sub.hidden) {
                    continue;
                }
                out += "\n  " + sub.name;
                if (!sub.description.empty()) {
                    out += " - " + sub.description;
                }
            }
        }
        return out;
    }

} // namespace

void RegisterBuiltinHelp(Subsystems::CommandRuntime& runtime, Command::CommandHandleId& outHandleId) {
    if (outHandleId != Command::kInvalidCommandHandleId) {
        return;
    }
    const auto registered = runtime.registerCommand("help", "Show available commands and usage", "CloverCore");
    if (!registered) {
        return;
    }
    outHandleId = *registered;
    (void) runtime.addAlias(outHandleId, "h");
    (void) runtime.setScopes(outHandleId, Command::CommandScope::All);
    (void) runtime.setRole(outHandleId, Command::CommandRole::Any);

    // Overload 1: /help [page: int]
    {
        Command::Detail::CompiledOverload ov;
        ov.description = "List available commands (paginated)";
        ov.params.push_back(Command::Detail::MakeCompiledParamBinding<std::optional<std::int32_t>>(
                "page", "Page number", Command::ParamOptions{.minValue = 1.0}, true));
        ov.execute = [&runtime](Command::CommandContext& ctx,
                                std::vector<std::any>&&  values,
                                Utils::StringMap<Reflect::BridgeValue>&&) -> Async::Future<> {
            std::int32_t page = 1;
            if (!values.empty()) {
                if (const auto* opt = std::any_cast<std::optional<std::int32_t>>(values.data());
                    opt != nullptr && opt->has_value()) {
                    page = **opt;
                }
            }

            const auto cfg    = runtime.config();
            const auto prefix = EffectivePrefix(ctx.origin(), cfg);
            auto       all    = runtime.list(ctx.origin());
            std::erase_if(all, [](const Command::CommandMeta& m) { return m.hidden; });

            if (all.empty()) {
                ctx.output().info("No commands available.");
                co_return {};
            }

            const std::size_t totalPages = (all.size() + kHelpPageSize - 1u) / kHelpPageSize;
            const std::size_t clampedPage =
                    (std::min<std::size_t>) (static_cast<std::size_t>((std::max) (page, 1)), totalPages);
            const std::size_t startIdx = (clampedPage - 1u) * kHelpPageSize;
            const std::size_t endIdx   = (std::min) (startIdx + kHelpPageSize, all.size());

            std::string                 text = std::format("Commands (page {}/{}):", clampedPage, totalPages);
            Reflect::BridgeValue::Array items;
            for (std::size_t i = startIdx; i < endIdx; ++i) {
                const auto& cmd = all[i];
                text += "\n  " + prefix + cmd.name;
                if (!cmd.description.empty()) {
                    text += " - " + cmd.description;
                }
                Reflect::BridgeValue::Object row;
                row.emplace_back("name", Reflect::BridgeValue{cmd.name});
                row.emplace_back("qualifiedName", Reflect::BridgeValue{cmd.qualifiedName});
                row.emplace_back("description", Reflect::BridgeValue{cmd.description});
                items.emplace_back(std::move(row));
            }
            if (totalPages > 1u) {
                text += std::format("\nUse {}help <page> or {}help <command> for details.", prefix, prefix);
            } else {
                text += std::format("\nUse {}help <command> for details.", prefix);
            }

            Reflect::BridgeValue::Object data;
            data.emplace_back("page", Reflect::BridgeValue{static_cast<std::int64_t>(clampedPage)});
            data.emplace_back("totalPages", Reflect::BridgeValue{static_cast<std::int64_t>(totalPages)});
            data.emplace_back("totalCommands", Reflect::BridgeValue{static_cast<std::int64_t>(all.size())});
            data.emplace_back("commands", Reflect::BridgeValue{std::move(items)});
            ctx.output().info(text);
            ctx.output().setData(Reflect::BridgeValue{std::move(data)});
            co_return {};
        };
        (void) runtime.addCompiledOverload(outHandleId, std::move(ov));
    }

    // Overload 2: /help <command: string> [subcommand: rest]
    {
        Command::Detail::CompiledOverload ov;
        ov.description = "Show detailed usage for a command or subcommand";
        ov.params.push_back(Command::Detail::MakeCompiledParamBinding<std::string>(
                "command", "Command name or plugin:command", Command::ParamOptions{}, false));
        ov.params.push_back(Command::Detail::MakeCompiledParamBinding<std::optional<Command::GreedyText>>(
                "subcommand", "Optional subcommand path", Command::ParamOptions{}, true));
        ov.execute = [&runtime](Command::CommandContext& ctx,
                                std::vector<std::any>&&  values,
                                Utils::StringMap<Reflect::BridgeValue>&&) -> Async::Future<> {
            const auto& cmdName = std::any_cast<const std::string&>(values[0]);
            std::string subQuery;
            if (values.size() > 1u) {
                if (const auto* opt = std::any_cast<std::optional<Command::GreedyText>>(&values[1]);
                    opt != nullptr && opt->has_value()) {
                    subQuery = (*opt)->value;
                }
            }

            const auto cfg    = runtime.config();
            const auto prefix = EffectivePrefix(ctx.origin(), cfg);
            const auto found  = runtime.findCommandNodeForHelp(cmdName, ctx.origin());
            if (!found.has_value()) {
                ctx.output().error("Command '{}' not found or unavailable.", cmdName);
                co_return {};
            }

            const Command::CommandMeta* target   = &*found;
            std::string                 fullPath = prefix + found->name;
            bool                        isRoot   = true;
            if (!subQuery.empty()) {
                if (auto subTokens = Command::TokenizeText(subQuery); subTokens) {
                    for (const auto& tok: *subTokens) {
                        const Command::CommandMeta* next = nullptr;
                        for (const auto& sub: target->subcommands) {
                            bool match = NamesEqual(sub.name, tok.text, cfg.caseSensitive);
                            if (!match) {
                                for (const auto& al: sub.aliases) {
                                    if (NamesEqual(al, tok.text, cfg.caseSensitive)) {
                                        match = true;
                                        break;
                                    }
                                }
                            }
                            if (match) {
                                next = &sub;
                                break;
                            }
                        }
                        if (next == nullptr) {
                            ctx.output().error("Subcommand '{}' not found under '{}'.", tok.text, fullPath);
                            co_return {};
                        }
                        target = next;
                        fullPath += " " + target->name;
                        isRoot = false;
                    }
                }
            }

            ctx.output().info(FormatCommandDetail(*target, prefix, fullPath, isRoot));
            Reflect::BridgeValue::Object data;
            data.emplace_back("name", Reflect::BridgeValue{target->name});
            data.emplace_back("qualifiedName", Reflect::BridgeValue{target->qualifiedName});
            data.emplace_back("description", Reflect::BridgeValue{target->description});
            ctx.output().setData(Reflect::BridgeValue{std::move(data)});
            co_return {};
        };
        (void) runtime.addCompiledOverload(outHandleId, std::move(ov));
    }
}

} // namespace CloverNT::Core::CommandInternal
