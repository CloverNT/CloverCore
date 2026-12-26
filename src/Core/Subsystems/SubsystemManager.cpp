#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <ranges>
#include <string>
#include <string_view>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {
namespace {

    auto GetLogger() -> Logger& {
        return CoreLogger();
    }

    [[nodiscard]] auto AggregateSubsystemErrors(const std::string_view          operation,
                                                std::vector<std::string> const& errors) -> Expected<void> {
        if (errors.empty()) {
            return {};
        }
        std::string message;
        for (auto const& error: errors) {
            if (!message.empty()) {
                message += '\n';
            }
            message += error;
        }
        return Unexpected(ErrorCategory::Module,
                          CommonErrorCode::OperationFailed,
                          std::string(operation) + " failed:\n" + message);
    }

} // namespace

auto SubsystemManager::SubsystemEntry::load() -> Expected<void> {
    std::lock_guard lifecycleLock(lifecycleMutex);
    if (get() != nullptr) {
        return {};
    }

    auto created = std::shared_ptr(factory());
    if (!created) {
        return Unexpected(ErrorCategory::Module, CommonErrorCode::OperationFailed, "Subsystem factory returned null");
    }

    Expected<void> result;
    try {
        result = created->onLoad();
    } catch (...) {
        throw;
    }
    if (!result) {
        return Unexpected(result.error());
    }

    created->mState.store(SubsystemState::Loaded, std::memory_order_release);
    {
        std::lock_guard instLock(instanceMutex);
        instance = std::move(created);
    }
    return {};
}

auto SubsystemManager::SubsystemEntry::disableLocked() -> Expected<void> {
    auto current = get();
    if (!current || current->state() != SubsystemState::Enabled) {
        return {};
    }

    current->mState.store(SubsystemState::Disabling, std::memory_order_release);
    Expected<void> result;
    try {
        result = current->onDisable();
    } catch (...) {
        current->mState.store(SubsystemState::Enabled, std::memory_order_release);
        throw;
    }
    if (!result) {
        current->mState.store(SubsystemState::Enabled, std::memory_order_release);
        return Unexpected(result.error());
    }
    current->mState.store(SubsystemState::Loaded, std::memory_order_release);
    return {};
}

auto SubsystemManager::SubsystemEntry::disable() -> Expected<void> {
    std::lock_guard lifecycleLock(lifecycleMutex);
    return disableLocked();
}

auto SubsystemManager::SubsystemEntry::enable() -> Expected<void> {
    std::lock_guard lifecycleLock(lifecycleMutex);
    auto            current = get();
    if (!current) {
        return Unexpected(
                ErrorCategory::Module, CommonErrorCode::NotLoaded, "Subsystem is not loaded: " + subsystemName);
    }
    if (current->state() == SubsystemState::Enabled) {
        return {};
    }

    current->mState.store(SubsystemState::Enabling, std::memory_order_release);
    Expected<void> result;
    try {
        result = current->onEnable();
    } catch (...) {
        current->mState.store(SubsystemState::Loaded, std::memory_order_release);
        throw;
    }
    if (!result) {
        current->mState.store(SubsystemState::Loaded, std::memory_order_release);
        return Unexpected(result.error());
    }
    current->mState.store(SubsystemState::Enabled, std::memory_order_release);
    return {};
}

auto SubsystemManager::SubsystemEntry::unload() -> Expected<void> {
    std::lock_guard lifecycleLock(lifecycleMutex);
    auto            current = get();
    if (!current) {
        return {};
    }

    if (current->state() == SubsystemState::Enabled) {
        if (auto result = disableLocked(); !result) {
            return result;
        }
    }

    if (auto result = current->onUnload(); !result) {
        return result;
    }

    {
        std::lock_guard instLock(instanceMutex);
        instance.reset();
    }
    current->mState.store(SubsystemState::Registered, std::memory_order_release);
    return {};
}

bool SubsystemManager::SubsystemEntry::isLoaded() const {
    return get() != nullptr;
}

bool SubsystemManager::SubsystemEntry::isEnabled() const {
    const auto current = get();
    return current != nullptr && current->state() == SubsystemState::Enabled;
}

auto SubsystemManager::SubsystemEntry::get() const -> std::shared_ptr<ISubsystem> {
    std::lock_guard instLock(instanceMutex);
    return instance;
}

SubsystemManager::SubsystemManager() {
    Utils::System::InitializeProcessShutdownProbe();
    (void) CoreLogger();
}

SubsystemManager::~SubsystemManager() {
    (void) destroy();
}

auto SubsystemManager::getInstance() -> SubsystemManager& {
    static SubsystemManager instance;
    return instance;
}

auto SubsystemManager::initialize() -> Expected<bool> {
    std::lock_guard lock(mMutex);
    if (mDestroying) {
        return Unexpected(
                ErrorCategory::Module, CommonErrorCode::InvalidState, "Subsystem manager is currently destroying");
    }
    if (mInitialized && !mDestroyed) {
        return false;
    }

    mSubsystems.clear();
    mNameIndex.clear();
    mRegistrationOrder.clear();

    mInitialized = true;
    mDestroyed   = false;
    return true;
}

auto SubsystemManager::destroy() -> Expected<void> {
    std::vector<std::shared_ptr<SubsystemEntry>> unloadOrder;
    {
        std::lock_guard lock(mMutex);
        if (!mInitialized || mDestroyed || mDestroying) {
            return {};
        }
        mDestroying = true;

        if (auto resolved = resolveOrderLocked(/*reverse=*/true); resolved) {
            unloadOrder = std::move(*resolved);
        } else {
            unloadOrder.reserve(mRegistrationOrder.size());
            for (const auto& type: std::views::reverse(mRegistrationOrder)) {
                if (auto entry = findEntryLocked(type)) {
                    unloadOrder.push_back(std::move(entry));
                }
            }
        }
    }

    std::vector<std::string> errors;
    for (auto const& entry: unloadOrder) {
        if (auto result = unloadEntry(entry); !result) {
            auto message = std::format("Subsystem '{}': {}", entry->subsystemName, result.error().message);
            GetLogger().error("{}", message);
            errors.emplace_back(std::move(message));
        }
    }

    {
        std::lock_guard lock(mMutex);
        mSubsystems.clear();
        mNameIndex.clear();
        mRegistrationOrder.clear();
        mDestroyed  = true;
        mDestroying = false;
    }

    if (!errors.empty()) {
        return AggregateSubsystemErrors("destroy", errors);
    }
    return {};
}

auto SubsystemManager::loadAll() -> Expected<void> {
    std::vector<std::shared_ptr<SubsystemEntry>> order;
    {
        std::lock_guard lock(mMutex);
        auto            resolved = resolveOrderLocked(/*reverse=*/false);
        if (!resolved) {
            return Unexpected(std::move(resolved).error());
        }
        order = std::move(*resolved);
    }

    std::vector<std::string> errors;
    for (auto const& entry: order) {
        if (auto loaded = loadEntry(entry); !loaded) {
            auto message = std::format("Subsystem '{}': {}", entry->subsystemName, loaded.error().message);
            GetLogger().error("{}", message);
            errors.emplace_back(std::move(message));
        }
    }
    return AggregateSubsystemErrors("loadAll", errors);
}

auto SubsystemManager::enableAll() -> Expected<void> {
    std::vector<std::shared_ptr<SubsystemEntry>> order;
    {
        std::lock_guard lock(mMutex);
        auto            resolved = resolveOrderLocked(/*reverse=*/false);
        if (!resolved) {
            return Unexpected(std::move(resolved).error());
        }
        order = std::move(*resolved);
    }

    std::vector<std::string> errors;
    for (auto const& entry: order) {
        if (auto enabled = enableEntry(entry); !enabled) {
            auto message = std::format("Subsystem '{}': {}", entry->subsystemName, enabled.error().message);
            GetLogger().error("{}", message);
            errors.emplace_back(std::move(message));
        }
    }
    return AggregateSubsystemErrors("enableAll", errors);
}

auto SubsystemManager::disableAll() -> Expected<void> {
    std::vector<std::shared_ptr<SubsystemEntry>> order;
    {
        std::lock_guard lock(mMutex);
        auto            resolved = resolveOrderLocked(/*reverse=*/true);
        if (!resolved) {
            return Unexpected(std::move(resolved).error());
        }
        order = std::move(*resolved);
    }

    std::vector<std::string> errors;
    for (auto const& entry: order) {
        if (auto disabled = disableEntry(entry); !disabled) {
            auto message = std::format("Subsystem '{}': {}", entry->subsystemName, disabled.error().message);
            GetLogger().error("{}", message);
            errors.emplace_back(std::move(message));
        }
    }
    return AggregateSubsystemErrors("disableAll", errors);
}

auto SubsystemManager::unloadAll() -> Expected<void> {
    std::vector<std::shared_ptr<SubsystemEntry>> order;
    {
        std::lock_guard lock(mMutex);
        auto            resolved = resolveOrderLocked(/*reverse=*/true);
        if (!resolved) {
            return Unexpected(std::move(resolved).error());
        }
        order = std::move(*resolved);
    }

    std::vector<std::string> errors;
    for (auto const& entry: order) {
        if (auto unloaded = unloadEntry(entry); !unloaded) {
            auto message = std::format("Subsystem '{}': {}", entry->subsystemName, unloaded.error().message);
            GetLogger().error("{}", message);
            errors.emplace_back(std::move(message));
        }
    }
    return AggregateSubsystemErrors("unloadAll", errors);
}

auto SubsystemManager::loadSubsystem(const std::string_view name) -> Expected<void> {
    std::shared_ptr<SubsystemEntry> entry;
    {
        std::lock_guard lock(mMutex);
        entry = findEntryLocked(name);
    }
    return loadEntry(entry);
}

auto SubsystemManager::enableSubsystem(const std::string_view name) -> Expected<void> {
    std::shared_ptr<SubsystemEntry> entry;
    {
        std::lock_guard lock(mMutex);
        entry = findEntryLocked(name);
    }
    return enableEntry(entry);
}

auto SubsystemManager::disableSubsystem(const std::string_view name) -> Expected<void> {
    std::shared_ptr<SubsystemEntry> entry;
    {
        std::lock_guard lock(mMutex);
        entry = findEntryLocked(name);
    }
    return disableEntry(entry);
}

auto SubsystemManager::unloadSubsystem(const std::string_view name) -> Expected<void> {
    std::shared_ptr<SubsystemEntry> entry;
    {
        std::lock_guard lock(mMutex);
        entry = findEntryLocked(name);
    }
    return unloadEntry(entry);
}

auto SubsystemManager::subsystems() const -> std::vector<SubsystemStatus> {
    std::lock_guard              lock(mMutex);
    std::vector<SubsystemStatus> result;
    result.reserve(mRegistrationOrder.size());
    for (auto const& type: mRegistrationOrder) {
        const auto it = mSubsystems.find(type);
        if (it == mSubsystems.end()) {
            continue;
        }
        auto const& entry = *it->second;
        result.push_back(SubsystemStatus{
                .name        = entry.subsystemName,
                .description = entry.subsystemDescription,
                .loaded      = entry.isLoaded(),
                .enabled     = entry.isEnabled(),
        });
    }
    return result;
}

auto SubsystemManager::subsystemInfo(const std::string_view name) const -> std::optional<SubsystemStatus> {
    std::lock_guard lock(mMutex);
    const auto      entry = findEntryLocked(name);
    if (!entry) {
        return std::nullopt;
    }
    return SubsystemStatus{
            .name        = entry->subsystemName,
            .description = entry->subsystemDescription,
            .loaded      = entry->isLoaded(),
            .enabled     = entry->isEnabled(),
    };
}

auto SubsystemManager::findEntryLocked(std::type_index const& type) const -> std::shared_ptr<SubsystemEntry> {
    const auto it = mSubsystems.find(type);
    return it == mSubsystems.end() ? nullptr : it->second;
}

auto SubsystemManager::findEntryLocked(const std::string_view name) const -> std::shared_ptr<SubsystemEntry> {
    const auto nameIt = mNameIndex.find(name);
    if (nameIt == mNameIndex.end()) {
        return nullptr;
    }
    return findEntryLocked(nameIt->second);
}

auto SubsystemManager::resolveOrderLocked(const bool reverse) const
        -> Expected<std::vector<std::shared_ptr<SubsystemEntry>>> {
    const std::size_t n = mRegistrationOrder.size();
    if (n == 0) {
        return std::vector<std::shared_ptr<SubsystemEntry>>{};
    }

    std::unordered_map<std::type_index, std::size_t> typeToIdx;
    typeToIdx.reserve(n);
    std::vector<std::shared_ptr<SubsystemEntry>> entries;
    entries.reserve(n);

    for (const auto& type: mRegistrationOrder) {
        if (auto entry = findEntryLocked(type)) {
            typeToIdx.emplace(type, entries.size());
            entries.push_back(std::move(entry));
        }
    }

    std::vector<std::vector<std::size_t>> dependents(entries.size());
    std::vector<std::size_t>              indegree(entries.size(), 0);

    for (std::size_t i = 0; i < entries.size(); ++i) {
        for (const auto& depType: entries[i]->dependencies) {
            const auto depIt = typeToIdx.find(depType);
            if (depIt == typeToIdx.end()) {
                return Unexpected(ErrorCategory::Module,
                                  CommonErrorCode::NotFound,
                                  std::format("Subsystem '{}' depends on unregistered subsystem '{}'",
                                              entries[i]->subsystemName,
                                              depType.name()));
            }
            if (depIt->second == i) {
                return Unexpected(ErrorCategory::Module,
                                  CommonErrorCode::InvalidState,
                                  std::format("Subsystem '{}' cannot depend on itself", entries[i]->subsystemName));
            }
            dependents[depIt->second].push_back(i);
            ++indegree[i];
        }
    }

    std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<>> ready;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (indegree[i] == 0) {
            ready.push(i);
        }
    }

    std::vector<std::shared_ptr<SubsystemEntry>> ordered;
    ordered.reserve(entries.size());
    while (!ready.empty()) {
        const std::size_t idx = ready.top();
        ready.pop();
        ordered.push_back(entries[idx]);
        for (const std::size_t next: dependents[idx]) {
            if (--indegree[next] == 0) {
                ready.push(next);
            }
        }
    }

    if (ordered.size() != entries.size()) {
        return Unexpected(
                ErrorCategory::Module, CommonErrorCode::InvalidState, "Subsystem dependency graph contains a cycle");
    }

    if (reverse) {
        std::ranges::reverse(ordered);
    }
    return ordered;
}

auto SubsystemManager::loadEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void> {
    if (!entry) {
        return Unexpected(ErrorCategory::Module, CommonErrorCode::NotFound, "Subsystem was not found");
    }
    if (!entry->isLoaded()) {
        try {
            if (auto result = entry->load(); !result) {
                return result;
            }
        } catch (const Exception& e) {
            return Unexpected(e.error());
        } catch (...) {
            return Unexpected(FromCurrentException(ErrorCategory::Module));
        }
    }
    return {};
}

auto SubsystemManager::unloadEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void> {
    if (!entry) {
        return Unexpected(ErrorCategory::Module, CommonErrorCode::NotFound, "Subsystem was not found");
    }
    if (entry->isLoaded()) {
        try {
            return entry->unload();
        } catch (const Exception& e) {
            return Unexpected(e.error());
        } catch (...) {
            return Unexpected(FromCurrentException(ErrorCategory::Module));
        }
    }
    return {};
}

auto SubsystemManager::enableEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void> {
    if (!entry) {
        return Unexpected(ErrorCategory::Module, CommonErrorCode::NotFound, "Subsystem was not found");
    }
    if (!entry->isLoaded()) {
        if (auto result = loadEntry(entry); !result) {
            return result;
        }
    }
    if (!entry->isEnabled()) {
        try {
            return entry->enable();
        } catch (const Exception& e) {
            return Unexpected(e.error());
        } catch (...) {
            return Unexpected(FromCurrentException(ErrorCategory::Module));
        }
    }
    return {};
}

auto SubsystemManager::disableEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void> {
    if (!entry) {
        return Unexpected(ErrorCategory::Module, CommonErrorCode::NotFound, "Subsystem was not found");
    }
    if (entry->isEnabled()) {
        try {
            return entry->disable();
        } catch (const Exception& e) {
            return Unexpected(e.error());
        } catch (...) {
            return Unexpected(FromCurrentException(ErrorCategory::Module));
        }
    }
    return {};
}

} // namespace CloverNT::Core::Subsystems
