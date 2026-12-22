#pragma once

#include <CloverNT/API/Buffer/Buffer.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>

#include <atomic>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Reflect {
struct ClassDescriptor;
}

namespace CloverNT::Bridge {

class CloverNT_API RevocableObjectCell final : public std::enable_shared_from_this<RevocableObjectCell> {
public:
    struct PinnedAccess {
        Plugin::PluginActivity::Guard guard;
        std::shared_ptr<void>         instance;
        void*                         rawPtr{};

        [[nodiscard]] explicit operator bool() const noexcept {
            return rawPtr != nullptr;
        }
    };

    [[nodiscard]] static auto create(std::shared_ptr<void>                   instance,
                                     void*                                   rawPtr,
                                     const Reflect::ClassDescriptor*         descriptor,
                                     bool                                    isConst,
                                     std::string                             ownerPlugin,
                                     std::shared_ptr<Plugin::PluginActivity> activity,
                                     std::string typeName = {}) -> std::shared_ptr<RevocableObjectCell>;

    RevocableObjectCell(std::shared_ptr<void>                   instance,
                        void*                                   rawPtr,
                        const Reflect::ClassDescriptor*         descriptor,
                        bool                                    isConst,
                        std::string                             ownerPlugin,
                        std::shared_ptr<Plugin::PluginActivity> activity,
                        std::string                             typeName = {});
    RevocableObjectCell(const RevocableObjectCell&)            = delete;
    RevocableObjectCell& operator=(const RevocableObjectCell&) = delete;

    [[nodiscard]] auto descriptor() const noexcept -> const Reflect::ClassDescriptor* {
        return mDescriptor.load(std::memory_order_acquire);
    }

    [[nodiscard]] auto typeName() const noexcept -> std::string_view {
        return mTypeName;
    }

    [[nodiscard]] bool isConst() const noexcept {
        return mIsConst;
    }

    [[nodiscard]] auto ownerPlugin() const noexcept -> std::string_view {
        return mOwnerPlugin;
    }

    [[nodiscard]] auto identityKey() const noexcept -> const void* {
        return mIdentityKey;
    }

    [[nodiscard]] bool alive() const noexcept {
        return !mRevoked.load(std::memory_order_acquire) && (!mActivity || !mActivity->isClosing());
    }

    [[nodiscard]] auto pin() const -> Expected<PinnedAccess>;
    [[nodiscard]] auto shareRaw() const -> std::pair<std::shared_ptr<void>, void*>;
    void               revoke() noexcept;

private:
    std::atomic<const Reflect::ClassDescriptor*> mDescriptor{nullptr};
    std::string                                  mTypeName;
    const void*                                  mIdentityKey{};
    bool                                         mIsConst{false};
    std::string                                  mOwnerPlugin;
    std::shared_ptr<Plugin::PluginActivity>      mActivity;
    std::atomic<bool>                            mRevoked{false};
    mutable std::shared_mutex                    mMutex;
    std::shared_ptr<void>                        mInstance;
    void*                                        mRawPtr{};
};

struct BorrowedObjectHandle {
    void*                                rawPtr{};
    const Reflect::ClassDescriptor*      descriptor{};
    bool                                 isConst{false};
    std::string                          ownerPlugin;
    std::shared_ptr<Buffer::BorrowLease> lease;

    [[nodiscard]] bool alive() const noexcept {
        return rawPtr != nullptr && lease && lease->alive.load(std::memory_order_acquire);
    }
};

CloverNT_API void RegisterPluginObjectCell(std::string_view pluginName, std::weak_ptr<RevocableObjectCell> cell);

} // namespace CloverNT::Bridge
