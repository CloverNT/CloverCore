#include <CloverNT/API/Command/CommandHandle.hpp>
#include <CloverNT/API/Command/CommandRegistry.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>
#include <CloverNT/Core/Command/Internal.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>

#include <algorithm>
#include <any>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

namespace {

    [[nodiscard]] auto RequireCommandRuntime() -> Expected<SubsystemRef<CommandRuntime>> {
        auto runtime = SubsystemManager::getInstance().requireSubsystem<CommandRuntime>();
        if (!runtime) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::NotLoaded, "command subsystem is not loaded");
        }
        return runtime;
    }

    [[nodiscard]] auto ResolveEffectiveOwner(const std::string_view explicitOwner) -> std::string {
        if (!explicitOwner.empty()) {
            return std::string(explicitOwner);
        }
        return Plugin::CurrentOwnerPluginName();
    }

    [[nodiscard]] bool IsValidIdentifier(const std::string_view name) noexcept {
        if (name.empty()) {
            return false;
        }
        for (const char ch: name) {
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ':') {
                return false;
            }
        }
        return true;
    }

    void CollectDescendantIds(const CommandRuntime::CommandNode& node, std::vector<Command::CommandHandleId>& out) {
        out.push_back(node.id);
        for (const auto& sub: node.subcommands) {
            if (sub) {
                CollectDescendantIds(*sub, out);
            }
        }
    }

} // namespace

auto CommandRuntime::registerCommand(const std::string_view name,
                                     const std::string_view description,
                                     const std::string_view ownerKey) -> Expected<Command::CommandHandleId> {
    if (!IsValidIdentifier(name)) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::InvalidArgument,
                          "invalid command name '" + std::string(name) + "' (cannot be empty or contain spaces/':')");
    }

    const std::string effectiveOwner = ResolveEffectiveOwner(ownerKey);
    const std::string logicalPlugin{Plugin::Detail::LogicalNameOf(effectiveOwner)};
    const std::string pluginName    = logicalPlugin.empty() ? "CloverCore" : logicalPlugin;
    const std::string qualifiedName = pluginName + ":" + std::string(name);

    std::unique_lock lock(mMutex);
    const bool       caseSensitive = mConfig.caseSensitive;
    for (const auto& existing: mRootCommands) {
        if (CommandInternal::NamesEqual(existing->qualifiedName, qualifiedName, caseSensitive)) {
            return Unexpected(ErrorCategory::Command,
                              CommonErrorCode::AlreadyExists,
                              "command already registered: " + qualifiedName);
        }
    }

    auto node           = std::make_shared<CommandNode>();
    node->id            = mNextId.fetch_add(1, std::memory_order_relaxed);
    node->name          = std::string(name);
    node->pluginName    = pluginName;
    node->ownerKey      = effectiveOwner;
    node->qualifiedName = qualifiedName;
    node->description   = std::string(description);
    node->activity      = Plugin::AcquirePluginActivity(effectiveOwner);

    const auto id = node->id;
    mNodesById.emplace(id, node);
    mRootCommands.push_back(std::move(node));
    return id;
}

bool CommandRuntime::unregisterCommand(const std::string_view nameOrQualified, const std::string_view ownerKey) {
    if (nameOrQualified.empty()) {
        return false;
    }
    const std::string effectiveOwner = ownerKey.empty() ? std::string{} : std::string(ownerKey);
    const std::string logicalFilter =
            effectiveOwner.empty() ? std::string{} : std::string(Plugin::Detail::LogicalNameOf(effectiveOwner));

    std::unique_lock lock(mMutex);
    const bool       caseSensitive = mConfig.caseSensitive;
    const bool       hasColon      = nameOrQualified.find(':') != std::string_view::npos;

    for (auto it = mRootCommands.begin(); it != mRootCommands.end(); ++it) {
        const auto& node = *it;
        if (!effectiveOwner.empty() && !CommandInternal::OwnerMatches(node->ownerKey, effectiveOwner) &&
            !CommandInternal::NamesEqual(node->pluginName, logicalFilter, caseSensitive)) {
            continue;
        }
        const bool match = hasColon ? CommandInternal::NamesEqual(node->qualifiedName, nameOrQualified, caseSensitive)
                                    : CommandInternal::NamesEqual(node->name, nameOrQualified, caseSensitive);
        if (match) {
            std::vector<Command::CommandHandleId> doomedIds;
            CollectDescendantIds(*node, doomedIds);
            mRootCommands.erase(it);
            for (const auto id: doomedIds) {
                mNodesById.erase(id);
            }
            return true;
        }
    }
    return false;
}

bool CommandRuntime::unregisterCommandById(const Command::CommandHandleId id) {
    if (id == Command::kInvalidCommandHandleId) {
        return false;
    }
    std::unique_lock lock(mMutex);
    const auto       nodeIt = mNodesById.find(id);
    if (nodeIt == mNodesById.end()) {
        return false;
    }
    const auto                            node = nodeIt->second;
    std::vector<Command::CommandHandleId> doomedIds;
    CollectDescendantIds(*node, doomedIds);

    if (node->parentId == Command::kInvalidCommandHandleId) {
        std::erase_if(mRootCommands, [id](const auto& ptr) { return ptr && ptr->id == id; });
    } else if (const auto parentIt = mNodesById.find(node->parentId);
               parentIt != mNodesById.end() && parentIt->second) {
        std::erase_if(parentIt->second->subcommands, [id](const auto& ptr) { return ptr && ptr->id == id; });
    }
    for (const auto doomedId: doomedIds) {
        mNodesById.erase(doomedId);
    }
    return true;
}

auto CommandRuntime::addAlias(const Command::CommandHandleId nodeId, const std::string_view alias) -> Expected<void> {
    if (!IsValidIdentifier(alias)) {
        return Unexpected(
                ErrorCategory::Command, CommonErrorCode::InvalidArgument, "invalid alias: " + std::string(alias));
    }
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    auto&      node          = *it->second;
    const bool caseSensitive = mConfig.caseSensitive;
    if (CommandInternal::NamesEqual(node.name, alias, caseSensitive)) {
        return {};
    }
    for (const auto& existing: node.aliases) {
        if (CommandInternal::NamesEqual(existing, alias, caseSensitive)) {
            return {};
        }
    }
    node.aliases.emplace_back(alias);
    return {};
}

auto CommandRuntime::setDescription(const Command::CommandHandleId nodeId, const std::string_view description)
        -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->description = std::string(description);
    return {};
}

auto CommandRuntime::setScopes(const Command::CommandHandleId nodeId, const Command::CommandScope scopes)
        -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->scopes = scopes;
    return {};
}

auto CommandRuntime::setRole(const Command::CommandHandleId nodeId, const Command::CommandRole role) -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->minRole = role;
    return {};
}

auto CommandRuntime::setPermission(const Command::CommandHandleId nodeId, const std::string_view permission)
        -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->permission = std::string(permission);
    return {};
}

auto CommandRuntime::setPrefixMode(const Command::CommandHandleId nodeId, const Command::CommandPrefixMode mode)
        -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->prefixMode = mode;
    return {};
}

auto CommandRuntime::setCustomPrefixes(const Command::CommandHandleId nodeId, std::vector<std::string> prefixes)
        -> Expected<void> {
    std::erase_if(prefixes, [](const std::string& p) { return p.empty(); });
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->customPrefixes = std::move(prefixes);
    it->second->prefixMode =
            it->second->customPrefixes.empty() ? Command::CommandPrefixMode::None : Command::CommandPrefixMode::Custom;
    return {};
}

auto CommandRuntime::setPriority(const Command::CommandHandleId nodeId, const std::int32_t priority) -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->priority = priority;
    return {};
}

auto CommandRuntime::setHidden(const Command::CommandHandleId nodeId, const bool hidden) -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->hidden = hidden;
    return {};
}

auto CommandRuntime::setRequireMention(const Command::CommandHandleId nodeId, const bool requireMention)
        -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->requireMention = requireMention;
    return {};
}

auto CommandRuntime::setReplyOnError(const Command::CommandHandleId nodeId, const std::optional<bool> replyOnError)
        -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->replyOnError = replyOnError;
    return {};
}

auto CommandRuntime::setGuard(const Command::CommandHandleId nodeId, Command::CommandGuardFn guard) -> Expected<void> {
    if (!guard) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "guard callback cannot be empty");
    }
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->guards.push_back(std::move(guard));
    return {};
}

auto CommandRuntime::createSubcommand(const Command::CommandHandleId parentId,
                                      const std::string_view         name,
                                      const std::string_view description) -> Expected<Command::CommandHandleId> {
    if (!IsValidIdentifier(name)) {
        return Unexpected(ErrorCategory::Command,
                          CommonErrorCode::InvalidArgument,
                          "invalid subcommand name: " + std::string(name));
    }
    std::unique_lock lock(mMutex);
    const auto       parentIt = mNodesById.find(parentId);
    if (parentIt == mNodesById.end() || !parentIt->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "parent command handle not found");
    }
    auto&      parent        = *parentIt->second;
    const bool caseSensitive = mConfig.caseSensitive;
    for (const auto& existing: parent.subcommands) {
        if (CommandInternal::NamesEqual(existing->name, name, caseSensitive)) {
            return existing->id;
        }
    }

    auto sub            = std::make_shared<CommandNode>();
    sub->id             = mNextId.fetch_add(1, std::memory_order_relaxed);
    sub->parentId       = parent.id;
    sub->name           = std::string(name);
    sub->pluginName     = parent.pluginName;
    sub->ownerKey       = parent.ownerKey;
    sub->qualifiedName  = parent.qualifiedName + " " + std::string(name);
    sub->description    = std::string(description);
    sub->scopes         = parent.scopes;
    sub->minRole        = parent.minRole;
    sub->permission     = parent.permission;
    sub->hidden         = parent.hidden;
    sub->requireMention = parent.requireMention;
    sub->replyOnError   = parent.replyOnError;
    sub->guards         = parent.guards;
    sub->activity       = parent.activity;

    const auto id = sub->id;
    mNodesById.emplace(id, sub);
    parent.subcommands.push_back(std::move(sub));
    return id;
}

auto CommandRuntime::addCompiledOverload(const Command::CommandHandleId    nodeId,
                                         Command::Detail::CompiledOverload overload) -> Expected<void> {
    if (!overload.execute) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "overload handler cannot be empty");
    }
    std::unique_lock lock(mMutex);
    const auto       it = mNodesById.find(nodeId);
    if (it == mNodesById.end() || !it->second) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::NotFound, "command handle not found");
    }
    it->second->overloads.push_back(std::move(overload));
    return {};
}

auto CommandRuntime::addDynamicOverload(const Command::CommandHandleId       nodeId,
                                        Command::Detail::DynamicOverloadSpec spec) -> Expected<void> {
    if (!spec.execute) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "overload handler cannot be empty");
    }
    Command::Detail::CompiledOverload compiled;
    compiled.flags       = std::move(spec.flags);
    compiled.description = std::move(spec.description);
    compiled.params.reserve(spec.params.size());
    for (auto& schema: spec.params) {
        Command::Detail::CompiledParamBinding binding;
        binding.schema = std::move(schema);
        binding.parse  = [](Command::ParseContext& ctx) -> Expected<std::any> {
            auto parsed = Command::ParseDynamicParam(ctx);
            if (!parsed) {
                return Unexpected(std::move(parsed).error());
            }
            return std::any{std::move(*parsed)};
        };
        binding.makeDefault = []() -> std::any { return std::any{Reflect::BridgeValue{nullptr}}; };
        compiled.params.push_back(std::move(binding));
    }
    compiled.execute = [handler = std::move(spec.execute)](
                               Command::CommandContext&                 ctx,
                               std::vector<std::any>&&                  values,
                               Utils::StringMap<Reflect::BridgeValue>&& flags) mutable -> Async::Future<> {
        std::vector<Reflect::BridgeValue> bridgeArgs;
        bridgeArgs.reserve(values.size());
        for (auto& val: values) {
            if (auto* bv = std::any_cast<Reflect::BridgeValue>(&val); bv != nullptr) {
                bridgeArgs.push_back(std::move(*bv));
            } else {
                bridgeArgs.emplace_back(nullptr);
            }
        }
        return handler(ctx, std::move(bridgeArgs), std::move(flags));
    };
    return addCompiledOverload(nodeId, std::move(compiled));
}

auto CommandRuntime::getNodeQualifiedName(const Command::CommandHandleId nodeId) const -> std::string {
    std::shared_lock lock(mMutex);
    if (const auto it = mNodesById.find(nodeId); it != mNodesById.end() && it->second) {
        return it->second->qualifiedName;
    }
    return {};
}

auto CommandRuntime::getNodeName(const Command::CommandHandleId nodeId) const -> std::string {
    std::shared_lock lock(mMutex);
    if (const auto it = mNodesById.find(nodeId); it != mNodesById.end() && it->second) {
        return it->second->name;
    }
    return {};
}

auto CommandRuntime::getNodeMeta(const Command::CommandHandleId nodeId) const -> std::optional<Command::CommandMeta> {
    std::shared_lock lock(mMutex);
    if (const auto it = mNodesById.find(nodeId); it != mNodesById.end() && it->second) {
        return buildNodeMetaLocked(*it->second);
    }
    return std::nullopt;
}

auto CommandRuntime::registerSoftEnum(const std::string_view   name,
                                      std::vector<std::string> initialValues,
                                      const std::string_view   ownerKey) -> Expected<void> {
    if (name.empty()) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "soft enum name cannot be empty");
    }
    const std::string effectiveOwner = ResolveEffectiveOwner(ownerKey);
    std::unique_lock  lock(mMutex);
    auto&             entry = mSoftEnums[std::string(name)];
    entry.name              = std::string(name);
    if (entry.ownerKey.empty()) {
        entry.ownerKey = effectiveOwner;
    }
    entry.values = std::move(initialValues);
    std::ranges::sort(entry.values);
    entry.values.erase(std::ranges::unique(entry.values).begin(), entry.values.end());
    return {};
}

auto CommandRuntime::setSoftEnumValues(const std::string_view name, std::vector<std::string> values) -> Expected<void> {
    if (name.empty()) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "soft enum name cannot be empty");
    }
    std::unique_lock lock(mMutex);
    auto             it = mSoftEnums.find(name);
    if (it == mSoftEnums.end()) {
        auto& entry    = mSoftEnums[std::string(name)];
        entry.name     = std::string(name);
        entry.ownerKey = ResolveEffectiveOwner({});
        it             = mSoftEnums.find(name);
    }
    it->second.values = std::move(values);
    std::ranges::sort(it->second.values);
    it->second.values.erase(std::ranges::unique(it->second.values).begin(), it->second.values.end());
    return {};
}

auto CommandRuntime::addSoftEnumValues(const std::string_view name, std::vector<std::string> values) -> Expected<void> {
    if (name.empty()) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "soft enum name cannot be empty");
    }
    std::unique_lock lock(mMutex);
    auto             it = mSoftEnums.find(name);
    if (it == mSoftEnums.end()) {
        auto& entry    = mSoftEnums[std::string(name)];
        entry.name     = std::string(name);
        entry.ownerKey = ResolveEffectiveOwner({});
        it             = mSoftEnums.find(name);
    }
    for (auto& v: values) {
        if (!v.empty()) {
            it->second.values.push_back(std::move(v));
        }
    }
    std::ranges::sort(it->second.values);
    it->second.values.erase(std::ranges::unique(it->second.values).begin(), it->second.values.end());
    return {};
}

auto CommandRuntime::removeSoftEnumValues(const std::string_view name, const std::span<const std::string> values)
        -> Expected<void> {
    std::unique_lock lock(mMutex);
    const auto       it = mSoftEnums.find(name);
    if (it == mSoftEnums.end()) {
        return {};
    }
    std::erase_if(it->second.values, [&](const std::string& item) {
        return std::ranges::any_of(values, [&](const std::string& target) { return item == target; });
    });
    return {};
}

auto CommandRuntime::getSoftEnumValues(const std::string_view name) const -> std::vector<std::string> {
    std::shared_lock lock(mMutex);
    if (const auto it = mSoftEnums.find(name); it != mSoftEnums.end()) {
        return it->second.values;
    }
    return {};
}

auto CommandRuntime::listSoftEnums() const -> Utils::StringMap<std::vector<std::string>> {
    std::shared_lock                           lock(mMutex);
    Utils::StringMap<std::vector<std::string>> out;
    out.reserve(mSoftEnums.size());
    for (const auto& [name, entry]: mSoftEnums) {
        out.emplace(name, entry.values);
    }
    return out;
}

auto CommandRuntime::addMiddleware(const std::int32_t           priority,
                                   Command::CommandMiddlewareFn middleware,
                                   const std::string_view       ownerKey) -> Expected<Command::CommandHandleId> {
    if (!middleware) {
        return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidArgument, "middleware cannot be empty");
    }
    const std::string effectiveOwner = ResolveEffectiveOwner(ownerKey);
    std::unique_lock  lock(mMutex);
    const auto        id = mNextId.fetch_add(1, std::memory_order_relaxed);
    mMiddlewares.push_back(MiddlewareEntry{
            .id       = id,
            .priority = priority,
            .ownerKey = effectiveOwner,
            .activity = Plugin::AcquirePluginActivity(effectiveOwner),
            .fn       = std::move(middleware),
    });
    std::ranges::stable_sort(mMiddlewares, [](const MiddlewareEntry& a, const MiddlewareEntry& b) {
        if (a.priority != b.priority) {
            return a.priority > b.priority;
        }
        return a.id < b.id;
    });
    return id;
}

bool CommandRuntime::removeMiddleware(const Command::CommandHandleId id) {
    std::unique_lock lock(mMutex);
    return std::erase_if(mMiddlewares, [id](const MiddlewareEntry& e) { return e.id == id; }) > 0;
}

auto CommandRuntime::addPermissionResolver(const std::int32_t                   priority,
                                           Command::CommandPermissionResolverFn resolver,
                                           const std::string_view ownerKey) -> Expected<Command::CommandHandleId> {
    if (!resolver) {
        return Unexpected(
                ErrorCategory::Command, CommonErrorCode::InvalidArgument, "permission resolver cannot be empty");
    }
    const std::string effectiveOwner = ResolveEffectiveOwner(ownerKey);
    std::unique_lock  lock(mMutex);
    const auto        id = mNextId.fetch_add(1, std::memory_order_relaxed);
    mPermissionResolvers.push_back(PermissionResolverEntry{
            .id       = id,
            .priority = priority,
            .ownerKey = effectiveOwner,
            .activity = Plugin::AcquirePluginActivity(effectiveOwner),
            .fn       = std::move(resolver),
    });
    std::ranges::stable_sort(mPermissionResolvers,
                             [](const PermissionResolverEntry& a, const PermissionResolverEntry& b) {
                                 if (a.priority != b.priority) {
                                     return a.priority > b.priority;
                                 }
                                 return a.id < b.id;
                             });
    return id;
}

bool CommandRuntime::removePermissionResolver(const Command::CommandHandleId id) {
    std::unique_lock lock(mMutex);
    return std::erase_if(mPermissionResolvers, [id](const PermissionResolverEntry& e) { return e.id == id; }) > 0;
}

auto CommandRuntime::buildNodeMetaLocked(const CommandNode& node) const -> Command::CommandMeta {
    Command::CommandMeta meta;
    meta.name           = node.name;
    meta.pluginName     = node.pluginName;
    meta.ownerKey       = node.ownerKey;
    meta.qualifiedName  = node.qualifiedName;
    meta.description    = node.description;
    meta.aliases        = node.aliases;
    meta.scopes         = node.scopes;
    meta.minRole        = node.minRole;
    meta.permission     = node.permission;
    meta.prefixMode     = node.prefixMode;
    meta.customPrefixes = node.customPrefixes;
    meta.priority       = node.priority;
    meta.hidden         = node.hidden;
    meta.requireMention = node.requireMention;
    meta.replyOnError   = node.replyOnError;

    meta.overloads.reserve(node.overloads.size());
    for (const auto& ov: node.overloads) {
        Command::CommandOverloadMeta ovMeta;
        ovMeta.params.reserve(ov.params.size());
        for (const auto& binding: ov.params) {
            ovMeta.params.push_back(binding.schema);
        }
        ovMeta.flags       = ov.flags;
        ovMeta.description = ov.description;
        ovMeta.usage       = CommandInternal::FormatOverloadUsage(ovMeta.params, ovMeta.flags);
        meta.overloads.push_back(std::move(ovMeta));
    }

    meta.subcommands.reserve(node.subcommands.size());
    for (const auto& sub: node.subcommands) {
        if (sub) {
            meta.subcommands.push_back(buildNodeMetaLocked(*sub));
        }
    }
    return meta;
}

auto CommandRuntime::list(const std::optional<Command::CommandOrigin>& filterForOrigin) const
        -> std::vector<Command::CommandMeta> {
    std::vector<std::shared_ptr<CommandNode>> roots;
    Command::CommandConfig                    cfg;
    {
        std::shared_lock lock(mMutex);
        roots = mRootCommands;
        cfg   = mConfig;
    }

    std::vector<Command::CommandMeta> out;
    for (const auto& root: roots) {
        if (!root) {
            continue;
        }
        if (filterForOrigin.has_value()) {
            if (!checkOriginAccess(*root, *filterForOrigin, cfg, true, false)) {
                continue;
            }
        }
        std::shared_lock lock(mMutex);
        auto             meta = buildNodeMetaLocked(*root);
        if (filterForOrigin.has_value()) {
            // Filter inaccessible subcommands recursively.
            std::function<void(Command::CommandMeta&, const CommandNode&)> filterSubs = [&](Command::CommandMeta& m,
                                                                                            const CommandNode&    n) {
                std::vector<Command::CommandMeta> filtered;
                for (std::size_t i = 0; i < n.subcommands.size() && i < m.subcommands.size(); ++i) {
                    const auto& subNode = n.subcommands[i];
                    if (!subNode) {
                        continue;
                    }
                    if (checkOriginAccess(*subNode, *filterForOrigin, cfg, true, false)) {
                        auto subMeta = m.subcommands[i];
                        filterSubs(subMeta, *subNode);
                        filtered.push_back(std::move(subMeta));
                    }
                }
                m.subcommands = std::move(filtered);
            };
            lock.unlock();
            filterSubs(meta, *root);
        }
        out.push_back(std::move(meta));
    }
    std::ranges::sort(out, [](const Command::CommandMeta& a, const Command::CommandMeta& b) {
        if (a.name != b.name) {
            return a.name < b.name;
        }
        return a.qualifiedName < b.qualifiedName;
    });
    return out;
}

auto CommandRuntime::find(const std::string_view                       nameOrQualified,
                          const std::optional<Command::CommandOrigin>& filterForOrigin) const
        -> std::optional<Command::CommandMeta> {
    if (filterForOrigin.has_value()) {
        return findCommandNodeForHelp(nameOrQualified, *filterForOrigin);
    }
    std::shared_lock             lock(mMutex);
    const bool                   hasColon = nameOrQualified.find(':') != std::string_view::npos;
    std::shared_ptr<CommandNode> best;
    for (const auto& root: mRootCommands) {
        if (!root) {
            continue;
        }
        bool match;
        if (hasColon) {
            match = CommandInternal::NamesEqual(root->qualifiedName, nameOrQualified, mConfig.caseSensitive);
        } else {
            match = CommandInternal::NamesEqual(root->name, nameOrQualified, mConfig.caseSensitive);
            if (!match) {
                for (const auto& al: root->aliases) {
                    if (CommandInternal::NamesEqual(al, nameOrQualified, mConfig.caseSensitive)) {
                        match = true;
                        break;
                    }
                }
            }
        }
        if (match && (!best || root->priority > best->priority)) {
            best = root;
        }
    }
    if (!best) {
        return std::nullopt;
    }
    return buildNodeMetaLocked(*best);
}

auto CommandRuntime::findCommandNodeForHelp(const std::string_view        nameOrQualified,
                                            const Command::CommandOrigin& origin) const
        -> std::optional<Command::CommandMeta> {
    std::vector<std::shared_ptr<CommandNode>> roots;
    Command::CommandConfig                    cfg;
    {
        std::shared_lock lock(mMutex);
        roots = mRootCommands;
        cfg   = mConfig;
    }
    const bool hasColon = nameOrQualified.find(':') != std::string_view::npos;

    std::shared_ptr<CommandNode> best;
    for (const auto& root: roots) {
        if (!root) {
            continue;
        }
        bool match;
        if (hasColon) {
            match = CommandInternal::NamesEqual(root->qualifiedName, nameOrQualified, cfg.caseSensitive);
        } else {
            match = CommandInternal::NamesEqual(root->name, nameOrQualified, cfg.caseSensitive);
            if (!match) {
                for (const auto& al: root->aliases) {
                    if (CommandInternal::NamesEqual(al, nameOrQualified, cfg.caseSensitive)) {
                        match = true;
                        break;
                    }
                }
            }
        }
        if (!match) {
            continue;
        }
        if (!checkOriginAccess(*root, origin, cfg, true, false)) {
            continue;
        }
        if (!best || root->priority > best->priority) {
            best = root;
        }
    }
    if (!best) {
        return std::nullopt;
    }
    std::shared_lock lock(mMutex);
    return buildNodeMetaLocked(*best);
}

auto CommandRuntime::complete(const std::string_view           line,
                              const std::optional<std::size_t> cursor,
                              const Command::CommandOrigin& origin) const -> std::vector<Command::CommandCompletion> {
    const std::string_view prefixSlice = cursor.has_value() && *cursor < line.size() ? line.substr(0, *cursor) : line;

    Command::CommandConfig                     cfg;
    std::vector<std::shared_ptr<CommandNode>>  roots;
    Utils::StringMap<std::vector<std::string>> softEnums;
    {
        std::shared_lock lock(mMutex);
        cfg   = mConfig;
        roots = mRootCommands;
        for (const auto& [k, e]: mSoftEnums) {
            softEnums.emplace(k, e.values);
        }
    }

    std::string working{CommandInternal::TrimLeadingWhitespace(prefixSlice)};

    // Strip leading configured global or custom prefix if present.
    std::vector<std::string> sortedPrefixes = cfg.prefixes;
    for (const auto& root: roots) {
        if (root && root->prefixMode == Command::CommandPrefixMode::Custom) {
            for (const auto& cp: root->customPrefixes) {
                if (!cp.empty()) {
                    sortedPrefixes.push_back(cp);
                }
            }
        }
    }
    std::ranges::sort(sortedPrefixes, [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    for (const auto& p: sortedPrefixes) {
        if (!p.empty() && working.starts_with(p)) {
            working.erase(0, p.size());
            break;
        }
    }

    const bool               trailingSpace = CommandInternal::HasTrailingWhitespace(working);
    auto                     tokenized     = Command::TokenizeText(working);
    std::vector<std::string> parts;
    if (tokenized) {
        for (const auto& tok: *tokenized) {
            parts.push_back(tok.text);
        }
    } else {
        // Fallback simple whitespace split for partially-quoted input.
        std::size_t i = 0;
        while (i < working.size()) {
            if (const auto ws = CommandInternal::MatchWhitespaceLen(working, i); ws > 0) {
                i += ws;
                continue;
            }
            const std::size_t start = i;
            while (i < working.size() && CommandInternal::MatchWhitespaceLen(working, i) == 0u) {
                ++i;
            }
            if (i > start) {
                parts.emplace_back(working.substr(start, i - start));
            }
        }
    }

    std::vector<Command::CommandCompletion> results;
    auto matchesPrefix = [&](const std::string_view cand, const std::string_view needle) {
        if (needle.empty()) {
            return true;
        }
        if (cfg.caseSensitive) {
            return cand.starts_with(needle);
        }
        return Utils::AsciiLower(cand).starts_with(Utils::AsciiLower(needle));
    };

    // Completing root command name.
    if (parts.empty() || (parts.size() == 1u && !trailingSpace)) {
        const std::string_view needle = parts.empty() ? std::string_view{} : std::string_view{parts[0]};
        std::set<std::string>  seen;
        for (const auto& root: roots) {
            if (!root || root->hidden) {
                continue;
            }
            if (!checkOriginAccess(*root, origin, cfg, true, false)) {
                continue;
            }
            if (needle.find(':') != std::string_view::npos) {
                if (matchesPrefix(root->qualifiedName, needle) && seen.insert(root->qualifiedName).second) {
                    results.push_back(Command::CommandCompletion{
                            .value       = root->qualifiedName,
                            .display     = root->qualifiedName,
                            .description = root->description,
                            .kind        = "command",
                    });
                }
            } else {
                if (matchesPrefix(root->name, needle) && seen.insert(root->name).second) {
                    results.push_back(Command::CommandCompletion{
                            .value       = root->name,
                            .display     = root->name,
                            .description = root->description,
                            .kind        = "command",
                    });
                }
                for (const auto& al: root->aliases) {
                    if (matchesPrefix(al, needle) && seen.insert(al).second) {
                        results.push_back(Command::CommandCompletion{
                                .value       = al,
                                .display     = al,
                                .description = root->description,
                                .kind        = "command",
                        });
                    }
                }
            }
        }
        std::ranges::sort(results, [](const auto& a, const auto& b) { return a.value < b.value; });
        return results;
    }

    // Resolve matched root command.
    std::shared_ptr<CommandNode> current;
    const std::string_view       cmdTok   = parts[0];
    const bool                   hasColon = cmdTok.find(':') != std::string_view::npos;
    for (const auto& root: roots) {
        if (!root) {
            continue;
        }
        bool match = false;
        if (hasColon) {
            match = CommandInternal::NamesEqual(root->qualifiedName, cmdTok, cfg.caseSensitive);
        } else {
            match = CommandInternal::NamesEqual(root->name, cmdTok, cfg.caseSensitive);
            if (!match) {
                for (const auto& al: root->aliases) {
                    if (CommandInternal::NamesEqual(al, cmdTok, cfg.caseSensitive)) {
                        match = true;
                        break;
                    }
                }
            }
        }
        if (match && checkOriginAccess(*root, origin, cfg, true, false)) {
            if (!current || root->priority > current->priority) {
                current = root;
            }
        }
    }
    if (!current) {
        return results;
    }

    const std::size_t completeIndex = trailingSpace ? parts.size() : parts.size() - 1u;
    std::size_t       pos           = 1u;
    while (pos < completeIndex && current) {
        std::shared_ptr<CommandNode> nextSub;
        for (const auto& sub: current->subcommands) {
            if (!sub) {
                continue;
            }
            bool match = CommandInternal::NamesEqual(sub->name, parts[pos], cfg.caseSensitive);
            if (!match) {
                for (const auto& al: sub->aliases) {
                    if (CommandInternal::NamesEqual(al, parts[pos], cfg.caseSensitive)) {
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
        if (!nextSub) {
            break;
        }
        current = std::move(nextSub);
        ++pos;
    }

    const std::string_view partial = trailingSpace ? std::string_view{} : std::string_view{parts.back()};
    std::set<std::string>  seen;

    // 1. Subcommand completions at current level if no positional args yet.
    if (pos == completeIndex) {
        for (const auto& sub: current->subcommands) {
            if (!sub || sub->hidden) {
                continue;
            }
            if (!checkOriginAccess(*sub, origin, cfg, true, false)) {
                continue;
            }
            if (matchesPrefix(sub->name, partial) && seen.insert(sub->name).second) {
                results.push_back(Command::CommandCompletion{
                        .value       = sub->name,
                        .display     = sub->name,
                        .description = sub->description,
                        .kind        = "subcommand",
                });
            }
        }
    }

    // 2. Flag completions if partial starts with '-'.
    if (partial.starts_with("-")) {
        for (const auto& ov: current->overloads) {
            for (const auto& flag: ov.flags) {
                const std::string longFlag = "--" + flag.name;
                if (matchesPrefix(longFlag, partial) && seen.insert(longFlag).second) {
                    results.push_back(Command::CommandCompletion{
                            .value       = longFlag,
                            .display     = longFlag,
                            .description = flag.description,
                            .kind        = "flag",
                    });
                }
                if (flag.shortName != '\0') {
                    std::string shortFlag = "-";
                    shortFlag.push_back(flag.shortName);
                    if (matchesPrefix(shortFlag, partial) && seen.insert(shortFlag).second) {
                        results.push_back(Command::CommandCompletion{
                                .value       = shortFlag,
                                .display     = shortFlag,
                                .description = flag.description,
                                .kind        = "flag",
                        });
                    }
                }
            }
        }
    } else {
        for (const auto& ov: current->overloads) {
            std::size_t argIndex  = 0u;
            bool        stopFlags = false;
            for (std::size_t k = pos; k < completeIndex; ++k) {
                const std::string_view tok = parts[k];
                if (!stopFlags && !ov.flags.empty()) {
                    if (tok == "--") {
                        stopFlags = true;
                        continue;
                    }
                    if (tok.starts_with("--") && tok.size() > 2u) {
                        const auto             body = tok.substr(2u);
                        const auto             eq   = body.find('=');
                        const std::string_view name = eq == std::string_view::npos ? body : body.substr(0u, eq);
                        const Command::CommandFlagSchema* matchedFlag = nullptr;
                        for (const auto& f: ov.flags) {
                            if (f.name == name) {
                                matchedFlag = &f;
                                break;
                            }
                        }
                        if (matchedFlag != nullptr) {
                            if (matchedFlag->kind != Command::CommandParamKind::Bool && eq == std::string_view::npos &&
                                k + 1u < completeIndex) {
                                ++k;
                            }
                            continue;
                        }
                    } else if (tok.size() == 2u && tok[0] == '-' && tok[1] != '-') {
                        const Command::CommandFlagSchema* matchedFlag = nullptr;
                        for (const auto& f: ov.flags) {
                            if (f.shortName == tok[1]) {
                                matchedFlag = &f;
                                break;
                            }
                        }
                        if (matchedFlag != nullptr) {
                            if (matchedFlag->kind != Command::CommandParamKind::Bool && k + 1u < completeIndex) {
                                ++k;
                            }
                            continue;
                        }
                    }
                }
                ++argIndex;
            }
            if (argIndex >= ov.params.size()) {
                continue;
            }
            if (const auto& schema = ov.params[argIndex].schema; schema.kind == Command::CommandParamKind::Enum) {
                for (const auto& ev: schema.enumValues) {
                    if (matchesPrefix(ev, partial) && seen.insert(ev).second) {
                        results.push_back(Command::CommandCompletion{
                                .value       = ev,
                                .display     = ev,
                                .description = schema.description,
                                .kind        = "enum",
                        });
                    }
                }
            } else if (schema.kind == Command::CommandParamKind::SoftEnum) {
                if (const auto seIt = softEnums.find(schema.softEnumName); seIt != softEnums.end()) {
                    for (const auto& sv: seIt->second) {
                        if (matchesPrefix(sv, partial) && seen.insert(sv).second) {
                            results.push_back(Command::CommandCompletion{
                                    .value       = sv,
                                    .display     = sv,
                                    .description = schema.description,
                                    .kind        = "softEnum",
                            });
                        }
                    }
                }
            } else if (schema.kind == Command::CommandParamKind::Bool) {
                for (const std::string_view bv: {"true", "false"}) {
                    if (matchesPrefix(bv, partial) && seen.insert(std::string(bv)).second) {
                        results.push_back(Command::CommandCompletion{
                                .value       = std::string(bv),
                                .display     = std::string(bv),
                                .description = schema.description,
                                .kind        = "enum",
                        });
                    }
                }
            }
        }
    }

    std::ranges::sort(results, [](const auto& a, const auto& b) { return a.value < b.value; });
    return results;
}

auto CommandRuntime::analyzeLine(const std::string_view           line,
                                 const std::optional<std::size_t> cursor,
                                 const Command::CommandOrigin&    origin) const -> Command::CommandLineAnalysis {
    Command::CommandLineAnalysis analysis;
    if (line.empty()) {
        return analysis;
    }

    const std::size_t effectiveCursor = cursor.has_value() ? (std::min) (*cursor, line.size()) : line.size();

    Command::CommandConfig                     cfg;
    std::vector<std::shared_ptr<CommandNode>>  roots;
    Utils::StringMap<std::vector<std::string>> softEnums;
    {
        std::shared_lock lock(mMutex);
        cfg   = mConfig;
        roots = mRootCommands;
        for (const auto& [k, e]: mSoftEnums) {
            softEnums.emplace(k, e.values);
        }
    }

    struct RawLexToken {
        std::size_t start{};
        std::size_t length{};
        std::string text;
        bool        quoted{false};
        bool        unterminatedQuote{false};
    };

    std::vector<RawLexToken> tokens;
    {
        std::size_t i = 0;
        while (i < line.size()) {
            if (const auto ws = CommandInternal::MatchWhitespaceLen(line, i); ws > 0) {
                i += ws;
                continue;
            }
            const std::size_t startPos = i;
            std::string       buf;
            bool              quoted       = false;
            bool              unterminated = false;
            if (line[i] == '"' || line[i] == '\'') {
                quoted            = true;
                const char qch    = line[i++];
                bool       closed = false;
                while (i < line.size()) {
                    const char ch = line[i];
                    if (ch == '\\' && i + 1u < line.size()) {
                        buf.push_back(line[i + 1u]);
                        i += 2u;
                        continue;
                    }
                    if (ch == qch) {
                        ++i;
                        closed = true;
                        break;
                    }
                    buf.push_back(ch);
                    ++i;
                }
                unterminated = !closed;
            } else {
                while (i < line.size() && CommandInternal::MatchWhitespaceLen(line, i) == 0u) {
                    if (line[i] == '\\' && i + 1u < line.size()) {
                        buf.push_back(line[i + 1u]);
                        i += 2u;
                        continue;
                    }
                    buf.push_back(line[i]);
                    ++i;
                }
            }
            tokens.push_back(RawLexToken{
                    .start             = startPos,
                    .length            = i - startPos,
                    .text              = std::move(buf),
                    .quoted            = quoted,
                    .unterminatedQuote = unterminated,
            });
        }
    }

    if (tokens.empty()) {
        return analysis;
    }

    const bool trailingSpace = CommandInternal::HasTrailingWhitespace(line);

    auto startsWithMatch = [&](const std::string_view cand, const std::string_view needle) {
        if (needle.empty()) {
            return true;
        }
        if (cfg.caseSensitive) {
            return cand.starts_with(needle);
        }
        return Utils::AsciiLower(cand).starts_with(Utils::AsciiLower(needle));
    };

    // Strip optional leading prefix from tokens[0].
    std::vector<std::string> sortedPrefixes = cfg.prefixes;
    for (const auto& root: roots) {
        if (root && root->prefixMode == Command::CommandPrefixMode::Custom) {
            for (const auto& cp: root->customPrefixes) {
                if (!cp.empty()) {
                    sortedPrefixes.push_back(cp);
                }
            }
        }
    }
    std::ranges::sort(sortedPrefixes, [](const std::string& a, const std::string& b) { return a.size() > b.size(); });

    std::string_view cmdWord = tokens[0].text;
    for (const auto& p: sortedPrefixes) {
        if (!p.empty() && cmdWord.starts_with(p)) {
            cmdWord.remove_prefix(p.size());
            break;
        }
    }

    std::shared_ptr<CommandNode> current;
    if (!cmdWord.empty()) {
        const bool hasColon = cmdWord.find(':') != std::string_view::npos;
        for (const auto& root: roots) {
            if (!root) {
                continue;
            }
            bool match = false;
            if (hasColon) {
                match = CommandInternal::NamesEqual(root->qualifiedName, cmdWord, cfg.caseSensitive);
            } else {
                match = CommandInternal::NamesEqual(root->name, cmdWord, cfg.caseSensitive);
                if (!match) {
                    for (const auto& al: root->aliases) {
                        if (CommandInternal::NamesEqual(al, cmdWord, cfg.caseSensitive)) {
                            match = true;
                            break;
                        }
                    }
                }
            }
            if (match && checkOriginAccess(*root, origin, cfg, true, false)) {
                if (!current || root->priority > current->priority) {
                    current = root;
                }
            }
        }
    }

    analysis.spans.push_back(Command::CommandHighlightSpan{
            .startByte   = tokens[0].start,
            .lengthBytes = tokens[0].length,
            .kind        = current ? Command::CommandHighlightKind::ValidCommand
                                   : Command::CommandHighlightKind::InvalidCommand,
    });

    std::size_t pos = 1u;
    while (pos < tokens.size() && current) {
        std::shared_ptr<CommandNode> nextSub;
        for (const auto& sub: current->subcommands) {
            if (!sub || !checkOriginAccess(*sub, origin, cfg, true, false)) {
                continue;
            }
            bool match = CommandInternal::NamesEqual(sub->name, tokens[pos].text, cfg.caseSensitive);
            if (!match) {
                for (const auto& al: sub->aliases) {
                    if (CommandInternal::NamesEqual(al, tokens[pos].text, cfg.caseSensitive)) {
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
        if (!nextSub) {
            break;
        }
        analysis.spans.push_back(Command::CommandHighlightSpan{
                .startByte   = tokens[pos].start,
                .lengthBytes = tokens[pos].length,
                .kind        = Command::CommandHighlightKind::Subcommand,
        });
        current = std::move(nextSub);
        ++pos;
    }

    auto isIntText = [](const std::string_view sv) noexcept -> bool {
        if (sv.empty()) {
            return false;
        }
        std::int64_t val     = 0;
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
        return ec == std::errc{} && ptr == sv.data() + sv.size();
    };

    auto isNumberText = [](const std::string_view sv) noexcept -> bool {
        if (sv.empty()) {
            return false;
        }
        std::size_t idx      = (sv[0] == '+' || sv[0] == '-') ? 1u : 0u;
        bool        sawDigit = false;
        bool        sawDot   = false;
        for (; idx < sv.size(); ++idx) {
            if (sv[idx] >= '0' && sv[idx] <= '9') {
                sawDigit = true;
            } else if (sv[idx] == '.' && !sawDot) {
                sawDot = true;
            } else {
                return false;
            }
        }
        return sawDigit;
    };

    auto classifyValueForKind = [&](const RawLexToken&              tok,
                                    const Command::CommandParamKind kind,
                                    const std::vector<std::string>& enumValues,
                                    const std::string_view          softEnumName,
                                    const bool                      typingThis) -> Command::CommandHighlightKind {
        if (tok.unterminatedQuote) {
            return Command::CommandHighlightKind::Error;
        }
        switch (kind) {
        case Command::CommandParamKind::Int32:
        case Command::CommandParamKind::Int64:
            if (isIntText(tok.text) || (typingThis && (tok.text == "-" || tok.text == "+"))) {
                return Command::CommandHighlightKind::Number;
            }
            return Command::CommandHighlightKind::Error;
        case Command::CommandParamKind::Number:
            if (isNumberText(tok.text) || (typingThis && (tok.text == "-" || tok.text == "+" || tok.text == "."))) {
                return Command::CommandHighlightKind::Number;
            }
            return Command::CommandHighlightKind::Error;
        case Command::CommandParamKind::Duration:
            if (Command::ParseDurationString(tok.text).has_value()) {
                return Command::CommandHighlightKind::Duration;
            }
            return typingThis ? Command::CommandHighlightKind::Duration : Command::CommandHighlightKind::Error;
        case Command::CommandParamKind::Bool:
            if (Command::ParseBoolString(tok.text).has_value()) {
                return Command::CommandHighlightKind::Enum;
            }
            if (typingThis && (startsWithMatch("true", tok.text) || startsWithMatch("false", tok.text))) {
                return Command::CommandHighlightKind::Enum;
            }
            return Command::CommandHighlightKind::Error;
        case Command::CommandParamKind::Enum:
            for (const auto& ev: enumValues) {
                if (CommandInternal::NamesEqual(ev, tok.text, cfg.caseSensitive)) {
                    return Command::CommandHighlightKind::Enum;
                }
            }
            if (typingThis) {
                for (const auto& ev: enumValues) {
                    if (startsWithMatch(ev, tok.text)) {
                        return Command::CommandHighlightKind::Enum;
                    }
                }
            }
            return Command::CommandHighlightKind::Error;
        case Command::CommandParamKind::SoftEnum:
            if (const auto seIt = softEnums.find(softEnumName); seIt != softEnums.end()) {
                for (const auto& sv: seIt->second) {
                    if (CommandInternal::NamesEqual(sv, tok.text, cfg.caseSensitive) ||
                        (typingThis && startsWithMatch(sv, tok.text))) {
                        return Command::CommandHighlightKind::Enum;
                    }
                }
            }
            return tok.quoted ? Command::CommandHighlightKind::String : Command::CommandHighlightKind::Default;
        case Command::CommandParamKind::UserTarget:
            if (tok.text.starts_with("@")) {
                return Command::CommandHighlightKind::Mention;
            }
            if (isIntText(tok.text)) {
                return Command::CommandHighlightKind::Number;
            }
            return Command::CommandHighlightKind::Default;
        case Command::CommandParamKind::String:
        case Command::CommandParamKind::GreedyText:
        case Command::CommandParamKind::RawSegments:
        case Command::CommandParamKind::ImageArg:
        case Command::CommandParamKind::Custom:
        default:
            return tok.quoted ? Command::CommandHighlightKind::String : Command::CommandHighlightKind::Default;
        }
    };

    std::size_t positionalCount = 0u;
    bool        stopFlags       = false;
    bool        anyFlagsDefined = false;
    if (current) {
        for (const auto& ov: current->overloads) {
            if (!ov.flags.empty()) {
                anyFlagsDefined = true;
                break;
            }
        }
    }

    auto findFlagSchema = [&](const std::string_view rawTok) -> const Command::CommandFlagSchema* {
        if (!current) {
            return nullptr;
        }
        if (rawTok.starts_with("--") && rawTok.size() > 2u) {
            const auto             body = rawTok.substr(2u);
            const auto             eq   = body.find('=');
            const std::string_view name = eq == std::string_view::npos ? body : body.substr(0u, eq);
            for (const auto& ov: current->overloads) {
                for (const auto& f: ov.flags) {
                    if (f.name == name) {
                        return &f;
                    }
                }
            }
        } else if (rawTok.size() == 2u && rawTok[0] == '-' && rawTok[1] != '-') {
            for (const auto& ov: current->overloads) {
                for (const auto& f: ov.flags) {
                    if (f.shortName == rawTok[1]) {
                        return &f;
                    }
                }
            }
        }
        return nullptr;
    };

    auto hasFlagPrefix = [&](const std::string_view rawTok) -> bool {
        if (!current) {
            return false;
        }
        for (const auto& ov: current->overloads) {
            for (const auto& f: ov.flags) {
                if (startsWithMatch("--" + f.name, rawTok)) {
                    return true;
                }
                if (f.shortName != '\0') {
                    std::string s = "-";
                    s.push_back(f.shortName);
                    if (startsWithMatch(s, rawTok)) {
                        return true;
                    }
                }
            }
        }
        return false;
    };

    bool inGreedy = false;
    for (std::size_t k = pos; k < tokens.size(); ++k) {
        const auto& tok        = tokens[k];
        const bool  typingThis = (k + 1u == tokens.size()) && !trailingSpace && effectiveCursor >= tok.start &&
                                 effectiveCursor <= tok.start + tok.length;

        if (tok.unterminatedQuote) {
            analysis.spans.push_back({tok.start, tok.length, Command::CommandHighlightKind::Error});
            continue;
        }

        if (!current) {
            analysis.spans.push_back(
                    {tok.start,
                     tok.length,
                     tok.quoted ? Command::CommandHighlightKind::String : Command::CommandHighlightKind::Default});
            continue;
        }

        if (!stopFlags && !inGreedy && !tok.quoted && tok.text == "--" && anyFlagsDefined) {
            stopFlags = true;
            analysis.spans.push_back({tok.start, tok.length, Command::CommandHighlightKind::Flag});
            continue;
        }

        if (!stopFlags && !inGreedy && !tok.quoted && tok.text.starts_with("-") && anyFlagsDefined) {
            if (const auto* flag = findFlagSchema(tok.text); flag != nullptr) {
                analysis.spans.push_back({tok.start, tok.length, Command::CommandHighlightKind::Flag});
                const bool hasEq = tok.text.starts_with("--") && tok.text.find('=') != std::string::npos;
                if (flag->kind != Command::CommandParamKind::Bool && !hasEq && k + 1u < tokens.size()) {
                    ++k;
                    const auto& valTok    = tokens[k];
                    const bool  valTyping = (k + 1u == tokens.size()) && !trailingSpace &&
                                            effectiveCursor >= valTok.start &&
                                            effectiveCursor <= valTok.start + valTok.length;
                    analysis.spans.push_back(
                            {valTok.start,
                             valTok.length,
                             classifyValueForKind(
                                     valTok, flag->kind, flag->enumValues, flag->softEnumName, valTyping)});
                }
                continue;
            }
            if (typingThis && hasFlagPrefix(tok.text)) {
                analysis.spans.push_back({tok.start, tok.length, Command::CommandHighlightKind::Flag});
                continue;
            }
            if (!isNumberText(tok.text)) {
                analysis.spans.push_back({tok.start, tok.length, Command::CommandHighlightKind::Error});
                continue;
            }
        }

        if (current->overloads.empty() && !current->subcommands.empty() && k == pos) {
            // Expecting a subcommand name here.
            bool subPrefix = false;
            if (typingThis) {
                for (const auto& sub: current->subcommands) {
                    if (sub && !sub->hidden && checkOriginAccess(*sub, origin, cfg, true, false) &&
                        startsWithMatch(sub->name, tok.text)) {
                        subPrefix = true;
                        break;
                    }
                }
            }
            analysis.spans.push_back({tok.start,
                                      tok.length,
                                      subPrefix ? Command::CommandHighlightKind::Subcommand
                                                : Command::CommandHighlightKind::InvalidCommand});
            continue;
        }

        const Command::CommandParamSchema* matchedSchema = nullptr;
        Command::CommandHighlightKind      bestKind      = Command::CommandHighlightKind::Default;
        bool                               foundSchema   = false;
        for (const auto& ov: current->overloads) {
            if (positionalCount >= ov.params.size()) {
                continue;
            }
            const auto& schema = ov.params[positionalCount].schema;
            const auto  kind =
                    classifyValueForKind(tok, schema.kind, schema.enumValues, schema.softEnumName, typingThis);
            if (!foundSchema ||
                (bestKind == Command::CommandHighlightKind::Error && kind != Command::CommandHighlightKind::Error)) {
                foundSchema   = true;
                matchedSchema = &schema;
                bestKind      = kind;
            }
        }

        if (foundSchema && matchedSchema != nullptr) {
            analysis.spans.push_back({tok.start, tok.length, bestKind});
            if (matchedSchema->kind == Command::CommandParamKind::GreedyText ||
                matchedSchema->kind == Command::CommandParamKind::RawSegments) {
                inGreedy = true;
            } else {
                ++positionalCount;
            }
        } else if (inGreedy) {
            analysis.spans.push_back({.startByte   = tok.start,
                                      .lengthBytes = tok.length,
                                      .kind        = tok.quoted ? Command::CommandHighlightKind::String
                                                                : Command::CommandHighlightKind::Default});
        } else {
            analysis.spans.push_back(
                    {tok.start,
                     tok.length,
                     tok.quoted ? Command::CommandHighlightKind::String : Command::CommandHighlightKind::Default});
            ++positionalCount;
        }
    }

    if (effectiveCursor == line.size()) {
        if (!trailingSpace) {
            if (const std::string_view partial = tokens.size() == 1u ? cmdWord : std::string_view{tokens.back().text};
                !partial.empty() && !tokens.back().quoted) {
                for (const auto completions = complete(line, effectiveCursor, origin); const auto& comp: completions) {
                    if (comp.value.size() > partial.size() && startsWithMatch(comp.value, partial)) {
                        analysis.ghostHint           = comp.value.substr(partial.size());
                        analysis.ghostAcceptsOnRight = true;
                        return analysis;
                    }
                }
            }
        }

        if (current) {
            if (pos == tokens.size() && current->overloads.empty() && !current->subcommands.empty()) {
                std::vector<std::string> subNames;
                for (const auto& sub: current->subcommands) {
                    if (sub && !sub->hidden && checkOriginAccess(*sub, origin, cfg, true, false)) {
                        subNames.push_back(sub->name);
                    }
                }
                if (!subNames.empty()) {
                    std::string       hint  = trailingSpace ? "<" : " <";
                    const std::size_t limit = (std::min<std::size_t>) (subNames.size(), 5u);
                    for (std::size_t i = 0; i < limit; ++i) {
                        if (i > 0) {
                            hint.push_back('|');
                        }
                        hint += subNames[i];
                    }
                    if (subNames.size() > limit) {
                        hint += "|...";
                    }
                    hint.push_back('>');
                    analysis.ghostHint           = std::move(hint);
                    analysis.ghostAcceptsOnRight = false;
                }
            } else if (!inGreedy) {
                for (const auto& ov: current->overloads) {
                    if (positionalCount < ov.params.size()) {
                        std::vector<Command::CommandParamSchema> remaining;
                        remaining.reserve(ov.params.size() - positionalCount);
                        for (std::size_t p = positionalCount; p < ov.params.size(); ++p) {
                            remaining.push_back(ov.params[p].schema);
                        }
                        const auto usage = CommandInternal::FormatOverloadUsage(remaining, {});
                        if (!usage.empty()) {
                            analysis.ghostHint           = trailingSpace ? usage : (" " + usage);
                            analysis.ghostAcceptsOnRight = false;
                            break;
                        }
                    }
                }
            }
        }
    }

    return analysis;
}

auto CommandRuntime::clearPlugin(const std::string_view ownerKey) -> Expected<void> {
    if (ownerKey.empty()) {
        return {};
    }
    std::unique_lock lock(mMutex);

    std::vector<Command::CommandHandleId> doomedIds;
    for (auto it = mRootCommands.begin(); it != mRootCommands.end();) {
        if (*it && CommandInternal::OwnerMatches((*it)->ownerKey, ownerKey)) {
            CollectDescendantIds(**it, doomedIds);
            it = mRootCommands.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto id: doomedIds) {
        mNodesById.erase(id);
    }

    for (auto it = mSoftEnums.begin(); it != mSoftEnums.end();) {
        if (CommandInternal::OwnerMatches(it->second.ownerKey, ownerKey)) {
            it = mSoftEnums.erase(it);
        } else {
            ++it;
        }
    }

    std::erase_if(mMiddlewares,
                  [&](const MiddlewareEntry& e) { return CommandInternal::OwnerMatches(e.ownerKey, ownerKey); });
    std::erase_if(mPermissionResolvers, [&](const PermissionResolverEntry& e) {
        return CommandInternal::OwnerMatches(e.ownerKey, ownerKey);
    });
    return {};
}

} // namespace CloverNT::Core::Subsystems

namespace CloverNT::Command {

namespace {

    [[nodiscard]] auto RequireRuntime() -> Expected<Core::Subsystems::SubsystemRef<Core::Subsystems::CommandRuntime>> {
        auto runtime =
                Core::Subsystems::SubsystemManager::getInstance().requireSubsystem<Core::Subsystems::CommandRuntime>();
        if (!runtime) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::NotLoaded, "command subsystem is not loaded");
        }
        return runtime;
    }

} // namespace

namespace Detail {

    auto AddAliasToNode(const CommandHandleId nodeId, const std::string_view alias) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().addAlias(nodeId, alias) : Unexpected(rt.error());
    }

    auto SetNodeDescription(const CommandHandleId nodeId, const std::string_view description) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setDescription(nodeId, description) : Unexpected(rt.error());
    }

    auto SetNodeScopes(const CommandHandleId nodeId, const CommandScope scopes) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setScopes(nodeId, scopes) : Unexpected(rt.error());
    }

    auto SetNodeRole(const CommandHandleId nodeId, const CommandRole role) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setRole(nodeId, role) : Unexpected(rt.error());
    }

    auto SetNodePermission(const CommandHandleId nodeId, const std::string_view permission) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setPermission(nodeId, permission) : Unexpected(rt.error());
    }

    auto SetNodePrefixMode(const CommandHandleId nodeId, const CommandPrefixMode mode) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setPrefixMode(nodeId, mode) : Unexpected(rt.error());
    }

    auto SetNodeCustomPrefixes(const CommandHandleId nodeId, std::vector<std::string> prefixes) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setCustomPrefixes(nodeId, std::move(prefixes)) : Unexpected(rt.error());
    }

    auto SetNodePriority(const CommandHandleId nodeId, const std::int32_t priority) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setPriority(nodeId, priority) : Unexpected(rt.error());
    }

    auto SetNodeHidden(const CommandHandleId nodeId, const bool hidden) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setHidden(nodeId, hidden) : Unexpected(rt.error());
    }

    auto SetNodeRequireMention(const CommandHandleId nodeId, const bool requireMention) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setRequireMention(nodeId, requireMention) : Unexpected(rt.error());
    }

    auto SetNodeReplyOnError(const CommandHandleId nodeId, const std::optional<bool> replyOnError) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setReplyOnError(nodeId, replyOnError) : Unexpected(rt.error());
    }

    auto SetNodeGuard(const CommandHandleId nodeId, CommandGuardFn guard) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().setGuard(nodeId, std::move(guard)) : Unexpected(rt.error());
    }

    auto CreateSubcommandNode(const CommandHandleId  parentId,
                              const std::string_view name,
                              const std::string_view description) -> Expected<CommandHandleId> {
        auto rt = RequireRuntime();
        return rt ? rt->get().createSubcommand(parentId, name, description) : Unexpected(rt.error());
    }

    auto AddCompiledOverloadToNode(const CommandHandleId nodeId, CompiledOverload overload) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().addCompiledOverload(nodeId, std::move(overload)) : Unexpected(rt.error());
    }

    auto AddDynamicOverloadToNode(const CommandHandleId nodeId, DynamicOverloadSpec spec) -> Expected<void> {
        auto rt = RequireRuntime();
        return rt ? rt->get().addDynamicOverload(nodeId, std::move(spec)) : Unexpected(rt.error());
    }

    auto GetNodeQualifiedName(const CommandHandleId nodeId) -> std::string {
        const auto rt = RequireRuntime();
        return rt ? rt->get().getNodeQualifiedName(nodeId) : std::string{};
    }

    auto GetNodeName(const CommandHandleId nodeId) -> std::string {
        const auto rt = RequireRuntime();
        return rt ? rt->get().getNodeName(nodeId) : std::string{};
    }

    auto GetNodeMeta(const CommandHandleId nodeId) -> std::optional<CommandMeta> {
        const auto rt = RequireRuntime();
        return rt ? rt->get().getNodeMeta(nodeId) : std::nullopt;
    }

    bool UnregisterNodeById(const CommandHandleId nodeId) {
        const auto rt = RequireRuntime();
        return rt && rt->get().unregisterCommandById(nodeId);
    }

} // namespace Detail

auto SoftEnumHandle::set(std::vector<std::string> values) const -> Expected<void> {
    return CommandRegistry::setSoftEnumValues(mName, std::move(values));
}

auto SoftEnumHandle::add(std::string value) const -> Expected<void> {
    return CommandRegistry::addSoftEnumValues(mName, std::vector{std::move(value)});
}

auto SoftEnumHandle::add(std::vector<std::string> values) const -> Expected<void> {
    return CommandRegistry::addSoftEnumValues(mName, std::move(values));
}

auto SoftEnumHandle::remove(const std::string_view value) const -> Expected<void> {
    const std::string copy(value);
    return CommandRegistry::removeSoftEnumValues(mName, std::span{&copy, 1u});
}

auto SoftEnumHandle::remove(const std::span<const std::string> values) const -> Expected<void> {
    return CommandRegistry::removeSoftEnumValues(mName, values);
}

auto SoftEnumHandle::values() const -> std::vector<std::string> {
    return CommandRegistry::getSoftEnumValues(mName);
}

auto CommandRegistry::registerCommand(const std::string_view name,
                                      const std::string_view description,
                                      const std::string_view ownerKey) -> Expected<CommandHandle> {
    auto rt = RequireRuntime();
    if (!rt) {
        return Unexpected(rt.error());
    }
    auto id = rt->get().registerCommand(name, description, ownerKey);
    if (!id) {
        return Unexpected(std::move(id).error());
    }
    return CommandHandle{*id};
}

auto CommandRegistry::command(const std::string_view name,
                              const std::string_view description,
                              const std::string_view ownerKey) -> CommandHandle {
    const auto reg = registerCommand(name, description, ownerKey);
    return reg ? *reg : CommandHandle{};
}

bool CommandRegistry::unregisterCommand(const std::string_view nameOrQualified, const std::string_view ownerKey) {
    const auto rt = RequireRuntime();
    return rt && rt->get().unregisterCommand(nameOrQualified, ownerKey);
}

bool CommandRegistry::unregisterCommandById(const CommandHandleId id) {
    const auto rt = RequireRuntime();
    return rt && rt->get().unregisterCommandById(id);
}

auto CommandRegistry::registerSoftEnum(const std::string_view   name,
                                       std::vector<std::string> initialValues,
                                       const std::string_view   ownerKey) -> Expected<SoftEnumHandle> {
    auto rt = RequireRuntime();
    if (!rt) {
        return Unexpected(rt.error());
    }
    const std::string effectiveOwner = ownerKey.empty() ? Plugin::CurrentOwnerPluginName() : std::string(ownerKey);
    if (auto res = rt->get().registerSoftEnum(name, std::move(initialValues), effectiveOwner); !res) {
        return Unexpected(std::move(res).error());
    }
    return SoftEnumHandle{std::string(name), effectiveOwner};
}

auto CommandRegistry::softEnum(const std::string_view   name,
                               std::vector<std::string> initialValues,
                               const std::string_view   ownerKey) -> SoftEnumHandle {
    auto reg = registerSoftEnum(name, std::move(initialValues), ownerKey);
    return reg ? *reg : SoftEnumHandle{};
}

auto CommandRegistry::setSoftEnumValues(const std::string_view name, std::vector<std::string> values)
        -> Expected<void> {
    auto rt = RequireRuntime();
    return rt ? rt->get().setSoftEnumValues(name, std::move(values)) : Unexpected(rt.error());
}

auto CommandRegistry::addSoftEnumValues(const std::string_view name, std::vector<std::string> values)
        -> Expected<void> {
    auto rt = RequireRuntime();
    return rt ? rt->get().addSoftEnumValues(name, std::move(values)) : Unexpected(rt.error());
}

auto CommandRegistry::removeSoftEnumValues(const std::string_view name, const std::span<const std::string> values)
        -> Expected<void> {
    auto rt = RequireRuntime();
    return rt ? rt->get().removeSoftEnumValues(name, values) : Unexpected(rt.error());
}

auto CommandRegistry::getSoftEnumValues(const std::string_view name) -> std::vector<std::string> {
    const auto rt = RequireRuntime();
    return rt ? rt->get().getSoftEnumValues(name) : std::vector<std::string>{};
}

auto CommandRegistry::listSoftEnums() -> Utils::StringMap<std::vector<std::string>> {
    const auto rt = RequireRuntime();
    return rt ? rt->get().listSoftEnums() : Utils::StringMap<std::vector<std::string>>{};
}

auto CommandRegistry::use(const std::int32_t priority, CommandMiddlewareFn middleware, const std::string_view ownerKey)
        -> Expected<CommandHandleId> {
    auto rt = RequireRuntime();
    return rt ? rt->get().addMiddleware(priority, std::move(middleware), ownerKey) : Unexpected(rt.error());
}

bool CommandRegistry::removeMiddleware(const CommandHandleId id) {
    const auto rt = RequireRuntime();
    return rt && rt->get().removeMiddleware(id);
}

auto CommandRegistry::setPermissionResolver(const std::int32_t          priority,
                                            CommandPermissionResolverFn resolver,
                                            const std::string_view      ownerKey) -> Expected<CommandHandleId> {
    auto rt = RequireRuntime();
    return rt ? rt->get().addPermissionResolver(priority, std::move(resolver), ownerKey) : Unexpected(rt.error());
}

bool CommandRegistry::removePermissionResolver(const CommandHandleId id) {
    const auto rt = RequireRuntime();
    return rt && rt->get().removePermissionResolver(id);
}

auto CommandRegistry::execute(const std::string_view line, CommandOrigin origin)
        -> Async::Future<CommandExecutionResult> {
    auto rt = RequireRuntime();
    if (!rt) {
        return Async::Future<CommandExecutionResult>::rejected(rt.error());
    }
    return rt->get().execute(line, std::move(origin));
}

auto CommandRegistry::executeSegments(const std::span<const Nt::MessageSegment> segments, CommandOrigin origin)
        -> Async::Future<CommandExecutionResult> {
    auto rt = RequireRuntime();
    if (!rt) {
        return Async::Future<CommandExecutionResult>::rejected(rt.error());
    }
    return rt->get().executeSegments(segments, std::move(origin));
}

auto CommandRegistry::complete(const std::string_view           line,
                               const std::optional<std::size_t> cursor,
                               const CommandOrigin&             origin) -> std::vector<CommandCompletion> {
    const auto rt = RequireRuntime();
    return rt ? rt->get().complete(line, cursor, origin) : std::vector<CommandCompletion>{};
}

auto CommandRegistry::analyzeLine(const std::string_view           line,
                                  const std::optional<std::size_t> cursor,
                                  const CommandOrigin&             origin) -> CommandLineAnalysis {
    const auto rt = RequireRuntime();
    return rt ? rt->get().analyzeLine(line, cursor, origin) : CommandLineAnalysis{};
}

auto CommandRegistry::list(const std::optional<CommandOrigin>& filterForOrigin) -> std::vector<CommandMeta> {
    const auto rt = RequireRuntime();
    return rt ? rt->get().list(filterForOrigin) : std::vector<CommandMeta>{};
}

auto CommandRegistry::find(const std::string_view nameOrQualified, const std::optional<CommandOrigin>& filterForOrigin)
        -> std::optional<CommandMeta> {
    const auto rt = RequireRuntime();
    return rt ? rt->get().find(nameOrQualified, filterForOrigin) : std::nullopt;
}

auto CommandRegistry::config() -> CommandConfig {
    const auto rt = RequireRuntime();
    return rt ? rt->get().config() : CommandConfig{};
}

auto CommandRegistry::setConfig(CommandConfig config, const bool persist) -> Expected<void> {
    auto rt = RequireRuntime();
    return rt ? rt->get().setConfig(std::move(config), persist) : Unexpected(rt.error());
}

auto CommandRegistry::reloadConfig() -> Expected<CommandConfig> {
    auto rt = RequireRuntime();
    return rt ? rt->get().reloadConfig() : Unexpected(rt.error());
}

auto CommandRegistry::effectiveChatMode() -> CommandChatMode {
    const auto rt = RequireRuntime();
    return rt ? rt->get().effectiveChatMode() : CommandChatMode::Off;
}

bool CommandRegistry::isChatEnabled() {
    const auto rt = RequireRuntime();
    return rt && rt->get().isChatEnabled();
}

auto CommandRegistry::clearPlugin(const std::string_view ownerKey) -> Expected<void> {
    const auto rt = RequireRuntime();
    if (!rt) {
        return {};
    }
    return rt->get().clearPlugin(ownerKey);
}

auto CommandRegistry::waitPluginIdle(const std::string_view ownerKey) -> Expected<void> {
    const auto rt = RequireRuntime();
    if (!rt) {
        return {};
    }
    return rt->get().waitPluginIdle(ownerKey);
}

} // namespace CloverNT::Command
