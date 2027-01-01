#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Subsystems/ISubsystem.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

template <class... Deps>
[[nodiscard]] auto SubsystemDeps() -> std::vector<std::type_index> {
    return {std::type_index(typeid(Deps))...};
}

template <typename T>
class SubsystemRef {
public:
    explicit SubsystemRef(std::shared_ptr<T> ptr) noexcept : mPtr(std::move(ptr)) {}

    [[nodiscard]] auto get() const noexcept -> T& {
        return *mPtr;
    }
    [[nodiscard]] auto operator->() const noexcept -> T* {
        return mPtr.get();
    }
    [[nodiscard]] auto operator*() const noexcept -> T& {
        return *mPtr;
    }
    [[nodiscard]] auto shared() const noexcept -> std::shared_ptr<T> const& {
        return mPtr;
    }

private:
    std::shared_ptr<T> mPtr;
};

class CloverNT_API SubsystemManager {
public:
    SubsystemManager();
    ~SubsystemManager();
    SubsystemManager(SubsystemManager const&)            = delete;
    SubsystemManager& operator=(SubsystemManager const&) = delete;

    using SubsystemFactory = std::function<std::unique_ptr<ISubsystem>()>;

    struct SubsystemStatus {
        std::string name;
        std::string description;
        bool        loaded{};
        bool        enabled{};
    };

    [[nodiscard]] static auto getInstance() -> SubsystemManager&;

    [[nodiscard]] auto initialize() -> Expected<bool>;
    [[nodiscard]] auto destroy() -> Expected<void>;

    template <typename T>
    [[nodiscard]] auto registerSubsystem(std::string                  name,
                                         std::string                  description,
                                         std::vector<std::type_index> dependencies = {}) -> Expected<void> {
        return registerSubsystem<T>(
                std::move(name), std::move(description), [] { return std::make_unique<T>(); }, std::move(dependencies));
    }

    template <typename T>
    [[nodiscard]] auto registerSubsystem(std::string                  name,
                                         std::string                  description,
                                         SubsystemFactory             factory,
                                         std::vector<std::type_index> dependencies = {}) -> Expected<void> {
        static_assert(std::is_base_of_v<ISubsystem, T>, "Registered subsystem must inherit from ISubsystem");

        std::lock_guard lock(mMutex);
        const auto      type = std::type_index(typeid(T));
        if (mSubsystems.contains(type)) {
            return Unexpected(ErrorCategory::Module,
                              CommonErrorCode::AlreadyExists,
                              "Subsystem type already registered: " + std::string(type.name()));
        }

        auto [nameIt, inserted] = mNameIndex.try_emplace(name, type);
        if (!inserted) {
            return Unexpected(
                    ErrorCategory::Module, CommonErrorCode::AlreadyExists, "Subsystem already registered: " + name);
        }

        try {
            const auto orderIndex = mRegistrationOrder.size();
            mSubsystems.emplace(type,
                                std::make_shared<SubsystemEntry>(std::move(factory),
                                                                 std::move(name),
                                                                 std::move(description),
                                                                 std::move(dependencies),
                                                                 orderIndex));
            mRegistrationOrder.push_back(type);
        } catch (...) {
            mSubsystems.erase(type);
            mNameIndex.erase(nameIt);
            return Unexpected(FromCurrentException(ErrorCategory::Module));
        }
        return {};
    }

    [[nodiscard]] auto loadAll() -> Expected<void>;
    [[nodiscard]] auto enableAll() -> Expected<void>;
    [[nodiscard]] auto disableAll() -> Expected<void>;
    [[nodiscard]] auto unloadAll() -> Expected<void>;

    template <typename T>
    [[nodiscard]] auto loadSubsystem() -> Expected<void> {
        std::shared_ptr<SubsystemEntry> entry;
        {
            std::lock_guard lock(mMutex);
            entry = findEntryLocked(std::type_index(typeid(T)));
        }
        return loadEntry(entry);
    }

    [[nodiscard]] auto loadSubsystem(std::string_view name) -> Expected<void>;

    template <typename T>
    [[nodiscard]] auto enableSubsystem() -> Expected<void> {
        std::shared_ptr<SubsystemEntry> entry;
        {
            std::lock_guard lock(mMutex);
            entry = findEntryLocked(std::type_index(typeid(T)));
        }
        return enableEntry(entry);
    }

    [[nodiscard]] auto enableSubsystem(std::string_view name) -> Expected<void>;

    template <typename T>
    [[nodiscard]] auto disableSubsystem() -> Expected<void> {
        std::shared_ptr<SubsystemEntry> entry;
        {
            std::lock_guard lock(mMutex);
            entry = findEntryLocked(std::type_index(typeid(T)));
        }
        return disableEntry(entry);
    }

    [[nodiscard]] auto disableSubsystem(std::string_view name) -> Expected<void>;

    template <typename T>
    [[nodiscard]] auto unloadSubsystem() -> Expected<void> {
        std::shared_ptr<SubsystemEntry> entry;
        {
            std::lock_guard lock(mMutex);
            entry = findEntryLocked(std::type_index(typeid(T)));
        }
        return unloadEntry(entry);
    }

    [[nodiscard]] auto unloadSubsystem(std::string_view name) -> Expected<void>;

    template <typename T>
    [[nodiscard]] auto getSubsystem() const -> std::shared_ptr<T> {
        std::shared_ptr<SubsystemEntry> entry;
        {
            std::lock_guard lock(mMutex);
            entry = findEntryLocked(std::type_index(typeid(T)));
        }
        if (!entry) {
            return nullptr;
        }
        return std::static_pointer_cast<T>(entry->get());
    }

    template <typename T>
    [[nodiscard]] auto requireSubsystem() const -> Expected<SubsystemRef<T>> {
        auto sub = getSubsystem<T>();
        if (!sub) {
            return Unexpected(ErrorCategory::Module,
                              CommonErrorCode::NotLoaded,
                              "Subsystem is not loaded: " + std::string(typeid(T).name()));
        }
        return SubsystemRef<T>(std::move(sub));
    }

    [[nodiscard]] auto subsystems() const -> std::vector<SubsystemStatus>;
    [[nodiscard]] auto subsystemInfo(std::string_view name) const -> std::optional<SubsystemStatus>;

private:
    struct CloverNT_API SubsystemEntry final {
        SubsystemFactory             factory;
        std::string                  subsystemName;
        std::string                  subsystemDescription;
        std::vector<std::type_index> dependencies;
        std::size_t                  orderIndex{};

        mutable std::mutex          instanceMutex;
        std::shared_ptr<ISubsystem> instance;
        std::mutex                  lifecycleMutex;

        SubsystemEntry(SubsystemFactory             fac,
                       std::string                  name,
                       std::string                  description,
                       std::vector<std::type_index> deps,
                       const std::size_t            index)
            : factory(std::move(fac)),
              subsystemName(std::move(name)),
              subsystemDescription(std::move(description)),
              dependencies(std::move(deps)),
              orderIndex(index) {}

        [[nodiscard]] auto load() -> Expected<void>;
        [[nodiscard]] auto unload() -> Expected<void>;
        [[nodiscard]] auto enable() -> Expected<void>;
        [[nodiscard]] auto disable() -> Expected<void>;

        [[nodiscard]] bool isLoaded() const;
        [[nodiscard]] bool isEnabled() const;
        [[nodiscard]] auto get() const -> std::shared_ptr<ISubsystem>;

    private:
        [[nodiscard]] auto disableLocked() -> Expected<void>;
    };

    [[nodiscard]] auto findEntryLocked(std::type_index const& type) const -> std::shared_ptr<SubsystemEntry>;
    [[nodiscard]] auto findEntryLocked(std::string_view name) const -> std::shared_ptr<SubsystemEntry>;
    [[nodiscard]] auto resolveOrderLocked(bool reverse) const -> Expected<std::vector<std::shared_ptr<SubsystemEntry>>>;

    [[nodiscard]] static auto loadEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void>;
    [[nodiscard]] static auto unloadEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void>;
    [[nodiscard]] static auto enableEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void>;
    [[nodiscard]] static auto disableEntry(std::shared_ptr<SubsystemEntry> const& entry) -> Expected<void>;

    bool                                                                 mInitialized{false};
    bool                                                                 mDestroyed{false};
    bool                                                                 mDestroying{false};
    std::unordered_map<std::type_index, std::shared_ptr<SubsystemEntry>> mSubsystems;
    ::CloverNT::Utils::StringMap<std::type_index>                        mNameIndex;
    std::vector<std::type_index>                                         mRegistrationOrder;
    mutable std::mutex                                                   mMutex;
};

} // namespace CloverNT::Core::Subsystems
