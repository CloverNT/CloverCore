#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/Manifest.hpp>

namespace CloverNT::Plugin {

namespace Detail {
    struct PluginAccess;
} // namespace Detail

enum class PluginState {
    Unloaded,
    Loading,
    Loaded,
    Unloading,
    Failed,
};

class CloverNT_API Plugin {
public:
    explicit Plugin(Manifest manifest, bool unloadable, bool builtin = false);
    virtual ~Plugin();

    Plugin(Plugin const&)            = delete;
    Plugin& operator=(Plugin const&) = delete;
    Plugin(Plugin&&)                 = delete;
    Plugin& operator=(Plugin&&)      = delete;

    [[nodiscard]] auto manifest() const noexcept -> Manifest const&;
    [[nodiscard]] auto name() const noexcept -> std::string_view;
    [[nodiscard]] auto type() const noexcept -> std::string_view;
    [[nodiscard]] bool isUnloadable() const noexcept;
    [[nodiscard]] bool isBuiltin() const noexcept;
    [[nodiscard]] auto state() const noexcept -> PluginState;
    [[nodiscard]] auto ownerKey() const -> std::string;

    void setOwnerKey(std::string ownerKey) const;
    void clearOwnerKey() const noexcept;

protected:
    void setState(PluginState state) noexcept;
    void setUnloadable(bool unloadable) noexcept;

private:
    Manifest                 mManifest;
    bool                     mUnloadable{false};
    bool                     mBuiltin{false};
    std::atomic<PluginState> mState{PluginState::Unloaded};
    mutable std::mutex       mOwnerKeyMutex;
    mutable std::string      mOwnerKey;

    friend class PluginManager;
    friend struct Detail::PluginAccess;
};

using PluginPtr = std::shared_ptr<Plugin>;

} // namespace CloverNT::Plugin
