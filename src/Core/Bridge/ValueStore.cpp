#include <CloverNT/Core/Bridge/BridgeCommon.hpp>
#include <CloverNT/Core/Bridge/ValueStore.hpp>

#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

auto ValueStore::expose(const std::string_view               callerOwnerKey,
                        const std::string_view               name,
                        Reflect::BridgeValue                 value,
                        const Bridge::ExposeOptions& options) -> Expected<void> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return valid;
    }
    const auto owner   = EffectiveOwnerKey(callerOwnerKey);
    const auto logical = LogicalPluginOf(owner);

    std::unique_lock lock(mMutex);
    auto&            ns = mNamespaces[logical];
    if (!options.overwrite && ns.contains(name)) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointAlreadyExists,
                                         "exposed value '" + std::string(name) + "' already exists in plugin '" +
                                                 logical + "'");
    }
    ns.insert_or_assign(std::string(name),
                        Entry{
                                .ownerKey   = owner,
                                .visibility = options.visibility,
                                .value      = std::move(value),
                        });
    return {};
}

bool ValueStore::unexpose(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
    const auto logical = LogicalPluginOf(EffectiveOwnerKey(callerOwnerKey));

    std::unique_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(logical);
    if (nsIt == mNamespaces.end()) {
        return false;
    }
    const auto it = nsIt->second.find(name);
    if (it == nsIt->second.end()) {
        return false;
    }
    nsIt->second.erase(it);
    if (nsIt->second.empty()) {
        mNamespaces.erase(nsIt);
    }
    return true;
}

bool ValueStore::has(const std::string_view callerOwnerKey,
                     const std::string_view targetPlugin,
                     const std::string_view name) const noexcept {
    const auto targetLogical = ResolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return false;
    }
    const auto it = nsIt->second.find(name);
    if (it == nsIt->second.end()) {
        return false;
    }
    return CanCallerAccess(callerOwnerKey, targetLogical, it->second.visibility);
}

auto ValueStore::get(const std::string_view callerOwnerKey,
                     const std::string_view targetPlugin,
                     const std::string_view name) const -> Expected<Reflect::BridgeValue> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    const auto targetLogical = ResolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    std::shared_lock lock(mMutex);
    const auto       nsIt = mNamespaces.find(targetLogical);
    if (nsIt == mNamespaces.end()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "exposed value '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    const auto it = nsIt->second.find(name);
    if (it == nsIt->second.end()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "exposed value '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    if (!CanCallerAccess(callerOwnerKey, targetLogical, it->second.visibility)) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "exposed value '" + std::string(name) + "' in plugin '" + targetLogical +
                                                 "' is private");
    }
    return it->second.value;
}

void ValueStore::clearPlugin(const std::string_view ownerKey) {
    if (ownerKey.empty()) {
        return;
    }
    std::unique_lock lock(mMutex);
    for (auto nsIt = mNamespaces.begin(); nsIt != mNamespaces.end();) {
        std::erase_if(nsIt->second,
                      [&](const auto& kv) { return OwnerMatchesClearTarget(kv.second.ownerKey, ownerKey); });
        if (nsIt->second.empty()) {
            nsIt = mNamespaces.erase(nsIt);
        } else {
            ++nsIt;
        }
    }
}

void ValueStore::clearAll() noexcept {
    std::unique_lock lock(mMutex);
    mNamespaces.clear();
}

auto ValueStore::inspect() const -> std::map<std::string, std::vector<InspectExposedValue>, std::less<>> {
    std::shared_lock                                                    lock(mMutex);
    std::map<std::string, std::vector<InspectExposedValue>, std::less<>> out;
    for (const auto& [plugin, ns]: mNamespaces) {
        auto& list = out[plugin];
        list.reserve(ns.size());
        for (const auto& [name, entry]: ns) {
            list.push_back(InspectExposedValue{
                    .name       = name,
                    .ownerKey   = entry.ownerKey,
                    .visibility = entry.visibility,
            });
        }
    }
    return out;
}

} // namespace CloverNT::Core::Subsystems
