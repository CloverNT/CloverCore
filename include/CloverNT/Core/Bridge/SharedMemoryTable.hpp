#pragma once

#include <CloverNT/API/Bridge.hpp>

#include <cstddef>
#include <map>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::Subsystems {

struct InspectSharedMemoryEntry {
    std::string        name;
    std::string        ownerKey;
    Bridge::Visibility visibility{Bridge::Visibility::Private};
    std::size_t        byteLength{0};
};

class SharedMemoryTable final {
public:
    [[nodiscard]] auto open(std::string_view                   callerOwnerKey,
                            std::string_view                   targetPlugin,
                            std::string_view                   name,
                            std::size_t                        byteLength,
                            const Bridge::SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer>;

    bool close(std::string_view callerOwnerKey, std::string_view name) noexcept;
    void clearPlugin(std::string_view ownerKey);
    void clearAll() noexcept;

    [[nodiscard]] auto inspect() const -> std::map<std::string, std::vector<InspectSharedMemoryEntry>, std::less<>>;

private:
    struct Entry {
        std::string         ownerKey;
        Bridge::Visibility  visibility{Bridge::Visibility::Private};
        Reflect::ByteBuffer buffer;
    };

    using NamespaceMap = std::map<std::string, Entry, std::less<>>;

    mutable std::shared_mutex                        mMutex;
    std::map<std::string, NamespaceMap, std::less<>> mNamespaces;
};

} // namespace CloverNT::Core::Subsystems
