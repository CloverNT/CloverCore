#pragma once

#include <CloverNT/API/Command/Parser.hpp>
#include <CloverNT/API/Command/Types.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/Aggregate.hpp>

#include <any>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Command {

class CommandHandle;

namespace Detail {

    struct CompiledParamBinding {
        CommandParamSchema                               schema;
        std::function<Expected<std::any>(ParseContext&)> parse;
        std::function<std::any()>                        makeDefault;
    };

    struct CompiledOverload {
        std::vector<CompiledParamBinding> params;
        std::vector<CommandFlagSchema>    flags;
        std::string                       description;
        std::function<Async::Future<>(
                CommandContext&, std::vector<std::any>&&, Utils::StringMap<Reflect::BridgeValue>&&)>
                execute;
    };

    struct DynamicOverloadSpec {
        std::vector<CommandParamSchema> params;
        std::vector<CommandFlagSchema>  flags;
        std::string                     description;
        std::function<Async::Future<>(
                CommandContext&, std::vector<Reflect::BridgeValue>, Utils::StringMap<Reflect::BridgeValue>)>
                execute;
    };

    template <class R>
    [[nodiscard]] auto NormalizeHandlerResult(R&& result) -> Async::Future<> {
        using Clean = std::remove_cvref_t<R>;
        if constexpr (std::same_as<Clean, Async::Future<>>) {
            return std::forward<R>(result);
        } else if constexpr (std::same_as<Clean, Expected<void>>) {
            if (!result) {
                return Async::Future<>::rejected(std::forward<R>(result).error());
            }
            return Async::Future<>::resolved();
        } else {
            static_assert(!std::same_as<Clean, Clean>,
                          "Command handler must return void, Expected<void>, or Async::Future<void>");
            return Async::Future<>::resolved();
        }
    }

    template <class Fn, class... Args>
    [[nodiscard]] auto InvokeNormalizedHandler(Fn& fn, CommandContext& ctx, Args&&... args) -> Async::Future<> {
        using Ret = std::invoke_result_t<Fn&, CommandContext&, Args...>;
        try {
            if constexpr (std::is_void_v<Ret>) {
                std::invoke(fn, ctx, std::forward<Args>(args)...);
                return Async::Future<>::resolved();
            } else {
                return NormalizeHandlerResult(std::invoke(fn, ctx, std::forward<Args>(args)...));
            }
        } catch (...) {
            return Async::Future<>::rejected(FromCurrentException(ErrorCategory::Command));
        }
    }

    template <class Params, class MemberT>
    [[nodiscard]] auto ResolveAggregateMemberName(MemberT Params::* member) -> std::string {
        if constexpr (Reflect::ReflectedAggregate<Params> && std::default_initializable<Params>) {
            Params      dummy{};
            const auto* targetAddr = static_cast<const void*>(&(dummy.*member));
            std::string found;
            Reflect::ForEachAggregateField(dummy, [&](const std::string_view name, const auto& field) {
                if (static_cast<const void*>(&field) == targetAddr) {
                    found = std::string(name);
                }
            });
            return found;
        } else {
            return {};
        }
    }

    template <class T>
    [[nodiscard]] auto MakeCompiledParamBinding(std::string               name,
                                                std::string               description,
                                                const ParamOptions&       opts,
                                                const bool                forceOptional,
                                                std::function<std::any()> makeDefault = {}) -> CompiledParamBinding {
        using Clean = std::remove_cvref_t<T>;
        CompiledParamBinding binding;
        binding.schema = MakeParamSchema<Clean>(std::move(name), std::move(description), opts, forceOptional);
        binding.parse  = [](ParseContext& ctx) -> Expected<std::any> {
            auto parsed = ParamParser<Clean>::parse(ctx);
            if (!parsed) {
                return Unexpected(std::move(parsed).error());
            }
            return std::any{std::move(*parsed)};
        };
        if (makeDefault) {
            binding.makeDefault = std::move(makeDefault);
        } else if constexpr (UnwrapOptional<Clean>::value) {
            binding.makeDefault = []() -> std::any { return std::any{Clean{std::nullopt}}; };
        } else if constexpr (std::default_initializable<Clean>) {
            binding.makeDefault = []() -> std::any { return std::any{Clean{}}; };
        }
        return binding;
    }

    CloverNT_API auto AddAliasToNode(CommandHandleId nodeId, std::string_view alias) -> Expected<void>;
    CloverNT_API auto SetNodeDescription(CommandHandleId nodeId, std::string_view description) -> Expected<void>;
    CloverNT_API auto SetNodeScopes(CommandHandleId nodeId, CommandScope scopes) -> Expected<void>;
    CloverNT_API auto SetNodeRole(CommandHandleId nodeId, CommandRole role) -> Expected<void>;
    CloverNT_API auto SetNodePermission(CommandHandleId nodeId, std::string_view permission) -> Expected<void>;
    CloverNT_API auto SetNodePrefixMode(CommandHandleId nodeId, CommandPrefixMode mode) -> Expected<void>;
    CloverNT_API auto SetNodeCustomPrefixes(CommandHandleId nodeId, std::vector<std::string> prefixes)
            -> Expected<void>;
    CloverNT_API auto SetNodePriority(CommandHandleId nodeId, std::int32_t priority) -> Expected<void>;
    CloverNT_API auto SetNodeHidden(CommandHandleId nodeId, bool hidden) -> Expected<void>;
    CloverNT_API auto SetNodeRequireMention(CommandHandleId nodeId, bool requireMention) -> Expected<void>;
    CloverNT_API auto SetNodeReplyOnError(CommandHandleId nodeId, std::optional<bool> replyOnError) -> Expected<void>;
    CloverNT_API auto SetNodeGuard(CommandHandleId nodeId, CommandGuardFn guard) -> Expected<void>;
    CloverNT_API auto CreateSubcommandNode(CommandHandleId  parentId,
                                           std::string_view name,
                                           std::string_view description) -> Expected<CommandHandleId>;
    CloverNT_API auto AddCompiledOverloadToNode(CommandHandleId nodeId, CompiledOverload overload) -> Expected<void>;
    CloverNT_API auto AddDynamicOverloadToNode(CommandHandleId nodeId, DynamicOverloadSpec spec) -> Expected<void>;
    CloverNT_API auto GetNodeQualifiedName(CommandHandleId nodeId) -> std::string;
    CloverNT_API auto GetNodeName(CommandHandleId nodeId) -> std::string;
    CloverNT_API auto GetNodeMeta(CommandHandleId nodeId) -> std::optional<CommandMeta>;
    CloverNT_API bool UnregisterNodeById(CommandHandleId nodeId);

} // namespace Detail

class ScopedCommand;

class CloverNT_API SoftEnumHandle final {
public:
    SoftEnumHandle() = default;
    SoftEnumHandle(std::string name, std::string ownerKey) noexcept
        : mName(std::move(name)), mOwnerKey(std::move(ownerKey)) {}

    [[nodiscard]] auto name() const noexcept -> const std::string& {
        return mName;
    }

    [[nodiscard]] bool valid() const noexcept {
        return !mName.empty();
    }

    auto               set(std::vector<std::string> values) const -> Expected<void>;
    auto               add(std::string value) const -> Expected<void>;
    auto               add(std::vector<std::string> values) const -> Expected<void>;
    auto               remove(std::string_view value) const -> Expected<void>;
    auto               remove(std::span<const std::string> values) const -> Expected<void>;
    [[nodiscard]] auto values() const -> std::vector<std::string>;

private:
    std::string mName;
    std::string mOwnerKey;
};

template <class Params>
class OverloadBuilder;

template <class... Args>
class InlineOverloadBuilder;

class CloverNT_API CommandHandle final {
public:
    CommandHandle() = default;
    explicit CommandHandle(const CommandHandleId id) noexcept : mId(id) {}

    [[nodiscard]] bool valid() const noexcept {
        return mId != kInvalidCommandHandleId;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    [[nodiscard]] auto id() const noexcept -> CommandHandleId {
        return mId;
    }

    [[nodiscard]] auto name() const -> std::string {
        return Detail::GetNodeName(mId);
    }

    [[nodiscard]] auto qualifiedName() const -> std::string {
        return Detail::GetNodeQualifiedName(mId);
    }

    [[nodiscard]] auto meta() const -> std::optional<CommandMeta> {
        return Detail::GetNodeMeta(mId);
    }

    bool unregister() const {
        return Detail::UnregisterNodeById(mId);
    }

    [[nodiscard]] auto scoped() const noexcept -> ScopedCommand;

    auto alias(const std::string_view aliasName) -> CommandHandle& {
        (void) Detail::AddAliasToNode(mId, aliasName);
        return *this;
    }

    auto aliases(const std::initializer_list<std::string_view> list) -> CommandHandle& {
        for (const auto item: list) {
            (void) Detail::AddAliasToNode(mId, item);
        }
        return *this;
    }

    auto aliases(const std::vector<std::string>& list) -> CommandHandle& {
        for (const auto& item: list) {
            (void) Detail::AddAliasToNode(mId, item);
        }
        return *this;
    }

    auto description(const std::string_view text) -> CommandHandle& {
        (void) Detail::SetNodeDescription(mId, text);
        return *this;
    }

    auto scopes(const CommandScope scopeMask) -> CommandHandle& {
        (void) Detail::SetNodeScopes(mId, scopeMask);
        return *this;
    }

    auto role(const CommandRole minRole) -> CommandHandle& {
        (void) Detail::SetNodeRole(mId, minRole);
        return *this;
    }

    auto permission(const std::string_view node) -> CommandHandle& {
        (void) Detail::SetNodePermission(mId, node);
        return *this;
    }

    auto prefixMode(const CommandPrefixMode mode) -> CommandHandle& {
        (void) Detail::SetNodePrefixMode(mId, mode);
        return *this;
    }

    auto prefixes(std::vector<std::string> custom) -> CommandHandle& {
        (void) Detail::SetNodeCustomPrefixes(mId, std::move(custom));
        return *this;
    }

    auto noPrefix() -> CommandHandle& {
        (void) Detail::SetNodePrefixMode(mId, CommandPrefixMode::None);
        return *this;
    }

    auto priority(const std::int32_t value) -> CommandHandle& {
        (void) Detail::SetNodePriority(mId, value);
        return *this;
    }

    auto hidden(const bool value = true) -> CommandHandle& {
        (void) Detail::SetNodeHidden(mId, value);
        return *this;
    }

    auto requireMention(const bool value = true) -> CommandHandle& {
        (void) Detail::SetNodeRequireMention(mId, value);
        return *this;
    }

    auto replyOnError(const bool value) -> CommandHandle& {
        (void) Detail::SetNodeReplyOnError(mId, value);
        return *this;
    }

    auto silentOnError() -> CommandHandle& {
        (void) Detail::SetNodeReplyOnError(mId, false);
        return *this;
    }

    auto guard(CommandGuardFn fn) -> CommandHandle& {
        (void) Detail::SetNodeGuard(mId, std::move(fn));
        return *this;
    }

    [[nodiscard]] auto subcommand(const std::string_view subName, const std::string_view desc = {}) -> CommandHandle {
        const auto created = Detail::CreateSubcommandNode(mId, subName, desc);
        return created ? CommandHandle{*created} : CommandHandle{};
    }

    [[nodiscard]] auto overload() -> InlineOverloadBuilder<>;

    template <class Params>
    [[nodiscard]] auto overload() -> OverloadBuilder<Params>;

    auto addDynamicOverload(Detail::DynamicOverloadSpec spec) -> Expected<void> {
        return Detail::AddDynamicOverloadToNode(mId, std::move(spec));
    }

    template <class Fn>
        requires std::invocable<Fn&, CommandContext&>
    auto execute(Fn&& fn) -> CommandHandle&;

private:
    CommandHandleId mId{kInvalidCommandHandleId};
};

template <class Params>
class OverloadBuilder final {
public:
    explicit OverloadBuilder(const CommandHandleId nodeId) noexcept : mNodeId(nodeId) {}

    template <class MemberT>
    auto required(MemberT Params::*   member,
                  std::string         name        = {},
                  std::string         description = {},
                  const ParamOptions& opts        = {}) -> OverloadBuilder& {
        return addFieldBinding(member, std::move(name), std::move(description), opts, false);
    }

    template <class MemberT>
    auto optional(MemberT Params::*   member,
                  std::string         name        = {},
                  std::string         description = {},
                  const ParamOptions& opts        = {}) -> OverloadBuilder& {
        return addFieldBinding(member, std::move(name), std::move(description), opts, true);
    }

    auto flag(std::string name, const char shortName = '\0', std::string description = {}) -> OverloadBuilder& {
        mFlags.push_back(CommandFlagSchema{
                .name        = std::move(name),
                .shortName   = shortName,
                .description = std::move(description),
                .kind        = CommandParamKind::Bool,
                .typeName    = "bool",
        });
        return *this;
    }

    template <class ValueT>
    auto flag(std::string name, const char shortName = '\0', std::string description = {}) -> OverloadBuilder& {
        const auto paramSchema = ParamParser<std::remove_cvref_t<ValueT>>::schema();
        mFlags.push_back(CommandFlagSchema{
                .name         = std::move(name),
                .shortName    = shortName,
                .description  = std::move(description),
                .kind         = paramSchema.kind,
                .typeName     = paramSchema.typeName,
                .enumValues   = paramSchema.enumValues,
                .softEnumName = paramSchema.softEnumName,
        });
        return *this;
    }

    template <class MemberT>
    auto
    flag(MemberT Params::* member, std::string name = {}, const char shortName = '\0', std::string description = {})
            -> OverloadBuilder& {
        if (name.empty()) {
            name = Detail::ResolveAggregateMemberName(member);
        }
        using Clean                   = std::remove_cvref_t<MemberT>;
        const auto        paramSchema = ParamParser<Clean>::schema();
        const std::string key         = name;
        mFlags.push_back(CommandFlagSchema{
                .name         = std::move(name),
                .shortName    = shortName,
                .description  = std::move(description),
                .kind         = paramSchema.kind,
                .typeName     = paramSchema.typeName,
                .enumValues   = paramSchema.enumValues,
                .softEnumName = paramSchema.softEnumName,
        });
        mFlagSetters.push_back([member, key](Params& out, const Utils::StringMap<Reflect::BridgeValue>& flags) {
            if (const auto it = flags.find(key); it != flags.end()) {
                if (auto converted = Reflect::FromBridge<Clean>(it->second); converted) {
                    out.*member = std::move(*converted);
                }
            }
        });
        return *this;
    }

    auto description(std::string desc) -> OverloadBuilder& {
        mDescription = std::move(desc);
        return *this;
    }

    template <class Fn>
        requires std::invocable<Fn&, CommandContext&, const Params&>
    auto execute(Fn&& fn) -> CommandHandle {
        if (mParams.empty()) {
            autoReflectFieldsIfApplicable();
        }
        Detail::CompiledOverload compiled;
        compiled.params      = std::move(mParams);
        compiled.flags       = std::move(mFlags);
        compiled.description = std::move(mDescription);
        auto setters         = std::move(mFieldSetters);
        auto flagSetters     = std::move(mFlagSetters);
        compiled.execute =
                [handler = std::forward<Fn>(fn), setters = std::move(setters), flagSetters = std::move(flagSetters)](
                        CommandContext&                          ctx,
                        std::vector<std::any>&&                  values,
                        Utils::StringMap<Reflect::BridgeValue>&& flags) mutable -> Async::Future<> {
            Params params{};
            for (std::size_t i = 0; i < setters.size() && i < values.size(); ++i) {
                if (values[i].has_value()) {
                    setters[i](params, values[i]);
                }
            }
            for (const auto& setFlag: flagSetters) {
                setFlag(params, flags);
            }
            return Detail::InvokeNormalizedHandler(handler, ctx, std::as_const(params));
        };
        (void) Detail::AddCompiledOverloadToNode(mNodeId, std::move(compiled));
        return CommandHandle{mNodeId};
    }

private:
    template <class MemberT>
    auto addFieldBinding(MemberT Params::*   member,
                         std::string         name,
                         std::string         description,
                         const ParamOptions& opts,
                         const bool          isOptional) -> OverloadBuilder& {
        if (name.empty()) {
            name = Detail::ResolveAggregateMemberName(member);
            if (name.empty()) {
                name = "arg" + std::to_string(mParams.size());
            }
        }
        using Clean  = std::remove_cvref_t<MemberT>;
        auto binding = Detail::MakeCompiledParamBinding<Clean>(
                std::move(name), std::move(description), opts, isOptional, []() -> std::any { return std::any{}; });
        if (isOptional && !Detail::UnwrapOptional<Clean>::value) {
            binding.schema.hasDefault = true;
        }
        mParams.push_back(std::move(binding));
        mFieldSetters.push_back([member](Params& out, std::any& val) {
            if (auto* ptr = std::any_cast<Clean>(&val); ptr != nullptr) {
                out.*member = std::move(*ptr);
            }
        });
        return *this;
    }

    void autoReflectFieldsIfApplicable() {
        if constexpr (Reflect::ReflectedAggregate<Params>) {
            constexpr std::size_t kArity = Reflect::aggregateArity<Params>;
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                (
                        [&] {
                            if constexpr (!Reflect::isAggregateFieldTransient<Params, Is>) {
                                using FieldT        = Reflect::AggregateFieldType<Params, Is>;
                                constexpr bool kOpt = Detail::UnwrapOptional<FieldT>::value;
                                std::string    fieldName{Reflect::aggregateFieldName<Params, Is>};
                                std::string    fieldDesc{Reflect::aggregateFieldDescription<Params, Is>};
                                auto           binding = Detail::MakeCompiledParamBinding<FieldT>(
                                        std::move(fieldName),
                                        std::move(fieldDesc),
                                        ParamOptions{},
                                        kOpt,
                                        []() -> std::any { return std::any{}; });
                                mParams.push_back(std::move(binding));
                                mFieldSetters.push_back([](Params& out, std::any& val) {
                                    if (auto* ptr = std::any_cast<FieldT>(&val); ptr != nullptr) {
                                        auto refs          = Reflect::TieAggregate(out);
                                        std::get<Is>(refs) = std::move(*ptr);
                                    }
                                });
                            }
                        }(),
                        ...);
            }(std::make_index_sequence<kArity>{});
        }
    }

    CommandHandleId                                      mNodeId{kInvalidCommandHandleId};
    std::vector<Detail::CompiledParamBinding>            mParams;
    std::vector<CommandFlagSchema>                       mFlags;
    std::string                                          mDescription;
    std::vector<std::function<void(Params&, std::any&)>> mFieldSetters;
    std::vector<std::function<void(Params&, const Utils::StringMap<Reflect::BridgeValue>&)>> mFlagSetters;
};

template <class... Args>
class InlineOverloadBuilder final {
public:
    explicit InlineOverloadBuilder(const CommandHandleId nodeId) noexcept : mNodeId(nodeId) {}

    InlineOverloadBuilder(const CommandHandleId                     nodeId,
                          std::vector<Detail::CompiledParamBinding> params,
                          std::vector<CommandFlagSchema>            flags,
                          std::string                               description)
        : mNodeId(nodeId), mParams(std::move(params)), mFlags(std::move(flags)), mDescription(std::move(description)) {}

    template <class T>
    [[nodiscard]] auto param(std::string         name,
                             std::string         description = {},
                             const ParamOptions& opts        = {}) && -> InlineOverloadBuilder<Args..., T> {
        mParams.push_back(Detail::MakeCompiledParamBinding<T>(std::move(name), std::move(description), opts, false));
        return InlineOverloadBuilder<Args..., T>{
                mNodeId, std::move(mParams), std::move(mFlags), std::move(mDescription)};
    }

    template <class T>
    [[nodiscard]] auto optionalParam(std::string         name,
                                     T                   defaultValue,
                                     std::string         description = {},
                                     const ParamOptions& opts        = {}) && -> InlineOverloadBuilder<Args..., T> {
        using Clean  = std::remove_cvref_t<T>;
        auto binding = Detail::MakeCompiledParamBinding<Clean>(
                std::move(name), std::move(description), opts, true, [def = std::move(defaultValue)]() -> std::any {
                    return std::any{def};
                });
        binding.schema.hasDefault = true;
        mParams.push_back(std::move(binding));
        return InlineOverloadBuilder<Args..., Clean>{
                mNodeId, std::move(mParams), std::move(mFlags), std::move(mDescription)};
    }

    auto flag(std::string name, const char shortName = '\0', std::string description = {}) && -> InlineOverloadBuilder {
        mFlags.push_back(CommandFlagSchema{
                .name        = std::move(name),
                .shortName   = shortName,
                .description = std::move(description),
                .kind        = CommandParamKind::Bool,
                .typeName    = "bool",
        });
        return std::move(*this);
    }

    template <class ValueT>
    auto flag(std::string name, const char shortName = '\0', std::string description = {}) && -> InlineOverloadBuilder {
        const auto paramSchema = ParamParser<std::remove_cvref_t<ValueT>>::schema();
        mFlags.push_back(CommandFlagSchema{
                .name         = std::move(name),
                .shortName    = shortName,
                .description  = std::move(description),
                .kind         = paramSchema.kind,
                .typeName     = paramSchema.typeName,
                .enumValues   = paramSchema.enumValues,
                .softEnumName = paramSchema.softEnumName,
        });
        return std::move(*this);
    }

    auto description(std::string desc) && -> InlineOverloadBuilder {
        mDescription = std::move(desc);
        return std::move(*this);
    }

    template <class Fn>
        requires std::invocable<Fn&, CommandContext&, const Args&...>
    auto execute(Fn&& fn) && -> CommandHandle {
        Detail::CompiledOverload compiled;
        compiled.params      = std::move(mParams);
        compiled.flags       = std::move(mFlags);
        compiled.description = std::move(mDescription);
        compiled.execute =
                [handler = std::forward<Fn>(fn)](CommandContext&         ctx,
                                                 std::vector<std::any>&& values,
                                                 Utils::StringMap<Reflect::BridgeValue>&&) mutable -> Async::Future<> {
            return invokeWithArgs(handler, ctx, values, std::index_sequence_for<Args...>{});
        };
        (void) Detail::AddCompiledOverloadToNode(mNodeId, std::move(compiled));
        return CommandHandle{mNodeId};
    }

private:
    template <class Fn, std::size_t... Is>
    static auto
    invokeWithArgs(Fn& handler, CommandContext& ctx, std::vector<std::any>& values, std::index_sequence<Is...>)
            -> Async::Future<> {
        return Detail::InvokeNormalizedHandler(
                handler, ctx, std::any_cast<const std::remove_cvref_t<Args>&>(values[Is])...);
    }

    CommandHandleId                           mNodeId{kInvalidCommandHandleId};
    std::vector<Detail::CompiledParamBinding> mParams;
    std::vector<CommandFlagSchema>            mFlags;
    std::string                               mDescription;
};

class ScopedCommand final {
public:
    ScopedCommand() noexcept = default;
    explicit ScopedCommand(const CommandHandle handle) noexcept : mId(handle.id()) {}
    explicit ScopedCommand(const CommandHandleId id) noexcept : mId(id) {}

    ~ScopedCommand() {
        reset();
    }

    ScopedCommand(const ScopedCommand&)            = delete;
    ScopedCommand& operator=(const ScopedCommand&) = delete;

    ScopedCommand(ScopedCommand&& other) noexcept : mId(std::exchange(other.mId, kInvalidCommandHandleId)) {}

    ScopedCommand& operator=(ScopedCommand&& other) noexcept {
        if (this != &other) {
            reset();
            mId = std::exchange(other.mId, kInvalidCommandHandleId);
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept {
        return mId != kInvalidCommandHandleId;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    [[nodiscard]] auto id() const noexcept -> CommandHandleId {
        return mId;
    }

    [[nodiscard]] auto handle() const noexcept -> CommandHandle {
        return CommandHandle{mId};
    }

    [[nodiscard]] auto release() noexcept -> CommandHandle {
        return CommandHandle{std::exchange(mId, kInvalidCommandHandleId)};
    }

    void reset() noexcept {
        if (mId != kInvalidCommandHandleId) {
            (void) Detail::UnregisterNodeById(std::exchange(mId, kInvalidCommandHandleId));
        }
    }

private:
    CommandHandleId mId{kInvalidCommandHandleId};
};

inline auto CommandHandle::scoped() const noexcept -> ScopedCommand {
    return ScopedCommand{mId};
}

inline auto CommandHandle::overload() -> InlineOverloadBuilder<> {
    return InlineOverloadBuilder{mId};
}

template <class Params>
auto CommandHandle::overload() -> OverloadBuilder<Params> {
    return OverloadBuilder<Params>{mId};
}

template <class Fn>
    requires std::invocable<Fn&, CommandContext&>
auto CommandHandle::execute(Fn&& fn) -> CommandHandle& {
    (void) overload().execute(std::forward<Fn>(fn));
    return *this;
}

} // namespace CloverNT::Command
