#include <CloverNT/API/Buffer/Buffer.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Buffer {

namespace {

    constexpr std::align_val_t kHostBufferAlignment{64};

    std::atomic<Detail::BufferSandboxAllocFn> gSandboxAllocFn{nullptr};

    class HostBufferBlock final : public BufferControlBlock {
    public:
        HostBufferBlock(const std::size_t byteLength, const bool shared) : mSize(byteLength), mShared(shared) {
            if (byteLength > 0) {
                mData = static_cast<std::byte*>(operator new(byteLength, kHostBufferAlignment));
                std::memset(mData, 0, byteLength);
            }
        }

        ~HostBufferBlock() override {
            if (mData != nullptr) {
                operator delete(mData, kHostBufferAlignment);
                mData = nullptr;
            }
        }

        [[nodiscard]] auto data() noexcept -> std::byte* override {
            return mData;
        }

        [[nodiscard]] auto size() const noexcept -> std::size_t override {
            return mSize;
        }

        [[nodiscard]] auto mode() const noexcept -> BufferBackingMode override {
            return BufferBackingMode::HostAllocated;
        }

        [[nodiscard]] bool isShared() const noexcept override {
            return mShared;
        }

    private:
        std::byte*  mData{};
        std::size_t mSize{};
        bool        mShared{false};
    };

    class ExternalBufferBlock final : public BufferControlBlock {
    public:
        ExternalBufferBlock(void*                       rawData,
                            const std::size_t           byteLength,
                            ByteBuffer::ExternalDeleter deleter,
                            const bool                  readOnly,
                            std::string                 ownerPlugin)
            : mData(static_cast<std::byte*>(rawData)),
              mSize(byteLength),
              mReadOnly(readOnly),
              mOwnerPlugin(std::move(ownerPlugin)),
              mDeleter(std::move(deleter)) {}

        ~ExternalBufferBlock() override {
            revoke();
        }

        [[nodiscard]] auto data() noexcept -> std::byte* override {
            if (!mAlive.load(std::memory_order_acquire)) {
                return nullptr;
            }
            return mData.load(std::memory_order_acquire);
        }

        [[nodiscard]] auto size() const noexcept -> std::size_t override {
            return mAlive.load(std::memory_order_acquire) ? mSize : 0;
        }

        [[nodiscard]] auto mode() const noexcept -> BufferBackingMode override {
            return BufferBackingMode::ExternalOwned;
        }

        [[nodiscard]] bool isReadOnly() const noexcept override {
            return mReadOnly;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mAlive.load(std::memory_order_acquire);
        }

        [[nodiscard]] auto ownerPlugin() const noexcept -> std::string_view override {
            return mOwnerPlugin;
        }

        auto addRevokeHook(const std::function<void()>& hook) -> std::uint64_t override {
            if (!hook) {
                return 0;
            }
            {
                std::lock_guard lock(mMutex);
                if (mAlive.load(std::memory_order_acquire)) {
                    const auto token = mNextHookToken++;
                    mRevokeHooks.emplace_back(token, hook);
                    return token;
                }
            }
            try {
                hook();
            } catch (...) {}
            return 0;
        }

        void removeRevokeHook(const std::uint64_t token) noexcept override {
            if (token == 0) {
                return;
            }
            std::lock_guard lock(mMutex);
            std::erase_if(mRevokeHooks, [token](const auto& item) { return item.first == token; });
        }

        void revoke() noexcept override {
            if (!mAlive.exchange(false, std::memory_order_acq_rel)) {
                return;
            }
            std::byte*                  ptr = mData.exchange(nullptr, std::memory_order_acq_rel);
            ByteBuffer::ExternalDeleter deleter;
            std::vector<std::pair<std::uint64_t, std::function<void()>>> hooks;
            {
                std::lock_guard lock(mMutex);
                deleter = std::move(mDeleter);
                hooks.swap(mRevokeHooks);
            }
            for (auto& [token, hook]: hooks) {
                (void) token;
                try {
                    hook();
                } catch (...) {}
            }
            if (deleter) {
                try {
                    deleter(ptr, mSize);
                } catch (...) {}
            }
        }

    private:
        std::atomic<std::byte*>                                      mData{};
        std::size_t                                                  mSize{};
        bool                                                         mReadOnly{false};
        std::string                                                  mOwnerPlugin;
        std::atomic<bool>                                            mAlive{true};
        std::mutex                                                   mMutex;
        ByteBuffer::ExternalDeleter                                  mDeleter;
        std::uint64_t                                                mNextHookToken{1};
        std::vector<std::pair<std::uint64_t, std::function<void()>>> mRevokeHooks;
    };

    class PluginBufferRegistry final {
    public:
        static auto instance() -> PluginBufferRegistry& {
            static PluginBufferRegistry reg;
            return reg;
        }

        void registerBlock(const std::string_view pluginName, std::weak_ptr<BufferControlBlock> block) {
            const std::string key = pluginName.empty() ? "CloverCore" : std::string(pluginName);
            std::lock_guard   lock(mMutex);
            auto&             vec = mBlocks[key];
            if (vec.size() >= 64) {
                std::erase_if(vec, [](const auto& w) { return w.expired(); });
            }
            vec.push_back(std::move(block));
        }

        void revokePlugin(const std::string_view pluginName) noexcept {
            if (pluginName.empty()) {
                return;
            }
            const bool matchPrefix = pluginName.find(Plugin::Detail::kSubUnitSeparator) == std::string_view::npos;
            std::vector<std::weak_ptr<BufferControlBlock>> doomed;
            {
                std::lock_guard lock(mMutex);
                for (auto it = mBlocks.begin(); it != mBlocks.end();) {
                    const std::string_view key      = it->first;
                    const bool             exact    = key == pluginName;
                    const bool             subMatch = matchPrefix && Plugin::Detail::LogicalNameOf(key) == pluginName;
                    if (exact || subMatch) {
                        for (auto& w: it->second) {
                            doomed.push_back(std::move(w));
                        }
                        it = mBlocks.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const auto& weakBlock: doomed) {
                if (const auto block = weakBlock.lock()) {
                    block->revoke();
                }
            }
        }

        void revokeAll() noexcept {
            std::vector<std::weak_ptr<BufferControlBlock>> doomed;
            {
                std::lock_guard lock(mMutex);
                for (auto& vec: mBlocks | std::views::values) {
                    for (auto& w: vec) {
                        doomed.push_back(std::move(w));
                    }
                }
                mBlocks.clear();
            }
            for (const auto& weakBlock: doomed) {
                if (const auto block = weakBlock.lock()) {
                    block->revoke();
                }
            }
        }

    private:
        std::mutex                                                                         mMutex;
        std::map<std::string, std::vector<std::weak_ptr<BufferControlBlock>>, std::less<>> mBlocks;
    };

} // namespace

auto ByteBuffer::allocate(const std::size_t byteLength) -> ByteBuffer {
    if (const auto allocFn = gSandboxAllocFn.load(std::memory_order_acquire); allocFn != nullptr) {
        if (auto sandboxBlock = allocFn(byteLength, false)) {
            return ByteBuffer{std::move(sandboxBlock), 0, byteLength, false};
        }
    }
    return ByteBuffer{std::make_shared<HostBufferBlock>(byteLength, false), 0, byteLength, false};
}

auto ByteBuffer::allocateShared(const std::size_t byteLength) -> ByteBuffer {
    if (const auto allocFn = gSandboxAllocFn.load(std::memory_order_acquire); allocFn != nullptr) {
        if (auto sandboxBlock = allocFn(byteLength, true)) {
            return ByteBuffer{std::move(sandboxBlock), 0, byteLength, false};
        }
    }
    return ByteBuffer{std::make_shared<HostBufferBlock>(byteLength, true), 0, byteLength, false};
}

auto ByteBuffer::copyOf(const std::span<const std::byte> bytes) -> ByteBuffer {
    auto out = allocate(bytes.size());
    if (!bytes.empty()) {
        if (auto* dst = out.writableData(); dst != nullptr) {
            std::memcpy(dst, bytes.data(), bytes.size());
        }
    }
    return out;
}

auto ByteBuffer::copyOf(const std::span<const std::uint8_t> bytes) -> ByteBuffer {
    return copyOf(std::span{reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()});
}

auto ByteBuffer::wrapExternal(void* data, const std::size_t byteLength, ExternalDeleter deleter, const bool readOnly)
        -> ByteBuffer {
    if (data == nullptr || byteLength == 0) {
        if (deleter) {
            try {
                deleter(data, byteLength);
            } catch (...) {}
        }
        return ByteBuffer{};
    }
    std::string owner = Reflect::CurrentOwnerPluginName();
    auto        block = std::make_shared<ExternalBufferBlock>(data, byteLength, std::move(deleter), readOnly, owner);
    Detail::RegisterPluginBufferBlock(owner, block);
    return ByteBuffer{std::move(block), 0, byteLength, readOnly};
}

namespace Detail {

    void SetBufferSandboxAllocator(const BufferSandboxAllocFn fn) noexcept {
        gSandboxAllocFn.store(fn, std::memory_order_release);
    }

    void RegisterPluginBufferBlock(const std::string_view pluginName, std::weak_ptr<BufferControlBlock> block) {
        PluginBufferRegistry::instance().registerBlock(pluginName, std::move(block));
    }

    void RevokePluginBufferBlocks(const std::string_view pluginName) noexcept {
        PluginBufferRegistry::instance().revokePlugin(pluginName);
    }

    void RevokeAllPluginBufferBlocks() noexcept {
        PluginBufferRegistry::instance().revokeAll();
    }

} // namespace Detail

} // namespace CloverNT::Buffer
