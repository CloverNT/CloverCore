#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>

#include <atomic>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace CloverNT::Plugin {

namespace {

    struct OwnerKeyRegistry {
        std::mutex                                     mutex;
        std::unordered_map<Plugin const*, std::string> keys;
    };

    auto ownerKeyRegistry() -> OwnerKeyRegistry& {
        static auto* const reg = new OwnerKeyRegistry();
        return *reg;
    }

} // namespace

namespace Detail {

    void setOwnerKey(Plugin const* plugin, std::string ownerKey) {
        if (plugin == nullptr) {
            return;
        }
        auto& [mutex, keys] = ownerKeyRegistry();
        std::lock_guard lock(mutex);
        if (ownerKey.empty()) {
            keys.erase(plugin);
        } else {
            keys[plugin] = std::move(ownerKey);
        }
    }

    void clearOwnerKey(Plugin const* plugin) noexcept {
        if (plugin == nullptr) {
            return;
        }
        try {
            auto& [mutex, keys] = ownerKeyRegistry();
            std::lock_guard lock(mutex);
            keys.erase(plugin);
        } catch (...) {}
    }

    auto ownerKeyOf(Plugin const& plugin) -> std::string {
        {
            auto& [mutex, keys] = ownerKeyRegistry();
            std::lock_guard lock(mutex);
            if (const auto it = keys.find(&plugin); it != keys.end() && !it->second.empty()) {
                return it->second;
            }
        }
        return std::string(plugin.name());
    }

} // namespace Detail

Plugin::Plugin(Manifest manifest, const bool unloadable, const bool builtin)
    : mManifest(std::move(manifest)), mUnloadable(unloadable), mBuiltin(builtin) {}

Plugin::~Plugin() {
    Detail::clearOwnerKey(this);
}

auto Plugin::manifest() const noexcept -> Manifest const& {
    return mManifest;
}

auto Plugin::name() const noexcept -> std::string_view {
    return mManifest.name;
}

auto Plugin::type() const noexcept -> std::string_view {
    return mManifest.type;
}
bool Plugin::isUnloadable() const noexcept {
    return mUnloadable;
}

bool Plugin::isBuiltin() const noexcept {
    return mBuiltin;
}

auto Plugin::state() const noexcept -> PluginState {
    return mState.load(std::memory_order_acquire);
}

void Plugin::setState(const PluginState state) noexcept {
    mState.store(state, std::memory_order_release);
}

void Plugin::setUnloadable(const bool unloadable) noexcept {
    mUnloadable = unloadable;
}

} // namespace CloverNT::Plugin
