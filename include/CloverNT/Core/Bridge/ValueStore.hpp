#pragma once

#include <CloverNT/API/Bridge.hpp>

#include <map>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Subsystems {

struct InspectExposedValue {
    std::string        name;
    std::string        ownerKey;
    Bridge::Visibility visibility{Bridge::Visibility::Private};
};

class ValueStore final {
public:
    [[nodiscard]] auto expose(std::string_view             callerOwnerKey,
                              std::string_view             name,
                              Reflect::BridgeValue         value,
                              const Bridge::ExposeOptions& options) -> Expected<void>;

    bool unexpose(std::string_view callerOwnerKey, std::string_view name) noexcept;
    [[nodiscard]] bool
    has(std::string_view callerOwnerKey, std::string_view targetPlugin, std::string_view name) const noexcept;
    [[nodiscard]] auto get(std::string_view callerOwnerKey, std::string_view targetPlugin, std::string_view name) const
            -> Expected<Reflect::BridgeValue>;

    void clearPlugin(std::string_view ownerKey);
    void clearAll() noexcept;

    [[nodiscard]] auto inspect() const -> std::map<std::string, std::vector<InspectExposedValue>, std::less<>>;

private:
    struct Entry {
        std::string          ownerKey;
        Bridge::Visibility   visibility{Bridge::Visibility::Private};
        Reflect::BridgeValue value;
    };

    using NamespaceMap = std::map<std::string, Entry, std::less<>>;

    mutable std::shared_mutex                        mMutex;
    std::map<std::string, NamespaceMap, std::less<>> mNamespaces;
};

} // namespace CloverNT::Core::Subsystems
