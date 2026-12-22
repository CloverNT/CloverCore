#include <CloverNT/Core/Bridge/BridgeCommon.hpp>
#include <CloverNT/Core/Bridge/SharedMemoryTable.hpp>

#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

auto SharedMemoryTable::open(const std::string_view                     callerOwnerKey,
                             const std::string_view                     targetPlugin,
                             const std::string_view                     name,
                             const std::size_t                          byteLength,
                             const Bridge::SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer> {
    if (auto valid = ValidateEndpointName(name); !valid) {
        return Unexpected(std::move(valid).error());
    }
    const auto owner         = EffectiveOwnerKey(callerOwnerKey);
    const auto callerLogical = LogicalPluginOf(owner);
    const auto targetLogical = ResolveTargetLogicalPlugin(callerOwnerKey, targetPlugin);

    {
        std::shared_lock lock(mMutex);
        if (const auto nsIt = mNamespaces.find(targetLogical); nsIt != mNamespaces.end()) {
            if (const auto shmIt = nsIt->second.find(name); shmIt != nsIt->second.end()) {
                if (!CanCallerAccess(callerOwnerKey, targetLogical, shmIt->second.visibility)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                                     "shared memory '" + std::string(name) + "' in plugin '" +
                                                             targetLogical + "' is private");
                }
                if (byteLength != 0 && shmIt->second.buffer.size() != byteLength) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                                     "shared memory '" + std::string(name) +
                                                             "' already exists with size " +
                                                             std::to_string(shmIt->second.buffer.size()) +
                                                             " (requested " + std::to_string(byteLength) + ")");
                }
                return shmIt->second.buffer;
            }
        }
    }

    if (!options.create) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::EndpointNotFound,
                                         "shared memory '" + std::string(name) + "' not found in plugin '" +
                                                 targetLogical + "'");
    }
    if (callerLogical != "CloverCore" && callerLogical != targetLogical) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::PermissionDenied,
                                         "plugin '" + callerLogical + "' cannot create shared memory inside peer '" +
                                                 targetLogical + "'");
    }

    auto allocated = Reflect::ByteBuffer::allocateShared(byteLength);
    if (byteLength > 0 && !allocated.valid()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                         "failed to allocate shared memory '" + std::string(name) + "'");
    }

    std::unique_lock lock(mMutex);
    auto&            ns = mNamespaces[targetLogical];
    if (const auto raceIt = ns.find(name); raceIt != ns.end()) {
        if (byteLength != 0 && raceIt->second.buffer.size() != byteLength) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                             "shared memory '" + std::string(name) + "' size mismatch");
        }
        return raceIt->second.buffer;
    }

    ns.emplace(std::string(name),
               Entry{
                       .ownerKey   = owner,
                       .visibility = options.visibility,
                       .buffer     = allocated,
               });
    return allocated;
}

bool SharedMemoryTable::close(const std::string_view callerOwnerKey, const std::string_view name) noexcept {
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

void SharedMemoryTable::clearPlugin(const std::string_view ownerKey) {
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

void SharedMemoryTable::clearAll() noexcept {
    std::unique_lock lock(mMutex);
    mNamespaces.clear();
}

auto SharedMemoryTable::inspect() const -> std::map<std::string, std::vector<InspectSharedMemoryEntry>, std::less<>> {
    std::shared_lock                                                       lock(mMutex);
    std::map<std::string, std::vector<InspectSharedMemoryEntry>, std::less<>> out;
    for (const auto& [plugin, ns]: mNamespaces) {
        auto& list = out[plugin];
        list.reserve(ns.size());
        for (const auto& [name, entry]: ns) {
            list.push_back(InspectSharedMemoryEntry{
                    .name       = name,
                    .ownerKey   = entry.ownerKey,
                    .visibility = entry.visibility,
                    .byteLength = entry.buffer.size(),
            });
        }
    }
    return out;
}

} // namespace CloverNT::Core::Subsystems
