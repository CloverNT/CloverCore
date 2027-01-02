#include <CloverNT/API/Command/Parser.hpp>
#include <CloverNT/API/Events/CommandEvents.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/Core/Command/Internal.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>
#include <CloverNT/Core/Subsystems/KernelPublishAccess.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>

#include <algorithm>
#include <any>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

namespace {

    [[nodiscard]] bool IsBlankTextSeg(const Nt::MessageSegment& seg) noexcept {
        const auto* ts = seg.asIf<Nt::TextSeg>();
        return ts != nullptr && CommandInternal::TrimLeadingWhitespace(ts->text).empty();
    }

    [[nodiscard]] bool
    MatchesAtIdentity(const Nt::AtSeg& at, const std::int64_t uin, const std::string_view uid) noexcept {
        if (uin > 0 && at.uin > 0 && at.uin == uin) {
            return true;
        }
        if (!uid.empty() && !at.uid.empty() && at.uid == uid) {
            return true;
        }
        return false;
    }

    [[nodiscard]] bool IsBotAdmin(const Command::CommandConfig& cfg, const std::int64_t uin) noexcept {
        return uin > 0 && std::ranges::find(cfg.botAdmins, uin) != cfg.botAdmins.end();
    }

    [[nodiscard]] bool CheckBuiltinRole(const Command::CommandRole    required,
                                        const Command::CommandOrigin& origin,
                                        const Command::CommandConfig& cfg) noexcept {
        switch (required) {
        case Command::CommandRole::Any:
            return true;
        case Command::CommandRole::GroupAdmin:
            return origin.isSystem() || origin.isSelf() || IsBotAdmin(cfg, origin.senderUin) ||
                   Utils::IequalsAscii(origin.senderRole, "owner") || Utils::IequalsAscii(origin.senderRole, "admin");
        case Command::CommandRole::GroupOwner:
            return origin.isSystem() || origin.isSelf() || IsBotAdmin(cfg, origin.senderUin) ||
                   Utils::IequalsAscii(origin.senderRole, "owner");
        case Command::CommandRole::BotAdmin:
            return origin.isSystem() || origin.isSelf() || IsBotAdmin(cfg, origin.senderUin);
        case Command::CommandRole::Self:
            return origin.isSystem() || origin.isSelf() || (origin.selfUin > 0 && origin.senderUin == origin.selfUin);
        case Command::CommandRole::System:
            return origin.isSystem();
        }
        return false;
    }

    [[nodiscard]] auto ParamSpecificity(const Command::CommandParamKind kind) noexcept -> int {
        switch (kind) {
        case Command::CommandParamKind::Enum:
        case Command::CommandParamKind::SoftEnum:
        case Command::CommandParamKind::UserTarget:
        case Command::CommandParamKind::ImageArg:
            return 5;
        case Command::CommandParamKind::Int32:
        case Command::CommandParamKind::Int64:
        case Command::CommandParamKind::Bool:
        case Command::CommandParamKind::Duration:
            return 4;
        case Command::CommandParamKind::Number:
            return 3;
        case Command::CommandParamKind::String:
        case Command::CommandParamKind::Custom:
            return 2;
        case Command::CommandParamKind::GreedyText:
        case Command::CommandParamKind::RawSegments:
            return 1;
        }
        return 1;
    }

    struct FlagExtractionResult {
        std::vector<Command::CommandToken>     positional;
        Utils::StringMap<Reflect::BridgeValue> flags;
    };

    [[nodiscard]] auto
    ExtractOverloadFlags(const std::span<const Command::CommandToken>                     tokens,
                         const std::vector<Command::CommandFlagSchema>&                   flagSchemas,
                         const Command::CommandOrigin&                                    origin,
                         const std::function<std::vector<std::string>(std::string_view)>& lookupSoftEnum)
            -> Expected<FlagExtractionResult> {
        FlagExtractionResult out;
        if (flagSchemas.empty()) {
            out.positional.assign(tokens.begin(), tokens.end());
            return out;
        }

        auto findLong = [&](const std::string_view name) -> const Command::CommandFlagSchema* {
            for (const auto& f: flagSchemas) {
                if (f.name == name) {
                    return &f;
                }
            }
            return nullptr;
        };
        auto findShort = [&](const char ch) -> const Command::CommandFlagSchema* {
            if (ch == '\0') {
                return nullptr;
            }
            for (const auto& f: flagSchemas) {
                if (f.shortName == ch) {
                    return &f;
                }
            }
            return nullptr;
        };

        auto parseFlagValue = [&](const Command::CommandFlagSchema& schema,
                                  const Command::CommandToken&      valTok) -> Expected<Reflect::BridgeValue> {
            Command::CommandParamSchema ps;
            ps.name         = "--" + schema.name;
            ps.kind         = schema.kind;
            ps.typeName     = schema.typeName;
            ps.enumValues   = schema.enumValues;
            ps.softEnumName = schema.softEnumName;
            const std::span       single(&valTok, 1u);
            Command::ParseContext pctx{
                    .origin         = origin,
                    .tokens         = single,
                    .index          = 0,
                    .schema         = ps,
                    .lookupSoftEnum = lookupSoftEnum,
            };
            return Command::ParseDynamicParam(pctx);
        };

        bool stopFlags = false;
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            const auto& tok = tokens[i];
            if (stopFlags || tok.kind != Command::CommandTokenKind::Text || tok.quoted) {
                out.positional.push_back(tok);
                continue;
            }
            if (tok.text == "--") {
                stopFlags = true;
                continue;
            }
            if (tok.text.starts_with("--") && tok.text.size() > 2u) {
                const std::string_view body = std::string_view{tok.text}.substr(2u);
                const auto             eq   = body.find('=');
                const std::string_view name = eq == std::string_view::npos ? body : body.substr(0, eq);
                const auto*            f    = findLong(name);
                if (f == nullptr) {
                    out.positional.push_back(tok);
                    continue;
                }
                if (f->kind == Command::CommandParamKind::Bool) {
                    if (eq == std::string_view::npos) {
                        out.flags.insert_or_assign(f->name, Reflect::BridgeValue{true});
                    } else {
                        auto parsed = Command::ParseBoolString(body.substr(eq + 1u));
                        if (!parsed) {
                            return Unexpected(std::move(parsed).error());
                        }
                        out.flags.insert_or_assign(f->name, Reflect::BridgeValue{*parsed});
                    }
                    continue;
                }
                if (eq != std::string_view::npos) {
                    Command::CommandToken valTok;
                    valTok.kind    = Command::CommandTokenKind::Text;
                    valTok.text    = std::string(body.substr(eq + 1u));
                    valTok.rawText = valTok.text;
                    auto parsed    = parseFlagValue(*f, valTok);
                    if (!parsed) {
                        return Unexpected(std::move(parsed).error());
                    }
                    out.flags.insert_or_assign(f->name, std::move(*parsed));
                } else {
                    if (i + 1u >= tokens.size()) {
                        return Unexpected(ErrorCategory::Command,
                                          CommonErrorCode::ParseFailed,
                                          "flag '--" + f->name + "' requires a value");
                    }
                    auto parsed = parseFlagValue(*f, tokens[++i]);
                    if (!parsed) {
                        return Unexpected(std::move(parsed).error());
                    }
                    out.flags.insert_or_assign(f->name, std::move(*parsed));
                }
                continue;
            }
            if (tok.text.size() == 2u && tok.text[0] == '-' && tok.text[1] != '-') {
                const auto* f = findShort(tok.text[1]);
                if (f == nullptr) {
                    out.positional.push_back(tok);
                    continue;
                }
                if (f->kind == Command::CommandParamKind::Bool) {
                    out.flags.insert_or_assign(f->name, Reflect::BridgeValue{true});
                } else {
                    if (i + 1u >= tokens.size()) {
                        return Unexpected(ErrorCategory::Command,
                                          CommonErrorCode::ParseFailed,
                                          "flag '-" + std::string(1u, f->shortName) + "' requires a value");
                    }
                    auto parsed = parseFlagValue(*f, tokens[++i]);
                    if (!parsed) {
                        return Unexpected(std::move(parsed).error());
                    }
                    out.flags.insert_or_assign(f->name, std::move(*parsed));
                }
                continue;
            }
            out.positional.push_back(tok);
        }
        return out;
    }

    [[nodiscard]] bool NodeMatchesCommandToken(const CommandRuntime::CommandNode& node,
                                               const std::string_view             token,
                                               const bool                         caseSensitive) noexcept {
        if (const auto colon = token.find(':'); colon != std::string_view::npos) {
            const std::string_view ns      = token.substr(0, colon);
            const std::string_view cmdPart = token.substr(colon + 1u);
            if (!CommandInternal::NamesEqual(node.pluginName, ns, caseSensitive)) {
                return false;
            }
            if (CommandInternal::NamesEqual(node.name, cmdPart, caseSensitive)) {
                return true;
            }
            for (const auto& al: node.aliases) {
                if (CommandInternal::NamesEqual(al, cmdPart, caseSensitive)) {
                    return true;
                }
            }
            return false;
        }
        if (CommandInternal::NamesEqual(node.name, token, caseSensitive)) {
            return true;
        }
        for (const auto& al: node.aliases) {
            if (CommandInternal::NamesEqual(al, token, caseSensitive)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool WantsQuotedImageFetch(const CommandRuntime::CommandNode& node) noexcept {
        for (const auto& ov: node.overloads) {
            for (const auto& p: ov.params) {
                if (p.schema.kind == Command::CommandParamKind::ImageArg && p.schema.fallbackQuote) {
                    return true;
                }
            }
        }
        return false;
    }

} // namespace

bool CommandRuntime::checkOriginAccess(const CommandNode&            node,
                                       const Command::CommandOrigin& origin,
                                       const Command::CommandConfig& cfg,
                                       const bool                    runPermissionResolvers,
                                       const bool                    runGuards,
                                       Command::CommandStatus* const outFailureStatus,
                                       std::string* const            outReason) const {
    if (!Command::HasScope(node.scopes, origin.scope())) {
        if (outFailureStatus != nullptr) {
            *outFailureStatus = Command::CommandStatus::ScopeMismatch;
        }
        if (outReason != nullptr) {
            *outReason = "command '" + node.name + "' cannot be used from " +
                         std::string(Command::CommandOriginKindName(origin.kind));
        }
        return false;
    }

    bool handledByExternalResolver = false;
    if (runPermissionResolvers && !node.permission.empty()) {
        std::vector<PermissionResolverEntry> resolvers;
        Command::CommandMeta                 meta;
        {
            std::shared_lock lock(mMutex);
            if (!mPermissionResolvers.empty()) {
                resolvers = mPermissionResolvers;
                meta      = buildNodeMetaLocked(node);
            }
        }
        for (const auto& entry: resolvers) {
            if (const auto guard = entry.activity ? entry.activity->tryEnter() : Plugin::PluginActivity::Guard{};
                entry.activity && !guard) {
                continue;
            }
            handledByExternalResolver = true;
            try {
                auto allowed = entry.fn(origin, meta, node.permission);
                if (!allowed) {
                    if (outFailureStatus != nullptr) {
                        *outFailureStatus = Command::CommandStatus::PermissionDenied;
                    }
                    if (outReason != nullptr) {
                        *outReason = allowed.error().message;
                    }
                    return false;
                }
                if (!*allowed) {
                    if (outFailureStatus != nullptr) {
                        *outFailureStatus = Command::CommandStatus::PermissionDenied;
                    }
                    if (outReason != nullptr) {
                        *outReason = "permission denied: requires '" + node.permission + "'";
                    }
                    return false;
                }
                break;
            } catch (const std::exception& e) {
                if (outFailureStatus != nullptr) {
                    *outFailureStatus = Command::CommandStatus::PermissionDenied;
                }
                if (outReason != nullptr) {
                    *outReason = std::string("permission check failed: ") + e.what();
                }
                return false;
            }
        }
    }

    if (!handledByExternalResolver && !CheckBuiltinRole(node.minRole, origin, cfg)) {
        if (outFailureStatus != nullptr) {
            *outFailureStatus = Command::CommandStatus::PermissionDenied;
        }
        if (outReason != nullptr) {
            *outReason =
                    "permission denied: requires role '" + std::string(Command::CommandRoleName(node.minRole)) + "'";
        }
        return false;
    }

    if (runGuards) {
        for (const auto& guardFn: node.guards) {
            if (!guardFn) {
                continue;
            }
            try {
                if (auto res = guardFn(origin); !res) {
                    if (outFailureStatus != nullptr) {
                        *outFailureStatus = Command::CommandStatus::GuardRejected;
                    }
                    if (outReason != nullptr) {
                        *outReason = res.error().message.empty() ? "command rejected by guard" : res.error().message;
                    }
                    return false;
                }
            } catch (const std::exception& e) {
                if (outFailureStatus != nullptr) {
                    *outFailureStatus = Command::CommandStatus::GuardRejected;
                }
                if (outReason != nullptr) {
                    *outReason = std::string("guard threw exception: ") + e.what();
                }
                return false;
            }
        }
    }

    return true;
}

auto CommandRuntime::resolveChatTrigger(const std::span<const Nt::MessageSegment> segments,
                                        const Command::CommandOrigin&             origin,
                                        const Command::CommandConfig&             cfg,
                                        const bool requirePrefix) const -> Expected<ResolvedTrigger> {
    ResolvedTrigger out;
    if (segments.empty()) {
        return out;
    }

    std::vector<Nt::MessageSegment> work;
    work.reserve(segments.size());
    std::size_t idx             = 0;
    bool        hasLeadingReply = false;
    while (idx < segments.size()) {
        if (segments[idx].is<Nt::ReplySeg>()) {
            hasLeadingReply = true;
            ++idx;
            continue;
        }
        if (IsBlankTextSeg(segments[idx])) {
            ++idx;
            continue;
        }
        break;
    }

    bool skippedReplyMention = false;
    for (int step = 0; step < 2 && idx < segments.size(); ++step) {
        while (idx < segments.size() && IsBlankTextSeg(segments[idx])) {
            ++idx;
        }
        if (idx >= segments.size()) {
            break;
        }
        const auto* at = segments[idx].asIf<Nt::AtSeg>();
        if (at == nullptr) {
            break;
        }
        if (!out.triggeredByMention && cfg.triggerOnMention && MatchesAtIdentity(*at, origin.selfUin, origin.selfUid)) {
            out.triggeredByMention = true;
            ++idx;
            continue;
        }
        if (!skippedReplyMention && hasLeadingReply && origin.quote.has_value() &&
            MatchesAtIdentity(*at, origin.quote->senderUin, origin.quote->senderUid)) {
            skippedReplyMention = true;
            ++idx;
            continue;
        }
        break;
    }
    for (; idx < segments.size(); ++idx) {
        if (!segments[idx].is<Nt::ReplySeg>()) {
            work.push_back(segments[idx]);
        }
    }
    if (work.empty()) {
        return out;
    }

    // Find first non-whitespace text segment at the front.
    std::size_t firstTextIdx = 0;
    while (firstTextIdx < work.size()) {
        const auto* ts = work[firstTextIdx].asIf<Nt::TextSeg>();
        if (ts == nullptr) {
            return out; // Message starts with non-text (e.g. an image) -> not a command.
        }
        if (!CommandInternal::TrimLeadingWhitespace(ts->text).empty()) {
            break;
        }
        ++firstTextIdx;
    }
    if (firstTextIdx >= work.size()) {
        return out;
    }
    if (firstTextIdx > 0) {
        work.erase(work.begin(), work.begin() + static_cast<std::ptrdiff_t>(firstTextIdx));
    }

    auto&                  firstText = work[0].as<Nt::TextSeg>().text;
    const std::string_view trimmed   = CommandInternal::TrimLeadingWhitespace(firstText);
    const std::size_t      leadDrop  = firstText.size() - trimmed.size();

    // Collect custom-prefix and no-prefix root commands under shared lock.
    std::vector<std::string>                  customPrefixes;
    std::vector<std::shared_ptr<CommandNode>> noPrefixRoots;
    std::vector<std::shared_ptr<CommandNode>> allRoots;
    {
        std::shared_lock lock(mMutex);
        allRoots = mRootCommands;
        for (const auto& root: mRootCommands) {
            if (!root) {
                continue;
            }
            if (root->prefixMode == Command::CommandPrefixMode::Custom) {
                for (const auto& cp: root->customPrefixes) {
                    if (!cp.empty()) {
                        customPrefixes.push_back(cp);
                    }
                }
            } else if (root->prefixMode == Command::CommandPrefixMode::None) {
                noPrefixRoots.push_back(root);
            }
        }
    }

    std::string matchedPrefix;
    bool        matchedGlobalPrefix = false;

    std::ranges::sort(customPrefixes, [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    for (const auto& cp: customPrefixes) {
        if (trimmed.starts_with(cp) && !CommandInternal::TrimLeadingWhitespace(trimmed.substr(cp.size())).empty()) {
            matchedPrefix       = cp;
            matchedGlobalPrefix = std::ranges::find(cfg.prefixes, cp) != cfg.prefixes.end();
            break;
        }
    }

    if (matchedPrefix.empty()) {
        std::vector<std::string> globalPrefixes = cfg.prefixes;
        std::ranges::sort(globalPrefixes,
                          [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        for (const auto& gp: globalPrefixes) {
            if (!gp.empty() && trimmed.starts_with(gp)) {
                if (const auto after = CommandInternal::TrimLeadingWhitespace(trimmed.substr(gp.size()));
                    !after.empty()) {
                    matchedPrefix       = gp;
                    matchedGlobalPrefix = true;
                    break;
                }
            }
        }
    }

    bool matchedNoPrefixCommand = false;
    if (matchedPrefix.empty()) {
        if (!requirePrefix || out.triggeredByMention) {
            // Proceed bare.
        } else {
            const std::string_view firstWord = CommandInternal::ExtractFirstWord(trimmed);
            for (const auto& root: noPrefixRoots) {
                if (NodeMatchesCommandToken(*root, firstWord, cfg.caseSensitive)) {
                    matchedNoPrefixCommand = true;
                    break;
                }
            }
            if (!matchedNoPrefixCommand) {
                return out;
            }
        }
    }

    firstText.erase(0, leadDrop + matchedPrefix.size());

    auto tokenized = Command::TokenizeSegments(work);
    if (!tokenized) {
        if (requirePrefix) {
            const std::string_view firstWord   = CommandInternal::ExtractFirstWord(firstText);
            bool                   matchesRoot = false;
            for (const auto& root: allRoots) {
                if (root && NodeMatchesCommandToken(*root, firstWord, cfg.caseSensitive)) {
                    matchesRoot = true;
                    break;
                }
            }
            if (!matchesRoot && !cfg.replyOnError.unknownCommand) {
                return out;
            }
        }
        return Unexpected(std::move(tokenized).error());
    }
    if (tokenized->empty() || (*tokenized)[0].kind != Command::CommandTokenKind::Text) {
        return out;
    }

    out.matched             = true;
    out.prefix              = std::move(matchedPrefix);
    out.matchedGlobalPrefix = matchedGlobalPrefix;
    out.commandToken        = (*tokenized)[0].text;
    out.tokens              = std::move(*tokenized);
    out.argStartIndex       = 1u;
    return out;
}

auto CommandRuntime::execute(const std::string_view line, Command::CommandOrigin origin)
        -> Async::Future<Command::CommandExecutionResult> {
    if (origin.rawLine.empty()) {
        origin.rawLine = std::string(line);
    }
    const Nt::MessageSegment seg = Nt::ToSegment(Nt::TextSeg{.text = std::string(line)});
    if (origin.rawSegments.empty()) {
        origin.rawSegments.push_back(seg);
    }
    return executeSegments(std::span{&seg, 1u}, std::move(origin));
}

auto CommandRuntime::executeSegments(const std::span<const Nt::MessageSegment> segments, Command::CommandOrigin origin)
        -> Async::Future<Command::CommandExecutionResult> {
    const auto             startTime = std::chrono::steady_clock::now();
    Command::CommandConfig cfg;
    {
        std::shared_lock lock(mMutex);
        cfg = mConfig;
    }
    if (origin.rawSegments.empty()) {
        origin.rawSegments.assign(segments.begin(), segments.end());
    }
    if (origin.rawLine.empty()) {
        origin.rawLine = CommandInternal::FormatSegmentsPlainText(segments);
    }

    const bool fromChat = origin.isChat() && origin.messageEvent.has_value();
    auto       trigger  = resolveChatTrigger(segments, origin, cfg, /*requirePrefix=*/fromChat);
    if (!trigger) {
        Command::CommandExecutionResult res;
        res.status    = Command::CommandStatus::ParseError;
        res.error     = trigger.error();
        res.plainText = trigger.error().message;
        res.durationMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime).count();
        if (fromChat && cfg.replyOnError.parseError) {
            (void) sendChatReply(origin, res.plainText, std::nullopt);
        }
        emitCommandExecutedEvent(origin, res);
        return Async::Future<Command::CommandExecutionResult>::resolved(std::move(res));
    }
    if (!trigger->matched) {
        Command::CommandExecutionResult res;
        res.status = Command::CommandStatus::NotMatched;
        res.durationMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime).count();
        return Async::Future<Command::CommandExecutionResult>::resolved(std::move(res));
    }

    origin.prefix             = trigger->prefix;
    origin.commandName        = trigger->commandToken;
    origin.triggeredByMention = trigger->triggeredByMention;
    const bool hadPrefix      = !trigger->prefix.empty() || trigger->triggeredByMention;
    return dispatchResolved(
            std::move(trigger->tokens), std::move(origin), fromChat, hadPrefix, trigger->matchedGlobalPrefix);
}

auto CommandRuntime::dispatchResolved(std::vector<Command::CommandToken> tokens,
                                      Command::CommandOrigin             origin,
                                      const bool                         fromChat,
                                      const bool                         hadPrefix,
                                      const bool                         matchedGlobalPrefix)
        -> Async::Future<Command::CommandExecutionResult> {
    const auto startTime = std::chrono::steady_clock::now();
    auto       elapsedMs = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime).count();
    };

    auto finishWithError = [&](const Command::CommandStatus status,
                               std::string                  message,
                               std::string                  cmdName       = {},
                               std::string                  qualifiedName = {},
                               std::string                  subPath       = {},
                               const bool allowReply = false) -> Async::Future<Command::CommandExecutionResult> {
        Command::CommandExecutionResult res;
        res.status         = status;
        res.matchedCommand = std::move(cmdName);
        res.qualifiedName  = std::move(qualifiedName);
        res.subcommandPath = std::move(subPath);
        res.plainText      = message;
        res.error          = MakeError(ErrorCategory::Command, CommonErrorCode::OperationFailed, message);
        res.durationMs     = elapsedMs();
        if (fromChat && allowReply && !message.empty()) {
            (void) co_await sendChatReply(origin, message, std::nullopt);
        }
        emitCommandExecutedEvent(origin, res);
        co_return res;
    };

    Command::CommandConfig                    cfg;
    std::vector<std::shared_ptr<CommandNode>> candidates;
    {
        std::shared_lock lock(mMutex);
        cfg = mConfig;
        for (const auto& root: mRootCommands) {
            if (!root || !NodeMatchesCommandToken(*root, tokens[0].text, cfg.caseSensitive)) {
                continue;
            }
            if (fromChat) {
                if (root->prefixMode == Command::CommandPrefixMode::Custom) {
                    const bool okCustom =
                            origin.triggeredByMention ||
                            std::ranges::find(root->customPrefixes, origin.prefix) != root->customPrefixes.end();
                    if (!okCustom) {
                        continue;
                    }
                } else if (root->prefixMode == Command::CommandPrefixMode::Default) {
                    if (const bool okDefault = origin.triggeredByMention || matchedGlobalPrefix; !okDefault) {
                        continue;
                    }
                }
            }
            candidates.push_back(root);
        }
    }

    if (candidates.empty()) {
        if (fromChat && !origin.triggeredByMention && !matchedGlobalPrefix) {
            Command::CommandExecutionResult res;
            res.status     = Command::CommandStatus::NotMatched;
            res.durationMs = elapsedMs();
            co_return res;
        }
        const std::string msg = "unknown command '" + tokens[0].text + "'";
        co_return co_await finishWithError(
                Command::CommandStatus::UnknownCommand, msg, tokens[0].text, {}, {}, cfg.replyOnError.unknownCommand);
    }

    std::shared_ptr<CommandNode> selectedRoot;
    if (candidates.size() == 1u) {
        selectedRoot = candidates[0];
    } else {
        std::ranges::sort(candidates, [](const auto& a, const auto& b) { return a->priority > b->priority; });
        const std::int32_t                        topPrio = candidates[0]->priority;
        std::vector<std::shared_ptr<CommandNode>> topCandidates;
        for (const auto& c: candidates) {
            if (c->priority == topPrio) {
                topCandidates.push_back(c);
            }
        }
        if (topCandidates.size() == 1u) {
            selectedRoot = topCandidates[0];
        } else {
            std::vector<std::shared_ptr<CommandNode>> scopeFiltered;
            for (const auto& c: topCandidates) {
                if (Command::HasScope(c->scopes, origin.scope())) {
                    scopeFiltered.push_back(c);
                }
            }
            if (scopeFiltered.size() == 1u) {
                selectedRoot = scopeFiltered[0];
            } else {
                const auto&       conflictList = scopeFiltered.empty() ? topCandidates : scopeFiltered;
                std::string       msg          = "ambiguous command '" + tokens[0].text + "'; specify namespace: ";
                const std::string pfx =
                        origin.prefix.empty() ? (cfg.prefixes.empty() ? "/" : cfg.prefixes[0]) : origin.prefix;
                for (std::size_t i = 0; i < conflictList.size(); ++i) {
                    if (i > 0) {
                        msg += ", ";
                    }
                    msg += pfx + conflictList[i]->qualifiedName;
                }
                co_return co_await finishWithError(
                        Command::CommandStatus::Conflict, msg, tokens[0].text, {}, {}, cfg.replyOnError.conflict);
            }
        }
    }

    auto        currentNode = selectedRoot;
    std::size_t argStart    = 1u;
    std::string subPath;
    while (argStart < tokens.size() && tokens[argStart].kind == Command::CommandTokenKind::Text) {
        std::shared_ptr<CommandNode> nextSub;
        {
            std::shared_lock lock(mMutex);
            for (const auto& sub: currentNode->subcommands) {
                if (!sub) {
                    continue;
                }
                bool match = CommandInternal::NamesEqual(sub->name, tokens[argStart].text, cfg.caseSensitive);
                if (!match) {
                    for (const auto& al: sub->aliases) {
                        if (CommandInternal::NamesEqual(al, tokens[argStart].text, cfg.caseSensitive)) {
                            match = true;
                            break;
                        }
                    }
                }
                if (match) {
                    nextSub = sub;
                    break;
                }
            }
        }
        if (!nextSub) {
            break;
        }
        if (!subPath.empty()) {
            subPath.push_back(' ');
        }
        subPath += nextSub->name;
        currentNode = std::move(nextSub);
        ++argStart;
    }

    if (fromChat && origin.isGroup() && currentNode->requireMention && !origin.triggeredByMention) {
        Command::CommandExecutionResult res;
        res.status     = Command::CommandStatus::NotMatched;
        res.durationMs = elapsedMs();
        co_return res;
    }

    const auto shouldReplyError = [&](const bool globalToggle, const bool isBareNoPrefixParse = false) noexcept {
        if (currentNode->replyOnError.has_value()) {
            return *currentNode->replyOnError;
        }
        if (isBareNoPrefixParse) {
            return false;
        }
        return globalToggle;
    };
    const bool isBareNoPrefix = fromChat && !hadPrefix && selectedRoot->prefixMode == Command::CommandPrefixMode::None;

    if (Command::HasScope(currentNode->scopes, origin.scope()) && origin.isGroup() && origin.groupId > 0 &&
        (origin.senderUin > 0 || !origin.senderUid.empty()) && (fromChat || origin.senderRole.empty())) {
        if (auto resolvedRole = co_await resolveGroupRoleForOrigin(origin.groupId, origin.senderUin, origin.senderUid);
            resolvedRole && resolvedRole->has_value() && !(*resolvedRole)->empty()) {
            origin.senderRole = **resolvedRole;
            if (origin.messageEvent.has_value()) {
                origin.messageEvent->senderRole = origin.senderRole;
            }
        }
    }

    auto        accessFailure = Command::CommandStatus::PermissionDenied;
    std::string accessReason;
    if (!checkOriginAccess(*currentNode, origin, cfg, true, true, &accessFailure, &accessReason)) {
        const bool replyAllowed = shouldReplyError(cfg.replyOnError.permissionDenied);
        co_return co_await finishWithError(
                accessFailure, accessReason, selectedRoot->name, currentNode->qualifiedName, subPath, replyAllowed);
    }

    if (origin.quote.has_value() && origin.quotedSegments.empty() && WantsQuotedImageFetch(*currentNode)) {
        if (auto fetched = co_await fetchQuotedForOrigin(origin); fetched && fetched->has_value()) {
            origin.quotedSegments = std::move((*fetched)->segments);
        }
    }

    std::vector<Command::Detail::CompiledOverload> overloads;
    std::vector<std::string>                       subNames;
    Command::CommandMeta                           nodeMeta;
    std::vector<MiddlewareEntry>                   middlewares;
    {
        std::shared_lock lock(mMutex);
        overloads   = currentNode->overloads;
        nodeMeta    = buildNodeMetaLocked(*currentNode);
        middlewares = mMiddlewares;
        for (const auto& sub: currentNode->subcommands) {
            if (sub && !sub->hidden) {
                subNames.push_back(sub->name);
            }
        }
    }

    const std::span<const Command::CommandToken> argTokens(tokens.data() + argStart, tokens.size() - argStart);

    if (overloads.empty()) {
        std::string msg;
        if (!argTokens.empty()) {
            msg = "unknown subcommand '" + argTokens[0].text + "' for '" + currentNode->name + "'";
            if (const auto hints = Command::SuggestClosest(argTokens[0].text, subNames, 3u); !hints.empty()) {
                msg += " (did you mean: ";
                for (std::size_t i = 0; i < hints.size(); ++i) {
                    if (i > 0) {
                        msg += ", ";
                    }
                    msg += hints[i];
                }
                msg += "?)";
            }
        } else {
            msg = "subcommand required for '" + currentNode->name + "'";
        }
        if (!subNames.empty()) {
            msg += "; available: ";
            for (std::size_t i = 0; i < subNames.size(); ++i) {
                if (i > 0) {
                    msg += ", ";
                }
                msg += subNames[i];
            }
        }
        co_return co_await finishWithError(Command::CommandStatus::ParseError,
                                           msg,
                                           selectedRoot->name,
                                           currentNode->qualifiedName,
                                           subPath,
                                           shouldReplyError(cfg.replyOnError.parseError, isBareNoPrefix));
    }

    auto lookupSoftEnum = [this](const std::string_view enumName) -> std::vector<std::string> {
        return getSoftEnumValues(enumName);
    };

    struct MatchedOverload {
        std::size_t                            index{};
        int                                    score{};
        std::size_t                            omittedOptionals{};
        std::vector<std::any>                  values;
        Utils::StringMap<Reflect::BridgeValue> flags;
    };
    std::optional<MatchedOverload> bestMatch;
    std::size_t                    bestFailureProgress = 0;
    std::string                    bestFailureMessage;

    for (std::size_t ovIdx = 0; ovIdx < overloads.size(); ++ovIdx) {
        const auto& ov        = overloads[ovIdx];
        auto        extracted = ExtractOverloadFlags(argTokens, ov.flags, origin, lookupSoftEnum);
        if (!extracted) {
            if (bestFailureMessage.empty()) {
                bestFailureMessage = extracted.error().message;
            }
            continue;
        }

        const std::span<const Command::CommandToken> posSpan(extracted->positional);
        std::size_t                                  tokCursor = 0;
        std::vector<std::any>                        parsedValues;
        parsedValues.reserve(ov.params.size());
        int         score            = 0;
        std::size_t omittedOptionals = 0;
        bool        failed           = false;
        std::string failureMsg;

        for (const auto& [schema, parse, makeDefault]: ov.params) {
            const std::size_t before = tokCursor;

            if (tokCursor >= posSpan.size()) {
                if (schema.fallbackQuote && (schema.kind == Command::CommandParamKind::UserTarget ||
                                             schema.kind == Command::CommandParamKind::ImageArg)) {
                    Command::ParseContext pctx{
                            .origin         = origin,
                            .tokens         = posSpan,
                            .index          = tokCursor,
                            .schema         = schema,
                            .lookupSoftEnum = lookupSoftEnum,
                    };
                    if (auto parsed = parse(pctx); parsed) {
                        tokCursor = pctx.index;
                        parsedValues.push_back(std::move(*parsed));
                        score += ParamSpecificity(schema.kind);
                        continue;
                    }
                }
                if (schema.optional || schema.hasDefault) {
                    parsedValues.push_back(makeDefault ? makeDefault() : std::any{});
                    ++omittedOptionals;
                    continue;
                }
                failed     = true;
                failureMsg = "missing required argument '" + schema.name + "'";
                break;
            }

            Command::ParseContext pctx{
                    .origin         = origin,
                    .tokens         = posSpan,
                    .index          = tokCursor,
                    .schema         = schema,
                    .lookupSoftEnum = lookupSoftEnum,
            };
            auto parsed = parse(pctx);
            if (!parsed) {
                failed     = true;
                failureMsg = parsed.error().message;
                break;
            }
            tokCursor = pctx.index;
            parsedValues.push_back(std::move(*parsed));
            score += (tokCursor > before ? 10 : 0) + ParamSpecificity(schema.kind);
        }

        if (!failed && tokCursor < posSpan.size()) {
            failed     = true;
            failureMsg = "unexpected extra argument '" + posSpan[tokCursor].text + "'";
        }

        if (failed) {
            if (bestFailureMessage.empty() || tokCursor >= bestFailureProgress) {
                bestFailureProgress = tokCursor;
                bestFailureMessage  = std::move(failureMsg);
            }
            continue;
        }

        const bool isBetter = !bestMatch.has_value() || score > bestMatch->score ||
                              (score == bestMatch->score && omittedOptionals < bestMatch->omittedOptionals);
        if (isBetter) {
            bestMatch = MatchedOverload{
                    .index            = ovIdx,
                    .score            = score,
                    .omittedOptionals = omittedOptionals,
                    .values           = std::move(parsedValues),
                    .flags            = std::move(extracted->flags),
            };
        }
    }

    if (!bestMatch.has_value()) {
        std::string msg = bestFailureMessage.empty() ? "invalid command arguments" : bestFailureMessage;
        if (!nodeMeta.overloads.empty() && !nodeMeta.overloads[0].usage.empty()) {
            const std::string pfx =
                    origin.prefix.empty() ? (cfg.prefixes.empty() ? "/" : cfg.prefixes[0]) : origin.prefix;
            msg += "\nUsage: " + pfx + selectedRoot->name + (subPath.empty() ? "" : " " + subPath) + " " +
                   nodeMeta.overloads[0].usage;
        }
        co_return co_await finishWithError(Command::CommandStatus::ParseError,
                                           msg,
                                           selectedRoot->name,
                                           currentNode->qualifiedName,
                                           subPath,
                                           shouldReplyError(cfg.replyOnError.parseError, isBareNoPrefix));
    }

    auto pluginGuard = std::make_shared<Plugin::PluginActivity::Guard>(
            currentNode->activity ? currentNode->activity->tryEnter() : Plugin::PluginActivity::Guard{});
    if (currentNode->activity && !*pluginGuard) {
        co_return co_await finishWithError(Command::CommandStatus::HandlerError,
                                           "command owner plugin is unloading",
                                           selectedRoot->name,
                                           currentNode->qualifiedName,
                                           subPath,
                                           false);
    }

    auto ctx = std::make_shared<Command::CommandContext>(
            origin,
            selectedRoot->name,
            currentNode->qualifiedName,
            currentNode->pluginName,
            subPath,
            bestMatch->flags,
            [this, origin](Nt::SendableMessage msg, const std::optional<bool> quote) {
                return sendChatReply(origin, std::move(msg), quote);
            },
            [this,
             origin](std::vector<Nt::ForwardNode> nodes, std::string prompt, std::string summary, std::string source) {
                return sendForwardReply(
                        origin, std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
            },
            [this, origin](std::string emojiId, const bool preferQuote, const bool set) {
                return sendReaction(origin, std::move(emojiId), preferQuote, set);
            },
            [this, origin] { return fetchQuotedForOrigin(origin); });

    auto mwCtx = std::make_shared<Command::CommandMiddlewareContext>(
            Command::CommandMiddlewareContext{.context = *ctx, .command = nodeMeta});

    auto chosenExecute = overloads[bestMatch->index].execute;
    auto parsedValues  = std::make_shared<std::vector<std::any>>(std::move(bestMatch->values));
    auto parsedFlags   = std::make_shared<Utils::StringMap<Reflect::BridgeValue>>(std::move(bestMatch->flags));
    const std::string ownerKeyCopy = currentNode->ownerKey;

    struct MiddlewareRunner final : std::enable_shared_from_this<MiddlewareRunner> {
        std::vector<MiddlewareEntry>                            middlewares;
        std::shared_ptr<Command::CommandContext>                ctx;
        std::shared_ptr<Command::CommandMiddlewareContext>      mwCtx;
        decltype(overloads[0].execute)                          chosenExecute;
        std::shared_ptr<std::vector<std::any>>                  parsedValues;
        std::shared_ptr<Utils::StringMap<Reflect::BridgeValue>> parsedFlags;
        std::string                                             ownerKey;

        auto run(const std::size_t idx) -> Async::Future<> {
            auto self = shared_from_this();
            if (self->mwCtx->cancelled) {
                co_return {};
            }
            if (idx >= self->middlewares.size()) {
                Async::Future<> fut;
                {
                    Plugin::ScopedOwnerPlugin            ownerScope(self->ownerKey);
                    Plugin::Detail::ScopedDispatchPlugin dispatchScope(self->ownerKey);
                    fut = self->chosenExecute(
                            *self->ctx, std::move(*self->parsedValues), std::move(*self->parsedFlags));
                }
                if (auto handlerRes = co_await std::move(fut); !handlerRes) {
                    co_return Unexpected(std::move(handlerRes).error());
                }
                co_return {};
            }

            const auto& mw = self->middlewares[idx];
            if (auto mwGuard = mw.activity ? mw.activity->tryEnter() : Plugin::PluginActivity::Guard{};
                mw.activity && !mwGuard) {
                if (auto nextRes = co_await self->run(idx + 1u); !nextRes) {
                    co_return Unexpected(std::move(nextRes).error());
                }
                co_return {};
            }

            auto calledNext = std::make_shared<bool>(false);
            auto nextFn     = [self, idx, calledNext]() -> Async::Future<> {
                if (*calledNext || self->mwCtx->cancelled) {
                    return Async::Future<>::resolved();
                }
                *calledNext = true;
                return self->run(idx + 1u);
            };
            if (auto mwRes = co_await mw.fn(*self->mwCtx, std::move(nextFn)); !mwRes) {
                co_return Unexpected(std::move(mwRes).error());
            }
            co_return {};
        }
    };

    auto runner           = std::make_shared<MiddlewareRunner>();
    runner->middlewares   = std::move(middlewares);
    runner->ctx           = ctx;
    runner->mwCtx         = mwCtx;
    runner->chosenExecute = std::move(chosenExecute);
    runner->parsedValues  = std::move(parsedValues);
    runner->parsedFlags   = std::move(parsedFlags);
    runner->ownerKey      = ownerKeyCopy;

    auto execOutcome = co_await runner->run(0u);

    pluginGuard.reset();

    Command::CommandExecutionResult result;
    result.matchedCommand = selectedRoot->name;
    result.qualifiedName  = currentNode->qualifiedName;
    result.subcommandPath = subPath;
    result.entries        = ctx->output().entries();
    result.plainText      = ctx->output().plainText();
    result.segments       = ctx->output().allSegments();
    result.data           = ctx->output().data();

    if (mwCtx->cancelled) {
        result.status = Command::CommandStatus::Cancelled;
        result.error  = mwCtx->cancelError.value_or(
                MakeError(ErrorCategory::Command, CommonErrorCode::Cancelled, "command cancelled by middleware"));
        if (result.plainText.empty() && result.error.has_value()) {
            result.plainText = result.error->message;
        }
    } else if (!execOutcome) {
        result.status = Command::CommandStatus::HandlerError;
        result.error  = execOutcome.error();
        if (result.plainText.empty()) {
            result.plainText = execOutcome.error().message;
        }
    } else if (ctx->output().hasError()) {
        result.status = Command::CommandStatus::HandlerError;
        result.error  = MakeError(ErrorCategory::Command, CommonErrorCode::OperationFailed, result.plainText);
    } else {
        result.status = Command::CommandStatus::Ok;
    }

    if (fromChat && !result.segments.empty()) {
        (void) co_await sendChatReply(origin, Nt::SendableMessage{result.segments}, ctx->output().quoteReply());
    } else if (fromChat && !execOutcome && !result.plainText.empty() && !ctx->hasImmediateReplies()) {
        (void) co_await sendChatReply(origin, result.plainText, ctx->output().quoteReply());
    }

    result.durationMs = elapsedMs();
    emitCommandExecutedEvent(origin, result);
    co_return result;
}

auto CommandRuntime::sendChatReply(Command::CommandOrigin    origin,
                                   Nt::SendableMessage       content,
                                   const std::optional<bool> quoteOverride) -> Async::Future<Nt::SendMessageResult> {
    ChatSenderFn sender;
    {
        std::lock_guard lock(mHookMutex);
        sender = mChatSender;
    }
    if (!sender || origin.peerUid.empty()) {
        co_return Nt::SendMessageResult{};
    }

    Command::CommandConfig cfg;
    {
        std::shared_lock lock(mMutex);
        cfg = mConfig;
    }

    bool shouldQuote = false;
    if (quoteOverride.has_value()) {
        shouldQuote = *quoteOverride;
    } else if (origin.isGroup()) {
        shouldQuote = cfg.quoteReplyInGroup;
    } else {
        shouldQuote = cfg.quoteReplyInPrivate;
    }

    const std::string normalizedText =
            CommandInternal::NormalizeForSelfLoop(CommandInternal::FormatSegmentsPlainText(content.segments()));
    recordSelfSentMessage(origin.peerUid, normalizedText);

    Nt::MessageBuilder builder;
    if (shouldQuote && !origin.msgId.empty()) {
        builder.reply(origin.msgId, origin.msgSeq);
    }
    for (const auto& seg: content.segments()) {
        builder.add(seg);
    }

    auto sent = co_await sender(origin.peer(), std::move(builder));
    if (sent && !sent->msgId.empty()) {
        recordSelfSentMessage(origin.peerUid, normalizedText, sent->msgId);
    }
    if (!sent) {
        co_return Unexpected(std::move(sent).error());
    }
    co_return std::move(*sent);
}

auto CommandRuntime::sendForwardReply(Command::CommandOrigin       origin,
                                      std::vector<Nt::ForwardNode> nodes,
                                      std::string                  prompt,
                                      std::string                  summary,
                                      std::string                  source) -> Async::Future<Nt::SendMessageResult> {
    ForwardSenderFn sender;
    {
        std::lock_guard lock(mHookMutex);
        sender = mForwardSender;
    }
    if (!sender || origin.peerUid.empty()) {
        co_return Nt::SendMessageResult{};
    }
    auto sent =
            co_await sender(origin.peer(), std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
    if (!sent) {
        co_return Unexpected(std::move(sent).error());
    }
    co_return std::move(*sent);
}

auto CommandRuntime::sendReaction(Command::CommandOrigin origin,
                                  std::string            emojiId,
                                  const bool             preferQuote,
                                  const bool             set) -> Async::Future<> {
    ReactionSenderFn            sender;
    QuotedMessageBySeqFetcherFn bySeqFetcher;
    {
        std::lock_guard lock(mHookMutex);
        sender       = mReactionSender;
        bySeqFetcher = mQuotedMessageBySeqFetcher;
    }
    if (!sender || origin.peerUid.empty()) {
        co_return Unexpected(ErrorCategory::Command, CommonErrorCode::NotLoaded, "reaction sender is not configured");
    }

    std::string  targetMsgId  = origin.msgId;
    std::int64_t targetMsgSeq = origin.msgSeq;
    if (preferQuote && origin.quote.has_value()) {
        targetMsgId  = origin.quote->msgId;
        targetMsgSeq = origin.quote->msgSeq;
    }

    if (targetMsgId.empty() && targetMsgSeq > 0 && bySeqFetcher) {
        if (auto rec = co_await bySeqFetcher(origin.peer(), targetMsgSeq); rec && rec->has_value()) {
            targetMsgId = (*rec)->msgId;
        }
    }
    if (targetMsgId.empty()) {
        co_return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "target message ID unavailable");
    }

    auto res = co_await sender(origin.peer(), targetMsgId, emojiId, set);
    if (!res && targetMsgSeq > 0 && bySeqFetcher) {
        if (auto rec = co_await bySeqFetcher(origin.peer(), targetMsgSeq);
            rec && rec->has_value() && !(*rec)->msgId.empty() && (*rec)->msgId != targetMsgId) {
            targetMsgId = (*rec)->msgId;
            res         = co_await sender(origin.peer(), targetMsgId, emojiId, set);
        }
    }
    if (!res) {
        co_return Unexpected(std::move(res).error());
    }
    co_return {};
}

auto CommandRuntime::fetchQuotedForOrigin(Command::CommandOrigin origin)
        -> Async::Future<std::optional<Nt::MessageRecord>> {
    if (!origin.quote.has_value() || origin.peerUid.empty()) {
        co_return std::nullopt;
    }
    QuotedMessageFetcherFn      byIdFetcher;
    QuotedMessageBySeqFetcherFn bySeqFetcher;
    {
        std::lock_guard lock(mHookMutex);
        byIdFetcher  = mQuotedMessageFetcher;
        bySeqFetcher = mQuotedMessageBySeqFetcher;
    }
    if (!origin.quote->msgId.empty() && byIdFetcher) {
        if (auto fetched = co_await byIdFetcher(origin.peer(), origin.quote->msgId); fetched && fetched->has_value()) {
            co_return std::move(*fetched);
        }
    }
    if (origin.quote->msgSeq > 0 && bySeqFetcher) {
        if (auto fetched = co_await bySeqFetcher(origin.peer(), origin.quote->msgSeq);
            fetched && fetched->has_value()) {
            co_return std::move(*fetched);
        }
    }
    co_return std::nullopt;
}

auto CommandRuntime::resolveGroupRoleForOrigin(const std::int64_t groupId,
                                               const std::int64_t senderUin,
                                               std::string senderUid) -> Async::Future<std::optional<std::string>> {
    if (groupId <= 0 || (senderUin <= 0 && senderUid.empty())) {
        co_return std::nullopt;
    }
    GroupMemberRoleResolverFn resolver;
    {
        std::lock_guard lock(mHookMutex);
        resolver = mGroupMemberRoleResolver;
    }
    if (!resolver) {
        co_return std::nullopt;
    }
    auto resolved = co_await resolver(groupId, senderUin, std::move(senderUid));
    if (!resolved || !resolved->has_value() || (*resolved)->empty()) {
        co_return std::nullopt;
    }
    co_return std::move(*resolved);
}

void CommandRuntime::emitCommandExecutedEvent(const Command::CommandOrigin&          origin,
                                              const Command::CommandExecutionResult& result) const {
    Event::CommandExecutedEvent ev{
            .commandName    = result.matchedCommand,
            .qualifiedName  = result.qualifiedName,
            .subcommandPath = result.subcommandPath,
            .originKind     = std::string(Command::CommandOriginKindName(origin.kind)),
            .status         = std::string(Command::CommandStatusName(result.status)),
            .senderUin      = origin.senderUin,
            .groupId        = origin.groupId,
            .rawLine        = origin.rawLine,
            .errorMessage   = result.error ? result.error->message : std::string{},
            .durationMs     = result.durationMs,
            .succeeded      = result.ok(),
    };
    (void) Event::EventBus::emit<Event::Events::CommandExecuted>(std::move(ev),
                                                                 Event::Detail::KernelPublishAccess::token());
}

} // namespace CloverNT::Core::Subsystems
