#pragma once

#include <CloverNT/API/Events/Nt/MessageEvents.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Reflect/TypeId.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Nt/MessageBuilder.hpp>
#include <CloverNT/Nt/Segments.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Command {

using CommandHandleId                                    = std::uint64_t;
inline constexpr CommandHandleId kInvalidCommandHandleId = 0;

enum class CommandScope : std::uint32_t {
    None         = 0u,
    Group        = 1u << 0u,
    Private      = 1u << 1u,
    Temp         = 1u << 2u,
    Self         = 1u << 3u,
    Console      = 1u << 4u,
    Programmatic = 1u << 5u,
    RemoteDebug  = 1u << 6u,

    Chat         = Group | Private | Temp,
    ChatWithSelf = Chat | Self,
    System       = Console | Programmatic | RemoteDebug,
    All          = ChatWithSelf | System,
};

[[nodiscard]] constexpr auto operator|(const CommandScope lhs, const CommandScope rhs) noexcept -> CommandScope {
    return static_cast<CommandScope>(static_cast<std::uint32_t>(lhs) | static_cast<std::uint32_t>(rhs));
}

[[nodiscard]] constexpr auto operator&(const CommandScope lhs, const CommandScope rhs) noexcept -> CommandScope {
    return static_cast<CommandScope>(static_cast<std::uint32_t>(lhs) & static_cast<std::uint32_t>(rhs));
}

[[nodiscard]] constexpr auto operator~(const CommandScope value) noexcept -> CommandScope {
    return static_cast<CommandScope>(~static_cast<std::uint32_t>(value));
}

constexpr auto operator|=(CommandScope& lhs, const CommandScope rhs) noexcept -> CommandScope& {
    lhs = lhs | rhs;
    return lhs;
}

constexpr auto operator&=(CommandScope& lhs, const CommandScope rhs) noexcept -> CommandScope& {
    lhs = lhs & rhs;
    return lhs;
}

[[nodiscard]] constexpr bool HasScope(const CommandScope mask, const CommandScope flag) noexcept {
    return (static_cast<std::uint32_t>(mask) & static_cast<std::uint32_t>(flag)) != 0u;
}

[[nodiscard]] CloverNT_API auto ParseCommandScopeName(std::string_view name) noexcept -> std::optional<CommandScope>;
[[nodiscard]] CloverNT_API auto FormatCommandScopes(CommandScope scopes) -> std::vector<std::string>;

enum class CommandOriginKind : std::uint8_t {
    Group        = 0,
    Private      = 1,
    Temp         = 2,
    Self         = 3,
    Console      = 4,
    Programmatic = 5,
    RemoteDebug  = 6,
};

[[nodiscard]] constexpr auto CommandOriginKindName(const CommandOriginKind kind) noexcept -> std::string_view {
    switch (kind) {
    case CommandOriginKind::Group:
        return "group";
    case CommandOriginKind::Private:
        return "private";
    case CommandOriginKind::Temp:
        return "temp";
    case CommandOriginKind::Self:
        return "self";
    case CommandOriginKind::Console:
        return "console";
    case CommandOriginKind::Programmatic:
        return "programmatic";
    case CommandOriginKind::RemoteDebug:
        return "remoteDebug";
    }
    return "programmatic";
}

[[nodiscard]] constexpr auto CommandOriginKindToScope(const CommandOriginKind kind) noexcept -> CommandScope {
    switch (kind) {
    case CommandOriginKind::Group:
        return CommandScope::Group;
    case CommandOriginKind::Private:
        return CommandScope::Private;
    case CommandOriginKind::Temp:
        return CommandScope::Temp;
    case CommandOriginKind::Self:
        return CommandScope::Self;
    case CommandOriginKind::Console:
        return CommandScope::Console;
    case CommandOriginKind::Programmatic:
        return CommandScope::Programmatic;
    case CommandOriginKind::RemoteDebug:
        return CommandScope::RemoteDebug;
    }
    return CommandScope::Programmatic;
}

[[nodiscard]] CloverNT_API auto ParseCommandOriginKind(std::string_view name) noexcept
        -> std::optional<CommandOriginKind>;

enum class CommandRole : std::uint8_t {
    Any        = 0,
    GroupAdmin = 1,
    GroupOwner = 2,
    BotAdmin   = 3,
    Self       = 4,
    System     = 5,
};

[[nodiscard]] constexpr auto CommandRoleName(const CommandRole role) noexcept -> std::string_view {
    switch (role) {
    case CommandRole::Any:
        return "any";
    case CommandRole::GroupAdmin:
        return "groupAdmin";
    case CommandRole::GroupOwner:
        return "groupOwner";
    case CommandRole::BotAdmin:
        return "botAdmin";
    case CommandRole::Self:
        return "self";
    case CommandRole::System:
        return "system";
    }
    return "any";
}

[[nodiscard]] CloverNT_API auto ParseCommandRole(std::string_view name) noexcept -> std::optional<CommandRole>;

enum class CommandPrefixMode : std::uint8_t {
    Default = 0,
    Custom  = 1,
    None    = 2,
};

[[nodiscard]] constexpr auto CommandPrefixModeName(const CommandPrefixMode mode) noexcept -> std::string_view {
    switch (mode) {
    case CommandPrefixMode::Default:
        return "default";
    case CommandPrefixMode::Custom:
        return "custom";
    case CommandPrefixMode::None:
        return "none";
    }
    return "default";
}

[[nodiscard]] CloverNT_API auto ParseCommandPrefixMode(std::string_view name) noexcept
        -> std::optional<CommandPrefixMode>;

enum class CommandChatMode : std::uint8_t {
    Auto     = 0, // Headless -> All, Desktop -> Off
    Off      = 1, // Disable chat message triggers (zero EventBus subscriptions)
    SelfOnly = 2, // Only handle self-sent chat messages (Events::MessageSent)
    All      = 3, // Handle incoming chat messages (and self-sent when allowSelfMessages is true)
};

[[nodiscard]] constexpr auto CommandChatModeName(const CommandChatMode mode) noexcept -> std::string_view {
    switch (mode) {
    case CommandChatMode::Auto:
        return "auto";
    case CommandChatMode::Off:
        return "off";
    case CommandChatMode::SelfOnly:
        return "selfOnly";
    case CommandChatMode::All:
        return "all";
    }
    return "auto";
}

[[nodiscard]] CloverNT_API auto ParseCommandChatMode(std::string_view name) noexcept -> std::optional<CommandChatMode>;

enum class CommandStatus : std::uint8_t {
    Ok               = 0,
    NotMatched       = 1,
    UnknownCommand   = 2,
    ParseError       = 3,
    PermissionDenied = 4,
    ScopeMismatch    = 5,
    Conflict         = 6,
    GuardRejected    = 7,
    HandlerError     = 8,
    Cancelled        = 9,
};

[[nodiscard]] constexpr auto CommandStatusName(const CommandStatus status) noexcept -> std::string_view {
    switch (status) {
    case CommandStatus::Ok:
        return "ok";
    case CommandStatus::NotMatched:
        return "notMatched";
    case CommandStatus::UnknownCommand:
        return "unknownCommand";
    case CommandStatus::ParseError:
        return "parseError";
    case CommandStatus::PermissionDenied:
        return "permissionDenied";
    case CommandStatus::ScopeMismatch:
        return "scopeMismatch";
    case CommandStatus::Conflict:
        return "conflict";
    case CommandStatus::GuardRejected:
        return "guardRejected";
    case CommandStatus::HandlerError:
        return "handlerError";
    case CommandStatus::Cancelled:
        return "cancelled";
    }
    return "unknown";
}

struct UserTarget {
    std::int64_t uin{};
    std::string  uid;
    std::string  name;
    bool         fromMention{false};
    bool         fromQuote{false};

    [[nodiscard]] auto display() const -> std::string {
        if (!name.empty()) {
            return name;
        }
        if (uin > 0) {
            return std::to_string(uin);
        }
        return uid;
    }

    [[nodiscard]] bool valid() const noexcept {
        return uin > 0 || !uid.empty();
    }
};

struct ImageArg {
    Nt::ImageSeg segment;
    bool         fromQuote{false};

    [[nodiscard]] auto url() const noexcept -> const std::string& {
        return segment.url;
    }
    [[nodiscard]] auto path() const noexcept -> const std::string& {
        return segment.path;
    }
    [[nodiscard]] auto file() const noexcept -> const std::string& {
        return segment.file;
    }
    [[nodiscard]] auto md5() const noexcept -> const std::string& {
        return segment.md5;
    }
    [[nodiscard]] auto width() const noexcept -> std::int32_t {
        return segment.width;
    }
    [[nodiscard]] auto height() const noexcept -> std::int32_t {
        return segment.height;
    }
};

struct Duration {
    std::chrono::milliseconds value{0};

    constexpr Duration() noexcept = default;

    template <class Rep, class Period>
    // ReSharper disable once CppNonExplicitConvertingConstructor
    constexpr Duration(const std::chrono::duration<Rep, Period> dur) noexcept
        : value(std::chrono::duration_cast<std::chrono::milliseconds>(dur)) {}

    [[nodiscard]] constexpr auto ms() const noexcept -> std::int64_t {
        return value.count();
    }

    [[nodiscard]] constexpr auto seconds() const noexcept -> std::int64_t {
        return std::chrono::duration_cast<std::chrono::seconds>(value).count();
    }

    [[nodiscard]] CloverNT_API auto format() const -> std::string;

    [[nodiscard]] constexpr bool operator==(const Duration& other) const noexcept  = default;
    [[nodiscard]] constexpr auto operator<=>(const Duration& other) const noexcept = default;
};

struct GreedyText {
    std::string value;

    GreedyText() = default;
    // ReSharper disable CppNonExplicitConvertingConstructor
    GreedyText(std::string text) noexcept : value(std::move(text)) {}
    GreedyText(std::string_view text) : value(text) {}
    GreedyText(const char* text) : value(text != nullptr ? text : "") {}
    // ReSharper restore CppNonExplicitConvertingConstructor

    [[nodiscard]] auto str() const noexcept -> const std::string& {
        return value;
    }
    [[nodiscard]] auto view() const noexcept -> std::string_view {
        return value;
    }
    [[nodiscard]] bool empty() const noexcept {
        return value.empty();
    }

    // ReSharper disable once CppNonExplicitConversionOperator
    [[nodiscard]] operator std::string_view() const noexcept {
        return value;
    }
};

struct RawSegments {
    std::vector<Nt::MessageSegment> segments;

    [[nodiscard]] CloverNT_API auto plainText() const -> std::string;

    [[nodiscard]] bool empty() const noexcept {
        return segments.empty();
    }
    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return segments.size();
    }
};

struct SoftEnumValue {
    std::string enumName;
    std::string value;

    [[nodiscard]] auto view() const noexcept -> std::string_view {
        return value;
    }
};

template <Reflect::FixedString EnumName>
struct SoftEnum {
    static constexpr std::string_view kEnumName = EnumName.view();

    std::string value;

    SoftEnum() = default;
    // ReSharper disable CppNonExplicitConvertingConstructor
    SoftEnum(std::string v) noexcept : value(std::move(v)) {}
    SoftEnum(std::string_view v) : value(v) {}
    SoftEnum(const char* v) : value(v != nullptr ? v : "") {}
    // ReSharper restore CppNonExplicitConvertingConstructor

    [[nodiscard]] auto view() const noexcept -> std::string_view {
        return value;
    }

    // ReSharper disable once CppNonExplicitConversionOperator
    [[nodiscard]] operator std::string_view() const noexcept {
        return value;
    }

    [[nodiscard]] bool operator==(const SoftEnum& other) const noexcept = default;
    [[nodiscard]] bool operator==(const std::string_view other) const noexcept {
        return value == other;
    }
};

enum class CommandTokenKind : std::uint8_t {
    Text    = 0,
    Segment = 1,
};

struct CommandToken {
    CommandTokenKind                  kind{CommandTokenKind::Text};
    std::string                       text;
    std::string                       rawText;
    std::optional<Nt::MessageSegment> segment;
    std::size_t                       sourceSegmentIndex{};
    std::size_t                       sourceCharOffset{};
    std::size_t                       sourceCharLength{};
    bool                              quoted{false};
};

enum class CommandParamKind : std::uint8_t {
    Int32       = 0,
    Int64       = 1,
    Number      = 2,
    Bool        = 3,
    String      = 4,
    GreedyText  = 5,
    RawSegments = 6,
    Enum        = 7,
    SoftEnum    = 8,
    UserTarget  = 9,
    ImageArg    = 10,
    Duration    = 11,
    Custom      = 12,
};

[[nodiscard]] constexpr auto CommandParamKindName(const CommandParamKind kind) noexcept -> std::string_view {
    switch (kind) {
    case CommandParamKind::Int32:
        return "int";
    case CommandParamKind::Int64:
        return "int64";
    case CommandParamKind::Number:
        return "number";
    case CommandParamKind::Bool:
        return "bool";
    case CommandParamKind::String:
        return "string";
    case CommandParamKind::GreedyText:
        return "rest";
    case CommandParamKind::RawSegments:
        return "segments";
    case CommandParamKind::Enum:
        return "enum";
    case CommandParamKind::SoftEnum:
        return "softEnum";
    case CommandParamKind::UserTarget:
        return "user";
    case CommandParamKind::ImageArg:
        return "image";
    case CommandParamKind::Duration:
        return "duration";
    case CommandParamKind::Custom:
        return "custom";
    }
    return "string";
}

[[nodiscard]] CloverNT_API auto ParseCommandParamKind(std::string_view name) noexcept
        -> std::optional<CommandParamKind>;

struct ParamOptions {
    bool                       fallbackQuote{false};
    std::optional<double>      minValue;
    std::optional<double>      maxValue;
    std::optional<std::size_t> minLength;
    std::optional<std::size_t> maxLength;
    std::string                pattern;
    std::string                defaultDisplay;
    std::string                softEnumName;
};

struct CommandParamSchema {
    std::string                name;
    std::string                description;
    CommandParamKind           kind{CommandParamKind::String};
    std::string                typeName;
    bool                       optional{false};
    bool                       hasDefault{false};
    std::string                defaultDisplay;
    bool                       fallbackQuote{false};
    std::optional<double>      minValue;
    std::optional<double>      maxValue;
    std::optional<std::size_t> minLength;
    std::optional<std::size_t> maxLength;
    std::string                pattern;
    std::vector<std::string>   enumValues;
    std::string                softEnumName;
};

struct CommandFlagSchema {
    std::string              name;
    char                     shortName{};
    std::string              description;
    CommandParamKind         kind{CommandParamKind::Bool};
    std::string              typeName;
    std::vector<std::string> enumValues;
    std::string              softEnumName;
};

struct CommandOverloadMeta {
    std::vector<CommandParamSchema> params;
    std::vector<CommandFlagSchema>  flags;
    std::string                     description;
    std::string                     usage;
};

struct CommandMeta {
    std::string                      name;
    std::string                      pluginName;
    std::string                      ownerKey;
    std::string                      qualifiedName;
    std::string                      description;
    std::vector<std::string>         aliases;
    CommandScope                     scopes{CommandScope::All};
    CommandRole                      minRole{CommandRole::Any};
    std::string                      permission;
    CommandPrefixMode                prefixMode{CommandPrefixMode::Default};
    std::vector<std::string>         customPrefixes;
    std::int32_t                     priority{0};
    bool                             hidden{false};
    bool                             requireMention{false};
    std::optional<bool>              replyOnError;
    std::vector<CommandOverloadMeta> overloads;
    std::vector<CommandMeta>         subcommands;
};

struct CommandOrigin {
    CommandOriginKind                  kind{CommandOriginKind::Programmatic};
    std::int64_t                       senderUin{};
    std::string                        senderUid;
    std::string                        senderName;
    std::string                        senderCard;
    std::string                        senderRole; // "owner" | "admin" | "member" | ""
    std::int64_t                       groupId{};
    std::string                        groupName;
    std::int32_t                       chatType{};
    std::string                        peerUid;
    std::int64_t                       peerUin{};
    std::int64_t                       selfUin{};
    std::string                        selfUid;
    std::string                        msgId;
    std::int64_t                       msgSeq{};
    std::int64_t                       timestamp{};
    std::string                        rawLine;
    std::string                        prefix;
    std::string                        commandName;
    std::string                        sourcePlugin;
    std::vector<Nt::MessageSegment>    rawSegments;
    std::optional<Nt::QuotedMessage>   quote;
    std::vector<Nt::MessageSegment>    quotedSegments;
    std::optional<Event::MessageEvent> messageEvent;
    bool                               triggeredByMention{false};

    [[nodiscard]] auto scope() const noexcept -> CommandScope {
        return CommandOriginKindToScope(kind);
    }

    [[nodiscard]] bool isChat() const noexcept {
        return kind == CommandOriginKind::Group || kind == CommandOriginKind::Private ||
               kind == CommandOriginKind::Temp || kind == CommandOriginKind::Self;
    }

    [[nodiscard]] bool isGroup() const noexcept {
        return kind == CommandOriginKind::Group || (kind == CommandOriginKind::Self && groupId > 0);
    }

    [[nodiscard]] bool isPrivate() const noexcept {
        return kind == CommandOriginKind::Private || (kind == CommandOriginKind::Self && groupId == 0 && chatType == 1);
    }

    [[nodiscard]] bool isTemp() const noexcept {
        return kind == CommandOriginKind::Temp;
    }

    [[nodiscard]] bool isSelf() const noexcept {
        return kind == CommandOriginKind::Self;
    }

    [[nodiscard]] bool isSystem() const noexcept {
        return kind == CommandOriginKind::Console || kind == CommandOriginKind::Programmatic ||
               kind == CommandOriginKind::RemoteDebug;
    }

    [[nodiscard]] bool hasQuote() const noexcept {
        return quote.has_value();
    }

    [[nodiscard]] auto peer() const -> Nt::Peer {
        return Nt::Peer{.chatType = chatType, .peerUid = peerUid, .guildId = {}};
    }

    [[nodiscard]] auto displaySender() const -> std::string {
        if (!senderCard.empty()) {
            return senderCard;
        }
        if (!senderName.empty()) {
            return senderName;
        }
        if (senderUin > 0) {
            return std::to_string(senderUin);
        }
        if (!sourcePlugin.empty()) {
            return sourcePlugin;
        }
        return std::string(CommandOriginKindName(kind));
    }

    [[nodiscard]] CloverNT_API static auto FromMessageEvent(const Event::MessageEvent& msg, bool isSelf = false)
            -> CommandOrigin;

    [[nodiscard]] static auto Console() -> CommandOrigin {
        CommandOrigin origin;
        origin.kind = CommandOriginKind::Console;
        return origin;
    }

    [[nodiscard]] static auto Programmatic(std::string sourcePlugin = {}) -> CommandOrigin {
        CommandOrigin origin;
        origin.kind         = CommandOriginKind::Programmatic;
        origin.sourcePlugin = std::move(sourcePlugin);
        return origin;
    }

    [[nodiscard]] static auto RemoteDebug(const std::int64_t groupId = 0, const std::int64_t senderUin = 0)
            -> CommandOrigin {
        CommandOrigin origin;
        origin.kind      = CommandOriginKind::RemoteDebug;
        origin.groupId   = groupId;
        origin.senderUin = senderUin;
        return origin;
    }

    [[nodiscard]] static auto Group(const std::int64_t groupId,
                                    const std::int64_t senderUin,
                                    std::string        senderRole = "member") -> CommandOrigin {
        CommandOrigin origin;
        origin.kind       = CommandOriginKind::Group;
        origin.chatType   = 2;
        origin.groupId    = groupId;
        origin.peerUin    = groupId;
        origin.peerUid    = std::to_string(groupId);
        origin.senderUin  = senderUin;
        origin.senderRole = std::move(senderRole);
        return origin;
    }

    [[nodiscard]] static auto Private(const std::int64_t senderUin, std::string peerUid = {}) -> CommandOrigin {
        CommandOrigin origin;
        origin.kind      = CommandOriginKind::Private;
        origin.chatType  = 1;
        origin.senderUin = senderUin;
        origin.peerUin   = senderUin;
        origin.peerUid   = peerUid.empty() ? std::to_string(senderUin) : std::move(peerUid);
        return origin;
    }
};

enum class CommandOutputLevel : std::uint8_t {
    Info    = 0,
    Success = 1,
    Warn    = 2,
    Error   = 3,
};

[[nodiscard]] constexpr auto CommandOutputLevelName(const CommandOutputLevel level) noexcept -> std::string_view {
    switch (level) {
    case CommandOutputLevel::Info:
        return "info";
    case CommandOutputLevel::Success:
        return "success";
    case CommandOutputLevel::Warn:
        return "warn";
    case CommandOutputLevel::Error:
        return "error";
    }
    return "info";
}

struct CommandOutputEntry {
    CommandOutputLevel              level{CommandOutputLevel::Info};
    std::string                     text;
    std::vector<Nt::MessageSegment> segments;
};

class CloverNT_API CommandOutput final {
public:
    void info(std::string_view text);
    void success(std::string_view text);
    void warn(std::string_view text);
    void error(std::string_view text);

    template <class... Args>
        requires(sizeof...(Args) > 0)
    void info(std::format_string<Args...> fmt, Args&&... args) {
        info(std::format(fmt, std::forward<Args>(args)...));
    }

    template <class... Args>
        requires(sizeof...(Args) > 0)
    void success(std::format_string<Args...> fmt, Args&&... args) {
        success(std::format(fmt, std::forward<Args>(args)...));
    }

    template <class... Args>
        requires(sizeof...(Args) > 0)
    void warn(std::format_string<Args...> fmt, Args&&... args) {
        warn(std::format(fmt, std::forward<Args>(args)...));
    }

    template <class... Args>
        requires(sizeof...(Args) > 0)
    void error(std::format_string<Args...> fmt, Args&&... args) {
        error(std::format(fmt, std::forward<Args>(args)...));
    }

    void send(Nt::SendableMessage message, CommandOutputLevel level = CommandOutputLevel::Info);

    void setData(Reflect::BridgeValue data);
    void setQuoteReply(bool quote) noexcept;
    void clear() noexcept;

    [[nodiscard]] auto entries() const noexcept -> const std::vector<CommandOutputEntry>& {
        return mEntries;
    }
    [[nodiscard]] auto data() const noexcept -> const std::optional<Reflect::BridgeValue>& {
        return mData;
    }
    [[nodiscard]] auto quoteReply() const noexcept -> std::optional<bool> {
        return mQuoteReply;
    }
    [[nodiscard]] auto plainText() const -> std::string;
    [[nodiscard]] auto allSegments() const -> std::vector<Nt::MessageSegment>;
    [[nodiscard]] bool hasError() const noexcept {
        return mHasError;
    }
    [[nodiscard]] bool succeeded() const noexcept {
        return !mHasError;
    }
    [[nodiscard]] bool empty() const noexcept {
        return mEntries.empty() && !mData.has_value();
    }

private:
    void addText(CommandOutputLevel level, std::string_view text);

    std::vector<CommandOutputEntry>     mEntries;
    std::optional<Reflect::BridgeValue> mData;
    std::optional<bool>                 mQuoteReply;
    bool                                mHasError{false};
};

class CloverNT_API CommandContext final {
public:
    using ReplyCallback = std::function<Async::Future<Nt::SendMessageResult>(Nt::SendableMessage, std::optional<bool>)>;
    using ForwardCallback     = std::function<Async::Future<Nt::SendMessageResult>(
            std::vector<Nt::ForwardNode>, std::string, std::string, std::string)>;
    using ReactCallback       = std::function<Async::Future<>(std::string, bool, bool)>;
    using FetchQuotedCallback = std::function<Async::Future<std::optional<Nt::MessageRecord>>()>;

    CommandContext(CommandOrigin                          origin,
                   std::string                            commandName,
                   std::string                            qualifiedName,
                   std::string                            pluginName,
                   std::string                            subcommandPath,
                   Utils::StringMap<Reflect::BridgeValue> flags,
                   ReplyCallback                          replyCallback       = {},
                   ForwardCallback                        forwardCallback     = {},
                   ReactCallback                          reactCallback       = {},
                   FetchQuotedCallback                    fetchQuotedCallback = {});

    [[nodiscard]] auto origin() const noexcept -> const CommandOrigin& {
        return mOrigin;
    }
    [[nodiscard]] auto output() noexcept -> CommandOutput& {
        return mOutput;
    }
    [[nodiscard]] auto output() const noexcept -> const CommandOutput& {
        return mOutput;
    }
    [[nodiscard]] auto commandName() const noexcept -> const std::string& {
        return mCommandName;
    }
    [[nodiscard]] auto qualifiedName() const noexcept -> const std::string& {
        return mQualifiedName;
    }
    [[nodiscard]] auto pluginName() const noexcept -> const std::string& {
        return mPluginName;
    }
    [[nodiscard]] auto subcommandPath() const noexcept -> const std::string& {
        return mSubcommandPath;
    }
    [[nodiscard]] auto flags() const noexcept -> const Utils::StringMap<Reflect::BridgeValue>& {
        return mFlags;
    }
    [[nodiscard]] bool hasFlag(const std::string_view name) const noexcept {
        const auto it = mFlags.find(name);
        if (it == mFlags.end()) {
            return false;
        }
        if (const auto* b = std::get_if<bool>(&it->second.data); b != nullptr) {
            return *b;
        }
        return !it->second.isNull();
    }

    template <class T>
    [[nodiscard]] auto flag(const std::string_view name) const -> std::optional<T> {
        const auto it = mFlags.find(name);
        if (it == mFlags.end()) {
            return std::nullopt;
        }
        auto converted = Reflect::FromBridge<T>(it->second);
        if (!converted) {
            return std::nullopt;
        }
        return std::move(*converted);
    }

    [[nodiscard]] auto reply(Nt::SendableMessage content, std::optional<bool> quote = std::nullopt)
            -> Async::Future<Nt::SendMessageResult>;

    [[nodiscard]] auto replyForward(std::vector<Nt::ForwardNode> nodes,
                                    std::string                  prompt  = {},
                                    std::string                  summary = {},
                                    std::string                  source  = {}) -> Async::Future<Nt::SendMessageResult>;

    [[nodiscard]] auto react(std::string_view emojiId, bool preferQuote = false, bool set = true) -> Async::Future<>;

    [[nodiscard]] auto fetchQuotedMessage() -> Async::Future<std::optional<Nt::MessageRecord>>;

    [[nodiscard]] bool hasImmediateReplies() const noexcept {
        return mImmediateReplyCount > 0;
    }

private:
    CommandOrigin                          mOrigin;
    CommandOutput                          mOutput;
    std::string                            mCommandName;
    std::string                            mQualifiedName;
    std::string                            mPluginName;
    std::string                            mSubcommandPath;
    Utils::StringMap<Reflect::BridgeValue> mFlags;
    ReplyCallback                          mReplyCallback;
    ForwardCallback                        mForwardCallback;
    ReactCallback                          mReactCallback;
    FetchQuotedCallback                    mFetchQuotedCallback;
    std::size_t                            mImmediateReplyCount{0};
};

struct CommandExecutionResult {
    CommandStatus                       status{CommandStatus::NotMatched};
    std::string                         matchedCommand;
    std::string                         qualifiedName;
    std::string                         subcommandPath;
    std::string                         plainText;
    std::vector<Nt::MessageSegment>     segments;
    std::vector<CommandOutputEntry>     entries;
    std::optional<Reflect::BridgeValue> data;
    std::optional<Error>                error;
    double                              durationMs{};

    [[nodiscard]] bool ok() const noexcept {
        return status == CommandStatus::Ok;
    }
};

struct CommandCompletion {
    std::string value;
    std::string display;
    std::string description;
    std::string kind; // "command" | "subcommand" | "enum" | "softEnum" | "flag"
};

enum class CommandHighlightKind : std::uint8_t {
    Default        = 0,
    ValidCommand   = 1,
    InvalidCommand = 2,
    Subcommand     = 3,
    Flag           = 4,
    String         = 5,
    Number         = 6,
    Duration       = 7,
    Enum           = 8,
    Mention        = 9,
    Error          = 10,
};

struct CommandHighlightSpan {
    std::size_t          startByte{};
    std::size_t          lengthBytes{};
    CommandHighlightKind kind{CommandHighlightKind::Default};
};

struct CommandLineAnalysis {
    std::vector<CommandHighlightSpan> spans;
    std::string                       ghostHint;
    bool                              ghostAcceptsOnRight{false};
};

struct CommandErrorReplyConfig {
    bool parseError{true};
    bool permissionDenied{true};
    bool unknownCommand{false};
    bool conflict{true};
};

struct CommandConfig {
    CommandChatMode           chatMode{CommandChatMode::Auto};
    std::vector<std::string>  prefixes{"/"};
    bool                      triggerOnMention{true};
    bool                      allowSelfMessages{true};
    std::vector<std::int64_t> botAdmins;
    bool                      enableBuiltinHelp{true};
    bool                      quoteReplyInGroup{true};
    bool                      quoteReplyInPrivate{false};
    CommandErrorReplyConfig   replyOnError{};
    bool                      caseSensitive{false};
};

struct CommandMiddlewareContext {
    CommandContext&      context;
    const CommandMeta&   command;
    bool                 cancelled{false};
    std::optional<Error> cancelError;

    void cancel(std::string reason = {}) {
        cancelled = true;
        if (!reason.empty()) {
            cancelError = MakeError(ErrorCategory::Command, CommonErrorCode::Cancelled, std::move(reason));
        }
    }
};

using CommandNextFn       = std::function<Async::Future<>()>;
using CommandMiddlewareFn = std::function<Async::Future<>(CommandMiddlewareContext&, CommandNextFn)>;
using CommandPermissionResolverFn =
        std::function<Expected<bool>(const CommandOrigin&, const CommandMeta&, std::string_view permissionNode)>;
using CommandGuardFn = std::function<Expected<void>(const CommandOrigin&)>;

} // namespace CloverNT::Command

namespace CloverNT::Reflect {

template <>
struct DisableAggregate<Command::Duration> : std::true_type {};

template <>
struct DisableAggregate<Command::GreedyText> : std::true_type {};

template <>
struct DisableAggregate<Command::RawSegments> : std::true_type {};

template <>
struct MarshalTraits<Command::Duration> {
    static auto toBridge(const Command::Duration& d, MarshalContext&) -> Expected<BridgeValue> {
        BridgeValue::Object obj;
        obj.emplace_back("ms", BridgeValue{d.ms()});
        obj.emplace_back("seconds", BridgeValue{d.seconds()});
        obj.emplace_back("text", BridgeValue{d.format()});
        return BridgeValue{std::move(obj)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<Command::Duration> {
        if (const auto* i = std::get_if<std::int64_t>(&v.data); i != nullptr) {
            return Command::Duration{std::chrono::milliseconds{*i}};
        }
        if (const auto* d = std::get_if<double>(&v.data); d != nullptr) {
            return Command::Duration{std::chrono::milliseconds{static_cast<std::int64_t>(*d)}};
        }
        if (const auto* msField = v.findField("ms"); msField != nullptr) {
            if (const auto* i = std::get_if<std::int64_t>(&msField->data); i != nullptr) {
                return Command::Duration{std::chrono::milliseconds{*i}};
            }
            if (const auto* d = std::get_if<double>(&msField->data); d != nullptr) {
                return Command::Duration{std::chrono::milliseconds{static_cast<std::int64_t>(*d)}};
            }
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected Duration object or milliseconds integer");
    }
};

template <>
struct MarshalTraits<Command::GreedyText> {
    static auto toBridge(const Command::GreedyText& g, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{g.value};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<Command::GreedyText> {
        auto s = Reflect::FromBridge<std::string>(v, ctx);
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        return Command::GreedyText{std::move(*s)};
    }
};

template <>
struct MarshalTraits<Command::RawSegments> {
    static auto toBridge(const Command::RawSegments& r, MarshalContext& ctx) -> Expected<BridgeValue> {
        return ToBridge(r.segments, ctx);
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<Command::RawSegments> {
        auto segs = Reflect::FromBridge<std::vector<Nt::MessageSegment>>(v, ctx);
        if (!segs) {
            return Unexpected(std::move(segs).error());
        }
        return Command::RawSegments{.segments = std::move(*segs)};
    }
};

} // namespace CloverNT::Reflect
