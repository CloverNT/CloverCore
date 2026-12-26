#pragma once

#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>
#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost {
struct JsRuntimeState;
} // namespace CloverNT::Core::JsHost

namespace CloverNT::Core::Bindings {

struct CommandParamSchemaDto {
    std::string                             name;
    std::optional<std::string>              description;
    std::string                             kind;
    std::optional<std::string>              typeName;
    std::optional<bool>                     optional;
    std::optional<bool>                     hasDefault;
    std::optional<std::string>              defaultDisplay;
    std::optional<bool>                     fallbackQuote;
    std::optional<double>                   minValue;
    std::optional<double>                   maxValue;
    std::optional<std::uint32_t>            minLength;
    std::optional<std::uint32_t>            maxLength;
    std::optional<std::string>              pattern;
    std::optional<std::vector<std::string>> enumValues;
    std::optional<std::string>              softEnumName;
};

struct CommandFlagSchemaDto {
    std::string                             name;
    std::optional<std::string>              shortName;
    std::optional<std::string>              description;
    std::optional<std::string>              kind;
    std::optional<std::string>              typeName;
    std::optional<std::vector<std::string>> enumValues;
    std::optional<std::string>              softEnumName;
};

struct CommandOverloadMetaDto {
    std::vector<CommandParamSchemaDto> params;
    std::vector<CommandFlagSchemaDto>  flags;
    std::string                        description;
    std::string                        usage;
};

struct CommandMetaDto {
    std::string                         name;
    std::string                         pluginName;
    std::string                         qualifiedName;
    std::string                         description;
    std::vector<std::string>            aliases;
    std::vector<std::string>            scopes;
    std::string                         minRole;
    std::string                         permission;
    std::string                         prefixMode;
    std::vector<std::string>            customPrefixes;
    std::int32_t                        priority{0};
    bool                                hidden{false};
    bool                                requireMention{false};
    std::optional<bool>                 replyOnError;
    std::vector<CommandOverloadMetaDto> overloads;
    JsAny                               subcommands;
};

struct CommandOriginInputDto {
    std::optional<std::string>                     kind;
    std::optional<std::int64_t>                    senderUin;
    std::optional<std::string>                     senderUid;
    std::optional<std::string>                     senderName;
    std::optional<std::string>                     senderCard;
    std::optional<std::string>                     senderRole;
    std::optional<std::int64_t>                    groupId;
    std::optional<std::string>                     groupName;
    std::optional<std::int32_t>                    chatType;
    std::optional<std::string>                     peerUid;
    std::optional<std::int64_t>                    peerUin;
    std::optional<std::int64_t>                    selfUin;
    std::optional<std::string>                     selfUid;
    std::optional<std::string>                     msgId;
    std::optional<std::int64_t>                    msgSeq;
    std::optional<std::int64_t>                    timestamp;
    std::optional<std::string>                     sourcePlugin;
    std::optional<Nt::QuotedMessage>               quote;
    std::optional<std::vector<Nt::MessageSegment>> quotedSegments;
};

struct CommandOutputEntryDto {
    std::string                     level;
    std::string                     text;
    std::vector<Nt::MessageSegment> segments;
};

struct CommandExecutionResultDto {
    std::string                        status;
    bool                               ok{};
    std::string                        matchedCommand;
    std::string                        qualifiedName;
    std::string                        subcommandPath;
    std::string                        plainText;
    std::vector<Nt::MessageSegment>    segments;
    std::vector<CommandOutputEntryDto> entries;
    JsAny                              data;
    std::optional<std::string>         error;
    double                             durationMs{};
};

struct CommandCompletionDto {
    std::string value;
    std::string display;
    std::string description;
    std::string kind;
};

struct CommandErrorReplyConfigDto {
    bool parseError{true};
    bool permissionDenied{true};
    bool unknownCommand{false};
    bool conflict{true};
};

struct CommandConfigDto {
    std::string                chatMode{"auto"};
    std::vector<std::string>   prefixes;
    bool                       triggerOnMention{true};
    bool                       allowSelfMessages{true};
    std::vector<std::int64_t>  botAdmins;
    bool                       enableBuiltinHelp{true};
    bool                       quoteReplyInGroup{true};
    bool                       quoteReplyInPrivate{false};
    CommandErrorReplyConfigDto replyOnError;
    bool                       caseSensitive{false};
};

struct CommandOverloadInputDto {
    std::vector<CommandParamSchemaDto>               params;
    std::optional<std::vector<CommandFlagSchemaDto>> flags;
    std::optional<std::string>                       description;
    JsEventCallback                                  execute;
};

class JsCommandOutput final : public Alka::Trackable {
public:
    explicit JsCommandOutput(Command::CommandOutput* output) noexcept : mOutput(output) {}

    void               info(std::string text);
    void               success(std::string text);
    void               warn(std::string text);
    void               error(std::string text);
    void               send(SendableParam content, std::optional<std::string> level = std::nullopt);
    void               setData(const Alka::CallInfo& call, JsAny data);
    void               setQuoteReply(bool quote);
    void               clear();
    [[nodiscard]] auto plainText() const -> std::string;
    [[nodiscard]] bool hasError() const noexcept;
    [[nodiscard]] bool succeeded() const noexcept;
    [[nodiscard]] bool empty() const noexcept;

    void detach() noexcept {
        mOutput = nullptr;
    }

private:
    Command::CommandOutput* mOutput{nullptr};
};

class CommandsApi final : public Alka::Trackable {
public:
    CommandsApi(JsHost::JsRuntimeState* state, std::string ownerName) noexcept
        : mState(state), mOwnerName(std::move(ownerName)) {}

    [[nodiscard]] auto registerCommand(std::string name, std::optional<std::string> description = std::nullopt)
            -> double;
    [[nodiscard]] bool unregisterCommand(std::string nameOrQualified);
    [[nodiscard]] bool unregisterCommandById(double id);

    void               addAlias(double nodeId, std::string alias);
    void               setDescription(double nodeId, std::string description);
    void               setScopes(double nodeId, std::vector<std::string> scopes);
    void               setRole(double nodeId, std::string role);
    void               setPermission(double nodeId, std::string permission);
    void               setPrefixMode(double nodeId, std::string mode);
    void               setCustomPrefixes(double nodeId, std::vector<std::string> prefixes);
    void               setPriority(double nodeId, std::int32_t priority);
    void               setHidden(double nodeId, bool hidden);
    void               setRequireMention(double nodeId, bool requireMention);
    void               setReplyOnError(double nodeId, std::optional<bool> replyOnError);
    void               setGuard(double nodeId, JsEventCallback guardFn);
    [[nodiscard]] auto createSubcommand(double                     parentId,
                                        std::string                name,
                                        std::optional<std::string> description = std::nullopt) -> double;
    void               addOverload(double nodeId, CommandOverloadInputDto spec);
    [[nodiscard]] auto getQualifiedName(double nodeId) const -> std::string;
    [[nodiscard]] auto getMeta(const Alka::CallInfo& call, double nodeId) const -> std::optional<CommandMetaDto>;

    void registerSoftEnum(std::string name, std::optional<std::vector<std::string>> initialValues = std::nullopt);
    void setSoftEnum(std::string name, std::vector<std::string> values);
    void addSoftEnum(std::string name, std::vector<std::string> values);
    void removeSoftEnum(std::string name, std::vector<std::string> values);
    [[nodiscard]] auto getSoftEnum(std::string name) const -> std::vector<std::string>;
    [[nodiscard]] auto listSoftEnums(const Alka::CallInfo& call) const -> JsAny;

    [[nodiscard]] auto use(JsEventCallback middleware, std::optional<std::int32_t> priority = std::nullopt) -> double;
    [[nodiscard]] bool removeMiddleware(double id);

    [[nodiscard]] auto setPermissionResolver(JsEventCallback             resolver,
                                             std::optional<std::int32_t> priority = std::nullopt) -> double;
    [[nodiscard]] bool removePermissionResolver(double id);

    [[nodiscard]] auto execute(std::string line, std::optional<CommandOriginInputDto> origin = std::nullopt)
            -> Alka::Promise<CommandExecutionResultDto>;
    [[nodiscard]] auto executeSegments(std::vector<Nt::MessageSegment>      segments,
                                       std::optional<CommandOriginInputDto> origin = std::nullopt)
            -> Alka::Promise<CommandExecutionResultDto>;

    [[nodiscard]] auto complete(std::string                          line,
                                std::optional<std::uint32_t>         cursor = std::nullopt,
                                std::optional<CommandOriginInputDto> origin = std::nullopt) const
            -> std::vector<CommandCompletionDto>;

    [[nodiscard]] auto list(const Alka::CallInfo&                call,
                            std::optional<CommandOriginInputDto> filterOrigin = std::nullopt) const
            -> std::vector<CommandMetaDto>;

    [[nodiscard]] auto find(const Alka::CallInfo&                call,
                            std::string                          nameOrQualified,
                            std::optional<CommandOriginInputDto> filterOrigin = std::nullopt) const
            -> std::optional<CommandMetaDto>;

    [[nodiscard]] auto config() const -> CommandConfigDto;
    void               setConfig(CommandConfigDto cfg, std::optional<bool> persist = std::nullopt);
    [[nodiscard]] auto reloadConfig() -> CommandConfigDto;
    [[nodiscard]] auto effectiveChatMode() const -> std::string;
    [[nodiscard]] bool isChatEnabled() const;

private:
    JsHost::JsRuntimeState* mState{nullptr};
    std::string             mOwnerName;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandParamSchemaDto>
    : Record<CloverNT::Core::Bindings::CommandParamSchemaDto, "CommandParamSchema"> {
    using T                       = CloverNT::Core::Bindings::CommandParamSchemaDto;
    static constexpr auto doc     = "Schema describing a command parameter.";
    static constexpr auto members = Alka::members(Alka::prop<&T::name>(),
                                                  Alka::prop<&T::description>(),
                                                  Alka::prop<&T::kind>(),
                                                  Alka::prop<&T::typeName>(),
                                                  Alka::prop<&T::optional>(),
                                                  Alka::prop<&T::hasDefault>(),
                                                  Alka::prop<&T::defaultDisplay>(),
                                                  Alka::prop<&T::fallbackQuote>(),
                                                  Alka::prop<&T::minValue>(),
                                                  Alka::prop<&T::maxValue>(),
                                                  Alka::prop<&T::minLength>(),
                                                  Alka::prop<&T::maxLength>(),
                                                  Alka::prop<&T::pattern>(),
                                                  Alka::prop<&T::enumValues>(),
                                                  Alka::prop<&T::softEnumName>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandFlagSchemaDto>
    : Record<CloverNT::Core::Bindings::CommandFlagSchemaDto, "CommandFlagSchema"> {
    using T                       = CloverNT::Core::Bindings::CommandFlagSchemaDto;
    static constexpr auto doc     = "Schema describing an optional named flag on a command overload.";
    static constexpr auto members = Alka::members(Alka::prop<&T::name>(),
                                                  Alka::prop<&T::shortName>(),
                                                  Alka::prop<&T::description>(),
                                                  Alka::prop<&T::kind>(),
                                                  Alka::prop<&T::typeName>(),
                                                  Alka::prop<&T::enumValues>(),
                                                  Alka::prop<&T::softEnumName>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandOverloadMetaDto>
    : Record<CloverNT::Core::Bindings::CommandOverloadMetaDto, "CommandOverloadMeta"> {
    using T                       = CloverNT::Core::Bindings::CommandOverloadMetaDto;
    static constexpr auto doc     = "Metadata for a registered command overload.";
    static constexpr auto members = Alka::members(Alka::prop<&T::params>(readonly),
                                                  Alka::prop<&T::flags>(readonly),
                                                  Alka::prop<&T::description>(readonly),
                                                  Alka::prop<&T::usage>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandMetaDto>
    : Record<CloverNT::Core::Bindings::CommandMetaDto, "CommandMeta"> {
    using T                       = CloverNT::Core::Bindings::CommandMetaDto;
    static constexpr auto doc     = "Metadata for a registered command or subcommand.";
    static constexpr auto members = Alka::members(Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::pluginName>(readonly),
                                                  Alka::prop<&T::qualifiedName>(readonly),
                                                  Alka::prop<&T::description>(readonly),
                                                  Alka::prop<&T::aliases>(readonly),
                                                  Alka::prop<&T::scopes>(readonly),
                                                  Alka::prop<&T::minRole>(readonly),
                                                  Alka::prop<&T::permission>(readonly),
                                                  Alka::prop<&T::prefixMode>(readonly),
                                                  Alka::prop<&T::customPrefixes>(readonly),
                                                  Alka::prop<&T::priority>(readonly),
                                                  Alka::prop<&T::hidden>(readonly),
                                                  Alka::prop<&T::requireMention>(readonly),
                                                  Alka::prop<&T::replyOnError>(readonly),
                                                  Alka::prop<&T::overloads>(readonly),
                                                  Alka::prop<&T::subcommands>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandOriginInputDto>
    : Record<CloverNT::Core::Bindings::CommandOriginInputDto, "CommandOriginInput"> {
    using T                       = CloverNT::Core::Bindings::CommandOriginInputDto;
    static constexpr auto doc     = "Optional origin specification for programmatic or remote command execution.";
    static constexpr auto members = Alka::members(Alka::prop<&T::kind>(),
                                                  Alka::prop<&T::senderUin>(Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::senderUid>(),
                                                  Alka::prop<&T::senderName>(),
                                                  Alka::prop<&T::senderCard>(),
                                                  Alka::prop<&T::senderRole>(),
                                                  Alka::prop<&T::groupId>(Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::groupName>(),
                                                  Alka::prop<&T::chatType>(),
                                                  Alka::prop<&T::peerUid>(),
                                                  Alka::prop<&T::peerUin>(Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::selfUin>(Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::selfUid>(),
                                                  Alka::prop<&T::msgId>(),
                                                  Alka::prop<&T::msgSeq>(Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::timestamp>(Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::sourcePlugin>(),
                                                  Alka::prop<&T::quote>(),
                                                  Alka::prop<&T::quotedSegments>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandOutputEntryDto>
    : Record<CloverNT::Core::Bindings::CommandOutputEntryDto, "CommandOutputEntry"> {
    using T                       = CloverNT::Core::Bindings::CommandOutputEntryDto;
    static constexpr auto doc     = "A single output entry emitted during command execution.";
    static constexpr auto members = Alka::members(
            Alka::prop<&T::level>(readonly), Alka::prop<&T::text>(readonly), Alka::prop<&T::segments>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandExecutionResultDto>
    : Record<CloverNT::Core::Bindings::CommandExecutionResultDto, "CommandExecutionResult"> {
    using T                       = CloverNT::Core::Bindings::CommandExecutionResultDto;
    static constexpr auto doc     = "Result returned by programmatic or remote command execution.";
    static constexpr auto members = Alka::members(Alka::prop<&T::status>(readonly),
                                                  Alka::prop<&T::ok>(readonly),
                                                  Alka::prop<&T::matchedCommand>(readonly),
                                                  Alka::prop<&T::qualifiedName>(readonly),
                                                  Alka::prop<&T::subcommandPath>(readonly),
                                                  Alka::prop<&T::plainText>(readonly),
                                                  Alka::prop<&T::segments>(readonly),
                                                  Alka::prop<&T::entries>(readonly),
                                                  Alka::prop<&T::data>(readonly),
                                                  Alka::prop<&T::error>(readonly),
                                                  Alka::prop<&T::durationMs>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandCompletionDto>
    : Record<CloverNT::Core::Bindings::CommandCompletionDto, "CommandCompletion"> {
    using T                       = CloverNT::Core::Bindings::CommandCompletionDto;
    static constexpr auto doc     = "A tab-completion suggestion for a command input.";
    static constexpr auto members = Alka::members(Alka::prop<&T::value>(readonly),
                                                  Alka::prop<&T::display>(readonly),
                                                  Alka::prop<&T::description>(readonly),
                                                  Alka::prop<&T::kind>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandErrorReplyConfigDto>
    : Record<CloverNT::Core::Bindings::CommandErrorReplyConfigDto, "CommandErrorReplyConfig"> {
    using T                       = CloverNT::Core::Bindings::CommandErrorReplyConfigDto;
    static constexpr auto doc     = "Error reply toggles for chat-originated commands.";
    static constexpr auto members = Alka::members(Alka::prop<&T::parseError>(),
                                                  Alka::prop<&T::permissionDenied>(),
                                                  Alka::prop<&T::unknownCommand>(),
                                                  Alka::prop<&T::conflict>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandConfigDto>
    : Record<CloverNT::Core::Bindings::CommandConfigDto, "CommandConfig"> {
    using T                   = CloverNT::Core::Bindings::CommandConfigDto;
    static constexpr auto doc = "Global command subsystem configuration persisted in config/CloverCore/commands.json.";
    static constexpr auto members = Alka::members(Alka::prop<&T::chatMode>(),
                                                  Alka::prop<&T::prefixes>(),
                                                  Alka::prop<&T::triggerOnMention>(),
                                                  Alka::prop<&T::allowSelfMessages>(),
                                                  Alka::prop<&T::botAdmins>(Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::enableBuiltinHelp>(),
                                                  Alka::prop<&T::quoteReplyInGroup>(),
                                                  Alka::prop<&T::quoteReplyInPrivate>(),
                                                  Alka::prop<&T::replyOnError>(),
                                                  Alka::prop<&T::caseSensitive>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandOverloadInputDto>
    : Record<CloverNT::Core::Bindings::CommandOverloadInputDto, "CommandOverloadInput"> {
    using T                       = CloverNT::Core::Bindings::CommandOverloadInputDto;
    static constexpr auto doc     = "Native overload registration descriptor.";
    static constexpr auto members = Alka::members(Alka::prop<&T::params>(),
                                                  Alka::prop<&T::flags>(),
                                                  Alka::prop<&T::description>(),
                                                  Alka::prop<&T::execute>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::JsCommandOutput>
    : Class<CloverNT::Core::Bindings::JsCommandOutput, "CommandOutput"> {
    using C                        = CloverNT::Core::Bindings::JsCommandOutput;
    static constexpr auto lifetime = Lifetime::Manual;
    static constexpr auto doc      = "Unified output buffer passed to JS command handlers.";
    static constexpr auto members  = Alka::members(Alka::method<&C::info>(arg("text")),
                                                   Alka::method<&C::success>(arg("text")),
                                                   Alka::method<&C::warn>(arg("text")),
                                                   Alka::method<&C::error>(arg("text")),
                                                   Alka::method<&C::send>(arg("content"), arg("level")),
                                                   Alka::method<&C::setData>(arg("data")),
                                                   Alka::method<&C::setQuoteReply>(arg("quote")),
                                                   Alka::method<&C::clear>(),
                                                   Alka::prop<"plainText", &C::plainText>(readonly),
                                                   Alka::prop<"hasError", &C::hasError>(readonly),
                                                   Alka::prop<"succeeded", &C::succeeded>(readonly),
                                                   Alka::prop<"empty", &C::empty>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::CommandsApi>
    : Class<CloverNT::Core::Bindings::CommandsApi, "NativeCommands"> {
    using C                   = CloverNT::Core::Bindings::CommandsApi;
    static constexpr auto doc = "Low-level native command registry binding wrapped by @clovernt/sdk.";
    static constexpr auto members =
            Alka::members(Alka::method<&C::registerCommand>(arg("name"), arg("description")),
                          Alka::method<&C::unregisterCommand>(arg("nameOrQualified")),
                          Alka::method<&C::unregisterCommandById>(arg("id")),
                          Alka::method<&C::addAlias>(arg("nodeId"), arg("alias")),
                          Alka::method<&C::setDescription>(arg("nodeId"), arg("description")),
                          Alka::method<&C::setScopes>(arg("nodeId"), arg("scopes")),
                          Alka::method<&C::setRole>(arg("nodeId"), arg("role")),
                          Alka::method<&C::setPermission>(arg("nodeId"), arg("permission")),
                          Alka::method<&C::setPrefixMode>(arg("nodeId"), arg("mode")),
                          Alka::method<&C::setCustomPrefixes>(arg("nodeId"), arg("prefixes")),
                          Alka::method<&C::setPriority>(arg("nodeId"), arg("priority")),
                          Alka::method<&C::setHidden>(arg("nodeId"), arg("hidden")),
                          Alka::method<&C::setRequireMention>(arg("nodeId"), arg("requireMention")),
                          Alka::method<&C::setReplyOnError>(arg("nodeId"), arg("replyOnError")),
                          Alka::method<&C::setGuard>(arg("nodeId"), arg("guard")),
                          Alka::method<&C::createSubcommand>(arg("parentId"), arg("name"), arg("description")),
                          Alka::method<&C::addOverload>(arg("nodeId"), arg("spec")),
                          Alka::method<&C::getQualifiedName>(arg("nodeId")),
                          Alka::method<&C::getMeta>(arg("nodeId")),
                          Alka::method<&C::registerSoftEnum>(arg("name"), arg("initialValues")),
                          Alka::method<&C::setSoftEnum>(arg("name"), arg("values")),
                          Alka::method<&C::addSoftEnum>(arg("name"), arg("values")),
                          Alka::method<&C::removeSoftEnum>(arg("name"), arg("values")),
                          Alka::method<&C::getSoftEnum>(arg("name")),
                          Alka::method<&C::listSoftEnums>(),
                          Alka::method<&C::use>(arg("middleware"), arg("priority")),
                          Alka::method<&C::removeMiddleware>(arg("id")),
                          Alka::method<&C::setPermissionResolver>(arg("resolver"), arg("priority")),
                          Alka::method<&C::removePermissionResolver>(arg("id")),
                          Alka::method<&C::execute>(arg("line"), arg("origin")),
                          Alka::method<&C::executeSegments>(arg("segments"), arg("origin")),
                          Alka::method<&C::complete>(arg("line"), arg("cursor"), arg("origin")),
                          Alka::method<&C::list>(arg("filterOrigin")),
                          Alka::method<&C::find>(arg("nameOrQualified"), arg("filterOrigin")),
                          Alka::method<&C::config>(),
                          Alka::method<&C::setConfig>(arg("config"), arg("persist")),
                          Alka::method<&C::reloadConfig>(),
                          Alka::method<&C::effectiveChatMode>(),
                          Alka::method<&C::isChatEnabled>());
};
