#include <CloverNT/API/Command/Parser.hpp>
#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/Core/Command/Internal.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Command {

namespace {

    [[nodiscard]] auto SegmentDisplayText(const Nt::MessageSegment& seg) -> std::string {
        return seg.visit([&]<class SegT>(const SegT& val) -> std::string {
            if constexpr (std::same_as<SegT, Nt::TextSeg>) {
                return val.text;
            } else if constexpr (std::same_as<SegT, Nt::AtSeg>) {
                if (!val.name.empty()) {
                    return "@" + val.name;
                }
                if (val.uin > 0) {
                    return "@" + std::to_string(val.uin);
                }
                return "@" + val.uid;
            } else if constexpr (std::same_as<SegT, Nt::AtAllSeg>) {
                return "@all";
            } else if constexpr (std::same_as<SegT, Nt::ImageSeg>) {
                return val.summary.empty() ? "[image]" : val.summary;
            } else if constexpr (std::same_as<SegT, Nt::FaceSeg>) {
                return val.name.empty() ? "[face:" + std::to_string(val.id) + "]" : ("[" + val.name + "]");
            } else if constexpr (std::same_as<SegT, Nt::ReplySeg>) {
                return {};
            } else {
                return "[" + std::string(Nt::SegmentTypeName<SegT>()) + "]";
            }
        });
    }

} // namespace

auto ParseCommandScopeName(const std::string_view name) noexcept -> std::optional<CommandScope> {
    if (Utils::IequalsAscii(name, "none")) {
        return CommandScope::None;
    }
    if (Utils::IequalsAscii(name, "group")) {
        return CommandScope::Group;
    }
    if (Utils::IequalsAscii(name, "private") || Utils::IequalsAscii(name, "friend")) {
        return CommandScope::Private;
    }
    if (Utils::IequalsAscii(name, "temp")) {
        return CommandScope::Temp;
    }
    if (Utils::IequalsAscii(name, "self")) {
        return CommandScope::Self;
    }
    if (Utils::IequalsAscii(name, "console")) {
        return CommandScope::Console;
    }
    if (Utils::IequalsAscii(name, "programmatic")) {
        return CommandScope::Programmatic;
    }
    if (Utils::IequalsAscii(name, "remotedebug") || Utils::IequalsAscii(name, "remote_debug") ||
        Utils::IequalsAscii(name, "remote-debug")) {
        return CommandScope::RemoteDebug;
    }
    if (Utils::IequalsAscii(name, "chat")) {
        return CommandScope::Chat;
    }
    if (Utils::IequalsAscii(name, "chatwithself") || Utils::IequalsAscii(name, "chat_with_self")) {
        return CommandScope::ChatWithSelf;
    }
    if (Utils::IequalsAscii(name, "system")) {
        return CommandScope::System;
    }
    if (Utils::IequalsAscii(name, "all")) {
        return CommandScope::All;
    }
    return std::nullopt;
}

auto FormatCommandScopes(const CommandScope scopes) -> std::vector<std::string> {
    std::vector<std::string> out;
    if (HasScope(scopes, CommandScope::Group)) {
        out.emplace_back("group");
    }
    if (HasScope(scopes, CommandScope::Private)) {
        out.emplace_back("private");
    }
    if (HasScope(scopes, CommandScope::Temp)) {
        out.emplace_back("temp");
    }
    if (HasScope(scopes, CommandScope::Self)) {
        out.emplace_back("self");
    }
    if (HasScope(scopes, CommandScope::Console)) {
        out.emplace_back("console");
    }
    if (HasScope(scopes, CommandScope::Programmatic)) {
        out.emplace_back("programmatic");
    }
    if (HasScope(scopes, CommandScope::RemoteDebug)) {
        out.emplace_back("remoteDebug");
    }
    return out;
}

auto ParseCommandOriginKind(const std::string_view name) noexcept -> std::optional<CommandOriginKind> {
    if (Utils::IequalsAscii(name, "group")) {
        return CommandOriginKind::Group;
    }
    if (Utils::IequalsAscii(name, "private") || Utils::IequalsAscii(name, "friend")) {
        return CommandOriginKind::Private;
    }
    if (Utils::IequalsAscii(name, "temp")) {
        return CommandOriginKind::Temp;
    }
    if (Utils::IequalsAscii(name, "self")) {
        return CommandOriginKind::Self;
    }
    if (Utils::IequalsAscii(name, "console")) {
        return CommandOriginKind::Console;
    }
    if (Utils::IequalsAscii(name, "programmatic")) {
        return CommandOriginKind::Programmatic;
    }
    if (Utils::IequalsAscii(name, "remotedebug") || Utils::IequalsAscii(name, "remote_debug") ||
        Utils::IequalsAscii(name, "remote-debug")) {
        return CommandOriginKind::RemoteDebug;
    }
    return std::nullopt;
}

auto ParseCommandRole(const std::string_view name) noexcept -> std::optional<CommandRole> {
    if (Utils::IequalsAscii(name, "any")) {
        return CommandRole::Any;
    }
    if (Utils::IequalsAscii(name, "groupadmin") || Utils::IequalsAscii(name, "group_admin") ||
        Utils::IequalsAscii(name, "admin")) {
        return CommandRole::GroupAdmin;
    }
    if (Utils::IequalsAscii(name, "groupowner") || Utils::IequalsAscii(name, "group_owner") ||
        Utils::IequalsAscii(name, "owner")) {
        return CommandRole::GroupOwner;
    }
    if (Utils::IequalsAscii(name, "botadmin") || Utils::IequalsAscii(name, "bot_admin")) {
        return CommandRole::BotAdmin;
    }
    if (Utils::IequalsAscii(name, "self")) {
        return CommandRole::Self;
    }
    if (Utils::IequalsAscii(name, "system")) {
        return CommandRole::System;
    }
    return std::nullopt;
}

auto ParseCommandPrefixMode(const std::string_view name) noexcept -> std::optional<CommandPrefixMode> {
    if (Utils::IequalsAscii(name, "default")) {
        return CommandPrefixMode::Default;
    }
    if (Utils::IequalsAscii(name, "custom")) {
        return CommandPrefixMode::Custom;
    }
    if (Utils::IequalsAscii(name, "none")) {
        return CommandPrefixMode::None;
    }
    return std::nullopt;
}

auto ParseCommandChatMode(const std::string_view name) noexcept -> std::optional<CommandChatMode> {
    if (Utils::IequalsAscii(name, "auto")) {
        return CommandChatMode::Auto;
    }
    if (Utils::IequalsAscii(name, "off") || Utils::IequalsAscii(name, "disabled") ||
        Utils::IequalsAscii(name, "none")) {
        return CommandChatMode::Off;
    }
    if (Utils::IequalsAscii(name, "selfonly") || Utils::IequalsAscii(name, "self_only") ||
        Utils::IequalsAscii(name, "self-only") || Utils::IequalsAscii(name, "self")) {
        return CommandChatMode::SelfOnly;
    }
    if (Utils::IequalsAscii(name, "all") || Utils::IequalsAscii(name, "on") || Utils::IequalsAscii(name, "enabled")) {
        return CommandChatMode::All;
    }
    return std::nullopt;
}

auto ParseCommandParamKind(const std::string_view name) noexcept -> std::optional<CommandParamKind> {
    if (Utils::IequalsAscii(name, "int") || Utils::IequalsAscii(name, "int32")) {
        return CommandParamKind::Int32;
    }
    if (Utils::IequalsAscii(name, "int64") || Utils::IequalsAscii(name, "long")) {
        return CommandParamKind::Int64;
    }
    if (Utils::IequalsAscii(name, "number") || Utils::IequalsAscii(name, "float") ||
        Utils::IequalsAscii(name, "double")) {
        return CommandParamKind::Number;
    }
    if (Utils::IequalsAscii(name, "bool") || Utils::IequalsAscii(name, "boolean")) {
        return CommandParamKind::Bool;
    }
    if (Utils::IequalsAscii(name, "string") || Utils::IequalsAscii(name, "word")) {
        return CommandParamKind::String;
    }
    if (Utils::IequalsAscii(name, "rest") || Utils::IequalsAscii(name, "greedy") ||
        Utils::IequalsAscii(name, "greedytext")) {
        return CommandParamKind::GreedyText;
    }
    if (Utils::IequalsAscii(name, "segments") || Utils::IequalsAscii(name, "rawsegments")) {
        return CommandParamKind::RawSegments;
    }
    if (Utils::IequalsAscii(name, "enum")) {
        return CommandParamKind::Enum;
    }
    if (Utils::IequalsAscii(name, "softenum") || Utils::IequalsAscii(name, "soft_enum")) {
        return CommandParamKind::SoftEnum;
    }
    if (Utils::IequalsAscii(name, "user") || Utils::IequalsAscii(name, "usertarget") ||
        Utils::IequalsAscii(name, "target")) {
        return CommandParamKind::UserTarget;
    }
    if (Utils::IequalsAscii(name, "image") || Utils::IequalsAscii(name, "imagearg")) {
        return CommandParamKind::ImageArg;
    }
    if (Utils::IequalsAscii(name, "duration") || Utils::IequalsAscii(name, "time")) {
        return CommandParamKind::Duration;
    }
    if (Utils::IequalsAscii(name, "custom")) {
        return CommandParamKind::Custom;
    }
    return std::nullopt;
}

auto Duration::format() const -> std::string {
    return FormatDuration(*this);
}

auto RawSegments::plainText() const -> std::string {
    return Core::CommandInternal::FormatSegmentsPlainText(segments);
}

auto CommandOrigin::FromMessageEvent(const Event::MessageEvent& msg, const bool isSelf) -> CommandOrigin {
    CommandOrigin origin;
    if (isSelf || msg.subType == "self") {
        origin.kind = CommandOriginKind::Self;
    } else if (msg.subType == "group" || msg.chatType == 2 || msg.groupId > 0) {
        origin.kind = CommandOriginKind::Group;
    } else if (msg.subType == "temp" || msg.chatType == 100) {
        origin.kind = CommandOriginKind::Temp;
    } else {
        origin.kind = CommandOriginKind::Private;
    }
    origin.senderUin  = msg.senderUin;
    origin.senderUid  = msg.senderUid;
    origin.senderName = msg.senderName;
    origin.senderCard = msg.senderCard;
    origin.senderRole = msg.senderRole;
    origin.groupId    = msg.groupId;
    origin.groupName  = msg.groupName;
    origin.chatType   = msg.chatType;
    origin.peerUid    = msg.peerUid;
    origin.peerUin    = msg.peerUin;
    origin.selfUin    = msg.selfUin;
    origin.selfUid    = msg.selfUid;
    origin.msgId      = msg.msgId;
    origin.msgSeq     = msg.msgSeq;
    origin.timestamp  = msg.timestamp;
    origin.rawLine = !msg.rawText.empty() ? msg.rawText : Core::CommandInternal::FormatSegmentsPlainText(msg.segments);
    origin.rawSegments  = msg.segments;
    origin.quote        = msg.quote;
    origin.messageEvent = msg;

    if (!origin.quote.has_value()) {
        for (const auto& seg: msg.segments) {
            if (const auto* rep = seg.asIf<Nt::ReplySeg>(); rep != nullptr) {
                origin.quote = Nt::QuotedMessage{
                        .msgId     = rep->msgId,
                        .msgSeq    = rep->msgSeq,
                        .senderUin = rep->senderUin,
                        .senderUid = rep->senderUid,
                        .rawText   = rep->text,
                };
                break;
            }
        }
    }
    return origin;
}

void CommandOutput::addText(const CommandOutputLevel level, const std::string_view text) {
    if (level == CommandOutputLevel::Error) {
        mHasError = true;
    }
    CommandOutputEntry entry;
    entry.level = level;
    entry.text  = std::string(text);
    entry.segments.push_back(Nt::ToSegment(Nt::TextSeg{.text = entry.text}));
    mEntries.push_back(std::move(entry));
}

void CommandOutput::info(const std::string_view text) {
    addText(CommandOutputLevel::Info, text);
}

void CommandOutput::success(const std::string_view text) {
    addText(CommandOutputLevel::Success, text);
}

void CommandOutput::warn(const std::string_view text) {
    addText(CommandOutputLevel::Warn, text);
}

void CommandOutput::error(const std::string_view text) {
    addText(CommandOutputLevel::Error, text);
}

void CommandOutput::send(Nt::SendableMessage message, const CommandOutputLevel level) {
    if (level == CommandOutputLevel::Error) {
        mHasError = true;
    }
    auto               segs = std::move(message).take();
    CommandOutputEntry entry;
    entry.level    = level;
    entry.text     = Core::CommandInternal::FormatSegmentsPlainText(segs);
    entry.segments = std::move(segs);
    mEntries.push_back(std::move(entry));
}

void CommandOutput::setData(Reflect::BridgeValue data) {
    mData = std::move(data);
}

void CommandOutput::setQuoteReply(const bool quote) noexcept {
    mQuoteReply = quote;
}

void CommandOutput::clear() noexcept {
    mEntries.clear();
    mData.reset();
    mQuoteReply.reset();
    mHasError = false;
}

auto CommandOutput::plainText() const -> std::string {
    std::string out;
    for (std::size_t i = 0; i < mEntries.size(); ++i) {
        if (i > 0 && !out.empty() && !mEntries[i].text.empty()) {
            out.push_back('\n');
        }
        out += mEntries[i].text;
    }
    return out;
}

auto CommandOutput::allSegments() const -> std::vector<Nt::MessageSegment> {
    std::vector<Nt::MessageSegment> out;
    for (std::size_t i = 0; i < mEntries.size(); ++i) {
        if (mEntries[i].segments.empty()) {
            continue;
        }
        if (!out.empty()) {
            if (auto* lastText = out.back().asIf<Nt::TextSeg>(); lastText != nullptr) {
                lastText->text.push_back('\n');
            } else {
                out.push_back(Nt::ToSegment(Nt::TextSeg{.text = "\n"}));
            }
        }
        for (const auto& seg: mEntries[i].segments) {
            if (const auto* nextText = seg.asIf<Nt::TextSeg>();
                nextText != nullptr && !out.empty() && out.back().is<Nt::TextSeg>()) {
                out.back().as<Nt::TextSeg>().text += nextText->text;
            } else {
                out.push_back(seg);
            }
        }
    }
    return out;
}

CommandContext::CommandContext(CommandOrigin                          origin,
                               std::string                            commandName,
                               std::string                            qualifiedName,
                               std::string                            pluginName,
                               std::string                            subcommandPath,
                               Utils::StringMap<Reflect::BridgeValue> flags,
                               ReplyCallback                          replyCallback,
                               ForwardCallback                        forwardCallback,
                               ReactCallback                          reactCallback,
                               FetchQuotedCallback                    fetchQuotedCallback)
    : mOrigin(std::move(origin)),
      mCommandName(std::move(commandName)),
      mQualifiedName(std::move(qualifiedName)),
      mPluginName(std::move(pluginName)),
      mSubcommandPath(std::move(subcommandPath)),
      mFlags(std::move(flags)),
      mReplyCallback(std::move(replyCallback)),
      mForwardCallback(std::move(forwardCallback)),
      mReactCallback(std::move(reactCallback)),
      mFetchQuotedCallback(std::move(fetchQuotedCallback)) {}

auto CommandContext::reply(Nt::SendableMessage content, const std::optional<bool> quote)
        -> Async::Future<Nt::SendMessageResult> {
    ++mImmediateReplyCount;
    if (mReplyCallback && mOrigin.isChat()) {
        return mReplyCallback(std::move(content), quote);
    }
    mOutput.send(std::move(content), CommandOutputLevel::Info);
    return Async::Future<Nt::SendMessageResult>::resolved(Nt::SendMessageResult{});
}

auto CommandContext::replyForward(std::vector<Nt::ForwardNode> nodes,
                                  std::string                  prompt,
                                  std::string                  summary,
                                  std::string                  source) -> Async::Future<Nt::SendMessageResult> {
    ++mImmediateReplyCount;
    if (mForwardCallback && mOrigin.isChat()) {
        return mForwardCallback(std::move(nodes), std::move(prompt), std::move(summary), std::move(source));
    }
    if (const auto text = Core::CommandInternal::FormatForwardNodesPlainText(nodes); !text.empty()) {
        mOutput.info(text);
    } else if (!prompt.empty()) {
        mOutput.info(prompt);
    }
    return Async::Future<Nt::SendMessageResult>::resolved(Nt::SendMessageResult{});
}

auto CommandContext::react(const std::string_view emojiId, const bool preferQuote, const bool set) -> Async::Future<> {
    if (emojiId.empty()) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "emojiId cannot be empty"));
    }
    if (!mOrigin.isChat()) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Command, CommonErrorCode::InvalidState, "react requires a chat origin"));
    }
    if (!mReactCallback) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Command, CommonErrorCode::NotLoaded, "reaction sender is not configured"));
    }
    return mReactCallback(std::string(emojiId), preferQuote, set);
}

auto CommandContext::fetchQuotedMessage() -> Async::Future<std::optional<Nt::MessageRecord>> {
    if (!mOrigin.quote.has_value()) {
        return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
    }
    if (!mFetchQuotedCallback) {
        return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
    }
    return mFetchQuotedCallback();
}

auto TokenizeSegments(const std::span<const Nt::MessageSegment> segments) -> Expected<std::vector<CommandToken>> {
    std::vector<CommandToken> tokens;
    for (std::size_t segIdx = 0; segIdx < segments.size(); ++segIdx) {
        const auto& seg = segments[segIdx];
        if (seg.is<Nt::ReplySeg>()) {
            continue;
        }
        const auto* textSeg = seg.asIf<Nt::TextSeg>();
        if (textSeg == nullptr) {
            CommandToken tok;
            tok.kind               = CommandTokenKind::Segment;
            tok.text               = SegmentDisplayText(seg);
            tok.rawText            = tok.text;
            tok.segment            = seg;
            tok.sourceSegmentIndex = segIdx;
            tokens.push_back(std::move(tok));
            continue;
        }

        const std::string_view sv = textSeg->text;
        std::size_t            i  = 0;
        while (i < sv.size()) {
            if (const auto ws = Core::CommandInternal::MatchWhitespaceLen(sv, i); ws > 0) {
                i += ws;
                continue;
            }
            const std::size_t startPos = i;
            std::string       buf;
            bool              quoted = false;
            char              quoteChar;

            if (sv[i] == '"' || sv[i] == '\'') {
                quoted    = true;
                quoteChar = sv[i];
                ++i;
                bool closed = false;
                while (i < sv.size()) {
                    const char ch = sv[i];
                    if (ch == '\\' && i + 1u < sv.size()) {
                        const char next = sv[i + 1u];
                        if (next == quoteChar || next == '\\') {
                            buf.push_back(next);
                            i += 2u;
                            continue;
                        }
                        if (next == 'n') {
                            buf.push_back('\n');
                            i += 2u;
                            continue;
                        }
                        if (next == 't') {
                            buf.push_back('\t');
                            i += 2u;
                            continue;
                        }
                    }
                    if (ch == quoteChar) {
                        ++i;
                        closed = true;
                        break;
                    }
                    buf.push_back(ch);
                    ++i;
                }
                if (!closed) {
                    return Unexpected(ErrorCategory::Command,
                                      CommonErrorCode::ParseFailed,
                                      std::string("unterminated quoted string starting with ") + quoteChar);
                }
            } else {
                while (i < sv.size()) {
                    if (Core::CommandInternal::MatchWhitespaceLen(sv, i) > 0) {
                        break;
                    }
                    if (sv[i] == '\\' && i + 1u < sv.size()) {
                        if (const char next = sv[i + 1u]; next == ' ' || next == '"' || next == '\'' || next == '\\') {
                            buf.push_back(next);
                            i += 2u;
                            continue;
                        }
                    }
                    buf.push_back(sv[i]);
                    ++i;
                }
            }

            CommandToken tok;
            tok.kind               = CommandTokenKind::Text;
            tok.text               = std::move(buf);
            tok.rawText            = std::string(sv.substr(startPos, i - startPos));
            tok.sourceSegmentIndex = segIdx;
            tok.sourceCharOffset   = startPos;
            tok.sourceCharLength   = i - startPos;
            tok.quoted             = quoted;
            tokens.push_back(std::move(tok));
        }
    }
    return tokens;
}

auto TokenizeText(const std::string_view text) -> Expected<std::vector<CommandToken>> {
    const Nt::MessageSegment seg = Nt::ToSegment(Nt::TextSeg{.text = std::string(text)});
    return TokenizeSegments(std::span{&seg, 1u});
}

} // namespace CloverNT::Command

namespace CloverNT::Core::CommandInternal {

auto FormatOverloadUsage(const std::vector<Command::CommandParamSchema>& params,
                         const std::vector<Command::CommandFlagSchema>&  flags) -> std::string {
    std::string out;
    for (const auto& p: params) {
        if (!out.empty()) {
            out.push_back(' ');
        }
        const std::string typeLabel =
                !p.typeName.empty() ? p.typeName : std::string(Command::CommandParamKindName(p.kind));
        std::string inner = p.name;
        if (!typeLabel.empty() && typeLabel != "string") {
            inner += ": " + typeLabel;
        }
        if (p.optional || p.hasDefault) {
            out += "[" + inner + "]";
        } else {
            out += "<" + inner + ">";
        }
    }
    for (const auto& f: flags) {
        if (!out.empty()) {
            out.push_back(' ');
        }
        std::string flagStr = "[--" + f.name;
        if (f.shortName != '\0') {
            flagStr += "/-";
            flagStr.push_back(f.shortName);
        }
        if (f.kind != Command::CommandParamKind::Bool) {
            const std::string typeLabel =
                    !f.typeName.empty() ? f.typeName : std::string(Command::CommandParamKindName(f.kind));
            flagStr += " <" + typeLabel + ">";
        }
        flagStr.push_back(']');
        out += flagStr;
    }
    return out;
}

auto FormatSegmentsPlainText(const std::span<const Nt::MessageSegment> segments) -> std::string {
    std::string out;
    for (const auto& seg: segments) {
        seg.visit([&]<class SegT>(const SegT& val) {
            if constexpr (std::same_as<SegT, Nt::TextSeg>) {
                out += val.text;
            } else if constexpr (std::same_as<SegT, Nt::AtSeg>) {
                if (!val.name.empty()) {
                    out += "@" + val.name;
                } else if (val.uin > 0) {
                    out += "@" + std::to_string(val.uin);
                } else if (!val.uid.empty()) {
                    out += "@" + val.uid;
                }
            } else if constexpr (std::same_as<SegT, Nt::AtAllSeg>) {
                out += "@all";
            } else if constexpr (std::same_as<SegT, Nt::ImageSeg>) {
                out += val.summary.empty() ? "[image]" : val.summary;
            } else if constexpr (std::same_as<SegT, Nt::ForwardSeg>) {
                out += !val.prompt.empty() ? val.prompt : !val.summary.empty() ? val.summary : "[forward]";
            } else if constexpr (std::same_as<SegT, Nt::ReplySeg>) {
                // Skip reply prefix in plain text summary.
            } else {
                out += "[" + std::string(Nt::SegmentTypeName<SegT>()) + "]";
            }
        });
    }
    return out;
}

auto FormatForwardNodesPlainText(const std::span<const Nt::ForwardNode> nodes) -> std::string {
    std::string out;
    for (const auto& node: nodes) {
        const auto text = FormatSegmentsPlainText(node.segments);
        if (text.empty()) {
            continue;
        }
        if (!out.empty()) {
            out += "\n\n";
        }
        out += text;
    }
    return out;
}

auto NormalizeTrimmed(const std::string_view text) -> std::string {
    return std::string(TrimWhitespace(text));
}

auto NormalizeForSelfLoop(const std::string_view text) -> std::string {
    std::string out;
    out.reserve(text.size());
    bool prevSpace = false;
    for (const char ch: NormalizeTrimmed(text)) {
        if (ch == '\r') {
            continue;
        }
        if (ch == ' ' || ch == '\t' || ch == '\n') {
            if (!prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(ch);
            prevSpace = false;
        }
    }
    return out;
}

} // namespace CloverNT::Core::CommandInternal
