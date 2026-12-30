#include <CloverNT/Core/Hook/HookTrampolinePool.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#else
    #include <sys/mman.h>
    #include <unistd.h>
    #if defined(CloverNT_SYSTEM_MACOS)
        #include <libkern/OSCacheControl.h>
    #endif
#endif

namespace CloverNT::Core::Hook {
namespace {

    constexpr std::size_t kSlotStrideBytes = 8;

    [[nodiscard]] auto QueryPageSize() noexcept -> std::size_t {
#if defined(CloverNT_SYSTEM_WINDOWS)
        SYSTEM_INFO si{};
        ::GetSystemInfo(&si);
        return si.dwPageSize >= 4096 ? static_cast<std::size_t>(si.dwPageSize) : 4096u;
#else
        const long sz = ::sysconf(_SC_PAGESIZE);
        return sz >= 4096 ? static_cast<std::size_t>(sz) : 4096u;
#endif
    }

    struct RelayBlock final {
        std::uint8_t*     base{nullptr};
        std::size_t       pageSize{0};
        std::size_t       slotCount{0};
        std::vector<bool> occupied;

        RelayBlock()                             = default;
        RelayBlock(const RelayBlock&)            = delete;
        RelayBlock& operator=(const RelayBlock&) = delete;

        ~RelayBlock() noexcept {
            if (base != nullptr) {
#if defined(CloverNT_SYSTEM_WINDOWS)
                ::VirtualFree(base, 0, MEM_RELEASE);
#else
                ::munmap(base, pageSize * 2);
#endif
                base = nullptr;
            }
        }

        [[nodiscard]] auto codeSlot(const std::size_t idx) const noexcept -> std::uint8_t* {
            return base + idx * kSlotStrideBytes;
        }

        [[nodiscard]] auto targetSlot(const std::size_t idx) const noexcept -> void** {
            return reinterpret_cast<void**>(base + pageSize + idx * kSlotStrideBytes);
        }
    };

    [[nodiscard]] auto AllocateRelayBlock() noexcept -> std::unique_ptr<RelayBlock> {
        const std::size_t pageSize = QueryPageSize();
        const std::size_t total    = pageSize * 2;
        if (pageSize < kSlotStrideBytes || pageSize > (1u << 19)) {
            return nullptr;
        }

        std::uint8_t* raw = nullptr;
#if defined(CloverNT_SYSTEM_WINDOWS)
        raw = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, total, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (raw == nullptr) {
            return nullptr;
        }
#else
        void* mapped = ::mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapped == MAP_FAILED) {
            return nullptr;
        }
        raw = static_cast<std::uint8_t*>(mapped);
#endif

        auto block       = std::make_unique<RelayBlock>();
        block->base      = raw;
        block->pageSize  = pageSize;
        block->slotCount = pageSize / kSlotStrideBytes;
        block->occupied.assign(block->slotCount, false);

        std::memset(raw + pageSize, 0, pageSize);

#if defined(CloverNT_ARCH_X64)
        const std::int32_t disp = static_cast<std::int32_t>(pageSize - 6);
        std::uint8_t       stub[8]{0xFF, 0x25, 0x00, 0x00, 0x00, 0x00, 0x90, 0x90};
        std::memcpy(&stub[2], &disp, sizeof(disp));
        for (std::size_t i = 0; i < block->slotCount; ++i) {
            std::memcpy(block->codeSlot(i), stub, sizeof(stub));
        }
#elif defined(CloverNT_ARCH_ARM64)
        const std::uint32_t imm19  = static_cast<std::uint32_t>(pageSize / 4) & 0x7FFFFu;
        const std::uint32_t ldrX16 = 0x58000010u | (imm19 << 5);
        const std::uint32_t brX16  = 0xD61F0200u;
        for (std::size_t i = 0; i < block->slotCount; ++i) {
            auto* dst = block->codeSlot(i);
            std::memcpy(dst, &ldrX16, sizeof(ldrX16));
            std::memcpy(dst + 4, &brX16, sizeof(brX16));
        }
#else
        return nullptr;
#endif

#if defined(CloverNT_SYSTEM_WINDOWS)
        DWORD oldProtect = 0;
        if (::VirtualProtect(raw, pageSize, PAGE_EXECUTE_READ, &oldProtect) == 0) {
            return nullptr;
        }
        ::FlushInstructionCache(::GetCurrentProcess(), raw, pageSize);
#else
        if (::mprotect(raw, pageSize, PROT_READ | PROT_EXEC) != 0) {
            return nullptr;
        }
    #if defined(CloverNT_SYSTEM_MACOS)
        ::sys_icache_invalidate(raw, pageSize);
    #else
        __builtin___clear_cache(reinterpret_cast<char*>(raw), reinterpret_cast<char*>(raw + pageSize));
    #endif
#endif

        return block;
    }

    class RelayPool final {
    public:
        static auto instance() -> RelayPool& {
            static auto* pool = new RelayPool();
            return *pool;
        }

        auto allocate(void* const initialTarget) noexcept -> Memory::Detail::CoreRelayHandle {
            std::lock_guard lock(mMutex);
            for (const auto& block: mBlocks) {
                for (std::size_t i = 0; i < block->slotCount; ++i) {
                    if (!block->occupied[i]) {
                        block->occupied[i] = true;
                        auto* slot         = block->targetSlot(i);
                        std::atomic_ref(*slot).store(initialTarget, std::memory_order_release);
                        return Memory::Detail::CoreRelayHandle{
                                .entryAddress = reinterpret_cast<Memory::Address>(block->codeSlot(i)),
                                .targetSlot   = slot,
                                .entrySpan    = kSlotStrideBytes,
                        };
                    }
                }
            }

            auto fresh = AllocateRelayBlock();
            if (!fresh) {
                return {};
            }
            fresh->occupied[0] = true;
            auto* slot         = fresh->targetSlot(0);
            std::atomic_ref<void*>(*slot).store(initialTarget, std::memory_order_release);
            const Memory::Detail::CoreRelayHandle handle{
                    .entryAddress = reinterpret_cast<Memory::Address>(fresh->codeSlot(0)),
                    .targetSlot   = slot,
                    .entrySpan    = kSlotStrideBytes,
            };
            mBlocks.push_back(std::move(fresh));
            return handle;
        }

        void redirect(const Memory::Detail::CoreRelayHandle relay, void* const newTarget) noexcept {
            if (relay.targetSlot != nullptr) {
                std::atomic_ref<void*>(*relay.targetSlot).store(newTarget, std::memory_order_release);
            }
        }

        void release(const Memory::Detail::CoreRelayHandle relay) noexcept {
            if (relay.entryAddress == 0) {
                return;
            }
            std::lock_guard lock(mMutex);
            const auto*     entryPtr = reinterpret_cast<const std::uint8_t*>(relay.entryAddress);
            for (const auto& block: mBlocks) {
                if (entryPtr >= block->base && entryPtr < block->base + block->pageSize) {
                    const std::size_t idx = static_cast<std::size_t>(entryPtr - block->base) / kSlotStrideBytes;
                    if (idx < block->slotCount) {
                        std::atomic_ref<void*>(*block->targetSlot(idx)).store(nullptr, std::memory_order_release);
                        block->occupied[idx] = false;
                    }
                    return;
                }
            }
        }

    private:
        std::mutex                               mMutex;
        std::vector<std::unique_ptr<RelayBlock>> mBlocks;
    };

} // namespace

auto AllocateRelay(void* const initialTarget) noexcept -> Memory::Detail::CoreRelayHandle {
    return RelayPool::instance().allocate(initialTarget);
}

void RedirectRelay(const Memory::Detail::CoreRelayHandle relay, void* const newTarget) noexcept {
    RelayPool::instance().redirect(relay, newTarget);
}

void ReleaseRelay(const Memory::Detail::CoreRelayHandle relay) noexcept {
    RelayPool::instance().release(relay);
}

} // namespace CloverNT::Core::Hook

namespace CloverNT::Memory::Detail {

auto AllocateCoreRelay(void* const initialTarget) noexcept -> CoreRelayHandle {
    return Core::Hook::AllocateRelay(initialTarget);
}

void RedirectCoreRelay(const CoreRelayHandle relay, void* const newTarget) noexcept {
    Core::Hook::RedirectRelay(relay, newTarget);
}

void ReleaseCoreRelay(const CoreRelayHandle relay) noexcept {
    Core::Hook::ReleaseRelay(relay);
}

} // namespace CloverNT::Memory::Detail
