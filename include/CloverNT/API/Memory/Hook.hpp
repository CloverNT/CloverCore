#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <CloverNT/API/Memory/Memory.hpp>

namespace CloverNT::Memory::Hook {

struct Options {
    std::weak_ptr<Plugin::Plugin> owner;
    int                           priority{};
};

class CloverNT_API Handle {
public:
    Handle() = default;
    explicit Handle(ResourceId id) noexcept;
    ~Handle();

    Handle(Handle const&)            = delete;
    Handle& operator=(Handle const&) = delete;

    Handle(Handle&& other) noexcept;
    auto operator=(Handle&& other) noexcept -> Handle&;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] auto     id() const noexcept -> ResourceId;
    [[nodiscard]] bool     isEnabled() const;

    [[nodiscard]] auto enable() const -> Expected<void>;
    [[nodiscard]] auto disable() const -> Expected<void>;
    [[nodiscard]] auto remove() -> Expected<void>;
    [[nodiscard]] auto pin() -> Expected<void>;

private:
    ResourceId mId{};
};

namespace Detail {

    template <typename T>
    struct FunctionTraits;

    template <typename R, typename... Args>
    struct FunctionTraits<R(Args...)> {
        using ReturnType                    = R;
        using ArgsTuple                     = std::tuple<Args...>;
        using Pointer                       = R (*)(Args...);
        static constexpr bool IsMember      = false;
        static constexpr auto ArgumentCount = sizeof...(Args);
    };

    template <typename R, typename... Args>
    struct FunctionTraits<R(Args...) noexcept> : FunctionTraits<R(Args...)> {};

    template <typename R, typename C, typename... Args>
    struct FunctionTraits<R (C::*)(Args...)> {
        using ReturnType                    = R;
        using ClassType                     = C;
        using ArgsTuple                     = std::tuple<Args...>;
        using Pointer                       = R (*)(C*, Args...);
        static constexpr bool IsMember      = true;
        static constexpr auto ArgumentCount = sizeof...(Args);
    };

    template <typename R, typename C, typename... Args>
    struct FunctionTraits<R (C::*)(Args...) const> {
        using ReturnType                    = R;
        using ClassType                     = C;
        using ArgsTuple                     = std::tuple<Args...>;
        using Pointer                       = R (*)(C const*, Args...);
        static constexpr bool IsMember      = true;
        static constexpr auto ArgumentCount = sizeof...(Args);
    };

    template <typename R, typename C, typename... Args>
    struct FunctionTraits<R (C::*)(Args...) noexcept> : FunctionTraits<R (C::*)(Args...)> {};

    template <typename R, typename C, typename... Args>
    struct FunctionTraits<R (C::*)(Args...) const noexcept> : FunctionTraits<R (C::*)(Args...) const> {};

    template <typename T, typename = void>
    inline constexpr bool HasFunctionTraits = false;

    template <typename T>
    inline constexpr bool HasFunctionTraits<T, std::void_t<typename FunctionTraits<T>::ReturnType>> = true;

    template <typename Sig>
    concept FunctionSignature = HasFunctionTraits<Sig> && !FunctionTraits<Sig>::IsMember;

    template <typename T>
    concept FreeFunctionPointer = std::is_pointer_v<T> && std::is_function_v<std::remove_pointer_t<T>>;

    template <typename T>
    concept MemberFunctionPointer = std::is_member_function_pointer_v<T>;

    template <typename Sig>
    class OriginalFunction;

    template <typename R, typename... Args>
    class OriginalFunction<R(Args...)> {
    public:
        using Pointer = R (*)(Args...);

        explicit OriginalFunction(void** slot) noexcept : mSlot(slot) {}

        auto operator()(Args... args) const -> R {
            auto* fn = get();
            if (fn == nullptr) {
                if constexpr (std::is_void_v<R>) {
                    return;
                } else {
                    return R{};
                }
            }
            if constexpr (std::is_void_v<R>) {
                fn(std::forward<Args>(args)...);
                return;
            } else {
                return fn(std::forward<Args>(args)...);
            }
        }

        [[nodiscard]] auto get() const noexcept -> Pointer {
            return reinterpret_cast<Pointer>(std::atomic_ref<void*>(*mSlot).load(std::memory_order_acquire));
        }

    private:
        void** mSlot{};
    };

    template <typename R>
    inline constexpr bool IsSafeMemberFreeReturn = [] {
#if defined(CloverNT_SYSTEM_WINDOWS) && defined(CloverNT_ARCH_X64)
        if constexpr (std::is_void_v<R> || std::is_reference_v<R> || std::is_scalar_v<R>) {
            return true;
        } else {
            return std::is_trivial_v<R> && std::is_standard_layout_v<R> &&
                   (sizeof(R) == 1 || sizeof(R) == 2 || sizeof(R) == 4 || sizeof(R) == 8);
        }
#else
        return true;
#endif
    }();

    template <typename MemFnPtr>
    struct MemberToFreeSig;

    template <typename R, typename C, typename... Args>
    struct MemberToFreeSig<R (C::*)(Args...)> {
        static_assert(IsSafeMemberFreeReturn<R>,
                      "MSVC x64 member-function hooking with hidden sret return type has incompatible RCX/RDX ABI; "
                      "hook with an explicit free-function signature taking (C*, R*, Args...) instead.");
        using Type = R(C*, Args...);
    };

    template <typename R, typename C, typename... Args>
    struct MemberToFreeSig<R (C::*)(Args...) const> {
        static_assert(IsSafeMemberFreeReturn<R>,
                      "MSVC x64 member-function hooking with hidden sret return type has incompatible RCX/RDX ABI; "
                      "hook with an explicit free-function signature taking (C const*, R*, Args...) instead.");
        using Type = R(C const*, Args...);
    };

    template <typename R, typename C, typename... Args>
    struct MemberToFreeSig<R (C::*)(Args...) noexcept> {
        static_assert(IsSafeMemberFreeReturn<R>,
                      "MSVC x64 member-function hooking with hidden sret return type has incompatible RCX/RDX ABI; "
                      "hook with an explicit free-function signature taking (C*, R*, Args...) instead.");
        using Type = R(C*, Args...);
    };

    template <typename R, typename C, typename... Args>
    struct MemberToFreeSig<R (C::*)(Args...) const noexcept> {
        static_assert(IsSafeMemberFreeReturn<R>,
                      "MSVC x64 member-function hooking with hidden sret return type has incompatible RCX/RDX ABI; "
                      "hook with an explicit free-function signature taking (C const*, R*, Args...) instead.");
        using Type = R(C const*, Args...);
    };

    template <typename FnPtr>
    using DeducedSignature = std::remove_pointer_t<typename FunctionTraits<std::remove_pointer_t<FnPtr>>::Pointer>;

    struct DetourProbe {
        struct AnyReturn {
            template <typename T>
            operator T() const noexcept;
        };

        template <typename... Args>
        auto operator()(Args&&...) const noexcept -> AnyReturn;
    };

    template <typename>
    struct DetourSigExtract;

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSigExtract<R (C::*)(First, Args...) const> {
        using Type = R(Args...);
    };

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSigExtract<R (C::*)(First, Args...)> {
        using Type = R(Args...);
    };

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSigExtract<R (C::*)(First, Args...) const noexcept> {
        using Type = R(Args...);
    };

    template <typename R, typename C, typename First, typename... Args>
    struct DetourSigExtract<R (C::*)(First, Args...) noexcept> {
        using Type = R(Args...);
    };

    template <typename R, typename First, typename... Args>
    struct DetourSigExtract<R(First, Args...)> {
        using Type = R(Args...);
    };

    template <typename R, typename First, typename... Args>
    struct DetourSigExtract<R(First, Args...) noexcept> {
        using Type = R(Args...);
    };

    template <typename T>
    inline constexpr bool IsOriginalFunctionRef = false;

    template <typename Sig>
    inline constexpr bool IsOriginalFunctionRef<OriginalFunction<Sig>&> = true;

    template <typename T, typename = void>
    inline constexpr bool HasConcreteCallOp = false;

    template <typename T>
    inline constexpr bool HasConcreteCallOp<T, std::void_t<decltype(&T::operator())>> = true;

    template <typename Detour>
    consteval auto DeduceDetourSig() {
        using D = std::remove_cvref_t<Detour>;
        if constexpr (std::is_class_v<D>) {
            if constexpr (HasConcreteCallOp<D>) {
                return static_cast<DetourSigExtract<decltype(&D::operator())>::Type*>(nullptr);
            } else {
                return static_cast<DetourSigExtract<decltype(&D::template operator()<DetourProbe>)>::Type*>(nullptr);
            }
        } else if constexpr (std::is_pointer_v<D> && std::is_function_v<std::remove_pointer_t<D>>) {
            using FnSig  = std::remove_pointer_t<D>;
            using Traits = FunctionTraits<FnSig>;
            if constexpr (Traits::ArgumentCount > 0) {
                using FirstArg = std::tuple_element_t<0, typename Traits::ArgsTuple>;
                if constexpr (IsOriginalFunctionRef<FirstArg>) {
                    return static_cast<DetourSigExtract<FnSig>::Type*>(nullptr);
                } else {
                    return static_cast<void*>(nullptr);
                }
            } else {
                return static_cast<void*>(nullptr);
            }
        } else {
            return static_cast<void*>(nullptr);
        }
    }

    template <typename Detour>
    using DetourSignature = std::remove_pointer_t<decltype(DeduceDetourSig<Detour>())>;

    template <typename Detour>
    concept AutoDeducibleDetour =
            requires { typename DetourSignature<Detour>; } && FunctionSignature<DetourSignature<Detour>>;

    template <typename Detour, typename Sig, typename = void>
    inline constexpr bool IsDetourInvocable = false;

    template <typename Detour, typename R, typename... Args>
    inline constexpr bool
            IsDetourInvocable<Detour,
                              R(Args...),
                              std::void_t<decltype(std::declval<Detour>()(std::declval<OriginalFunction<R(Args...)>&>(),
                                                                          std::declval<Args>()...))>> =
                    std::is_invocable_r_v<R, Detour, OriginalFunction<R(Args...)>&, Args...>;

    template <typename Detour, typename Sig>
    concept DetourCallable = FunctionSignature<Sig> && IsDetourInvocable<Detour, Sig>;

    template <typename Sig, int MaxSlots = 256>
    class SlotPool;

    template <FunctionSignature Sig>
    class HookState;

    template <typename R, typename... Args>
    class HookState<R(Args...)> : public Memory::Detail::ResourcePayload {
    public:
        using Signature = R(Args...);
        using FnPtr     = R (*)(Args...);

        HookState() = default;
        ~HookState() override;

        HookState(HookState const&)            = delete;
        HookState& operator=(HookState const&) = delete;

        [[nodiscard]] auto original() const noexcept -> FnPtr {
            return reinterpret_cast<FnPtr>(std::atomic_ref<void*>(mOriginal).load(std::memory_order_acquire));
        }

        [[nodiscard]] auto rawFunction() const noexcept -> FnPtr {
            return mRawFunction;
        }

        [[nodiscard]] auto originalSlot() noexcept -> void** {
            return &mOriginal;
        }

        void setSlot(const int slotIndex, FnPtr rawFunction, Memory::Detail::CoreRelayHandle relay = {}) noexcept {
            mSlotIndex   = slotIndex;
            mRelay       = relay;
            mRawFunction = relay ? reinterpret_cast<FnPtr>(relay.entryAddress) : rawFunction;
        }

        void releaseSlot() noexcept {
            mSlotIndex = -1;
            mRelay     = {};
        }

        void quiesce() noexcept override;

        virtual auto invoke(OriginalFunction<R(Args...)>& original, Args... args) -> R = 0;

    private:
        std::shared_ptr<SlotPool<R(Args...)>> mPool{SlotPool<R(Args...)>::sharedInstance()};
        alignas(std::atomic_ref<void*>::required_alignment) mutable void* mOriginal{};
        Memory::Detail::CoreRelayHandle mRelay{};
        FnPtr                           mRawFunction{};
        int                             mSlotIndex{-1};
    };

    template <typename Sig, typename Detour>
    class CallbackState;

    template <typename R, typename... Args, typename Detour>
    class CallbackState<R(Args...), Detour> final : public HookState<R(Args...)> {
    public:
        explicit CallbackState(Detour&& detour) : mDetour(std::forward<Detour>(detour)) {}

        auto invoke(OriginalFunction<R(Args...)>& original, Args... args) -> R override {
            if constexpr (std::is_void_v<R>) {
                std::invoke(mDetour, original, std::forward<Args>(args)...);
                return;
            } else {
                return std::invoke(mDetour, original, std::forward<Args>(args)...);
            }
        }

    private:
        std::remove_cvref_t<Detour> mDetour;
    };

    template <typename R, typename... Args, int MaxSlots>
    class SlotPool<R(Args...), MaxSlots> {
    public:
        using State = HookState<R(Args...)>;
        using FnPtr = R (*)(Args...);

        static auto sharedInstance() -> std::shared_ptr<SlotPool> {
            struct SharedSlotPool final : SlotPool {};
            static auto pool = std::make_shared<SharedSlotPool>();
            return pool;
        }

        static auto instance() -> SlotPool& {
            return *sharedInstance();
        }

        [[nodiscard]] auto allocate(State* const state) -> std::optional<std::pair<int, FnPtr>> {
            std::lock_guard lock(mAllocMutex);
            for (int i = 0; i < MaxSlots; ++i) {
                if (!mOccupied[i] && mInFlight[i].load(std::memory_order_acquire) == 0) {
                    mOccupied[i] = true;
                    mActiveStates[i].store(state, std::memory_order_release);
                    return std::pair{i, kTable[i]};
                }
            }
            return std::nullopt;
        }

        void deactivateAndDrain(const int index) noexcept {
            if (index < 0 || index >= MaxSlots) {
                return;
            }
            mActiveStates[index].store(nullptr, std::memory_order_release);
            const auto entryAddr = reinterpret_cast<Address>(kTable[index]);
            Memory::Detail::QuiesceHookTrampoline(entryAddr, dispatchSpan(index), mInFlight[index], tlsDepth()[index]);
        }

        void release(const int index) noexcept {
            if (index < 0 || index >= MaxSlots) {
                return;
            }
            std::lock_guard lock(mAllocMutex);
            mActiveStates[index].store(nullptr, std::memory_order_release);
            mOccupied[index] = false;
        }

    private:
        SlotPool() = default;

        [[nodiscard]] static auto tlsDepth() noexcept -> std::array<std::int32_t, MaxSlots>& {
            thread_local std::array<std::int32_t, MaxSlots> depth{};
            return depth;
        }

        [[nodiscard]] static auto dispatchSpan(const int index) noexcept -> std::size_t {
            const auto               self    = reinterpret_cast<Address>(kTable[index]);
            constexpr std::uintptr_t kCap    = 4096;
            std::uintptr_t           nearest = self + kCap;
            for (const auto fn: kTable) {
                if (const auto addr = reinterpret_cast<Address>(fn); addr > self && addr < nearest) {
                    nearest = addr;
                }
            }
            return nearest - self;
        }

        template <int I>
        static auto trampoline(Args... args) -> R {
            auto& pool = instance();
            pool.mInFlight[I].fetch_add(1, std::memory_order_acq_rel);
            ++tlsDepth()[I];
            struct InFlightGuard {
                std::atomic<std::int32_t>* counter;
                std::int32_t*              localDepth;
                ~InFlightGuard() {
                    --(*localDepth);
                    counter->fetch_sub(1, std::memory_order_release);
                }
            } inFlightGuard{.counter = &pool.mInFlight[I], .localDepth = &tlsDepth()[I]};

            State* const state = pool.mActiveStates[I].load(std::memory_order_acquire);
            if (state == nullptr) {
                if constexpr (std::is_void_v<R>) {
                    return;
                } else {
                    return R{};
                }
            }

            OriginalFunction<R(Args...)> original(state->originalSlot());
            if constexpr (std::is_void_v<R>) {
                state->invoke(original, std::forward<Args>(args)...);
                return;
            } else {
                return state->invoke(original, std::forward<Args>(args)...);
            }
        }

        template <int... Is>
        static constexpr auto makeTable(std::integer_sequence<int, Is...>) -> std::array<FnPtr, MaxSlots> {
            return {&trampoline<Is>...};
        }

        static constexpr auto kTable = makeTable(std::make_integer_sequence<int, MaxSlots>{});

        std::mutex                                      mAllocMutex;
        std::array<bool, MaxSlots>                      mOccupied{};
        std::array<std::atomic<std::int32_t>, MaxSlots> mInFlight{};
        std::array<std::atomic<State*>, MaxSlots>       mActiveStates{};
    };

    template <typename R, typename... Args>
    HookState<R(Args...)>::~HookState() {
        if (mRelay) {
            Memory::Detail::ReleaseCoreRelay(mRelay);
            mRelay = {};
        }
        if (mSlotIndex >= 0 && mPool) {
            mPool->release(mSlotIndex);
            mSlotIndex = -1;
        }
    }

    template <typename R, typename... Args>
    void HookState<R(Args...)>::quiesce() noexcept {
        if (mRelay) {
            void* const orig = std::atomic_ref<void*>(mOriginal).load(std::memory_order_acquire);
            if (orig != nullptr) {
                Memory::Detail::RedirectCoreRelay(mRelay, orig);
            }
        }
        if (mSlotIndex >= 0 && mPool) {
            mPool->deactivateAndDrain(mSlotIndex);
        }
    }

    template <typename MemFnPtr>
        requires MemberFunctionPointer<MemFnPtr>
    [[nodiscard]] auto MemberFunctionAddress(MemFnPtr fn) -> Address {
        if constexpr (sizeof(MemFnPtr) == sizeof(void*)) {
            return std::bit_cast<Address>(fn);
        } else if constexpr (sizeof(MemFnPtr) == 2 * sizeof(void*)) {
            struct Repr {
                std::uintptr_t ptr;
                std::ptrdiff_t adj;
            };
            auto repr = std::bit_cast<Repr>(fn);
#if defined(CloverNT_ARCH_ARM64) && !defined(CloverNT_SYSTEM_WINDOWS)
            return (repr.adj & 1) != 0 ? Address{} : static_cast<Address>(repr.ptr);
#else
            return (repr.ptr & 1U) != 0 ? Address{} : static_cast<Address>(repr.ptr);
#endif
        } else {
            static_assert(sizeof(MemFnPtr) == 0, "Unsupported member function pointer layout");
            return {};
        }
    }

    template <FunctionSignature Sig, typename Detour>
        requires DetourCallable<Detour, Sig>
    [[nodiscard]] auto MakeState(Detour&& detour) -> Expected<std::shared_ptr<HookState<Sig>>> {
        auto state      = std::make_shared<CallbackState<Sig, Detour>>(std::forward<Detour>(detour));
        auto allocation = SlotPool<Sig>::instance().allocate(state.get());
        if (!allocation) {
            return Unexpected(MakeMemoryError(ErrorCode::NoFreeSlots, "No free hook slots"));
        }

        auto [slotIndex, rawFunction] = *allocation;
        const auto relay              = Memory::Detail::AllocateCoreRelay(reinterpret_cast<void*>(rawFunction));
        state->setSlot(slotIndex, rawFunction, relay);
        return state;
    }

    template <FunctionSignature Sig>
    class DirectHookState;

    template <typename R, typename... Args>
    class DirectHookState<R(Args...)> final : public Memory::Detail::ResourcePayload {
    public:
        using Signature = R(Args...);
        using FnPtr     = R (*)(Args...);

        explicit DirectHookState(FnPtr rawDetour, void** externalOriginalSlot = nullptr) noexcept
            : mRawDetour(rawDetour),
              mOriginalSlot(externalOriginalSlot != nullptr ? externalOriginalSlot : &mOwnedOriginal) {
            mRelay = Memory::Detail::AllocateCoreRelay(reinterpret_cast<void*>(rawDetour));
            mEntry = mRelay ? reinterpret_cast<FnPtr>(mRelay.entryAddress) : rawDetour;
        }

        ~DirectHookState() override {
            if (mRelay) {
                Memory::Detail::ReleaseCoreRelay(mRelay);
                mRelay = {};
            }
        }

        DirectHookState(DirectHookState const&)            = delete;
        DirectHookState& operator=(DirectHookState const&) = delete;

        [[nodiscard]] auto rawFunction() const noexcept -> FnPtr {
            return mEntry;
        }

        [[nodiscard]] auto originalSlot() const noexcept -> void** {
            return mOriginalSlot;
        }

        [[nodiscard]] auto original() const noexcept -> FnPtr {
            return reinterpret_cast<FnPtr>(std::atomic_ref(*mOriginalSlot).load(std::memory_order_acquire));
        }

        void quiesce() noexcept override {
            if (mRelay) {
                void* const orig = std::atomic_ref(*mOriginalSlot).load(std::memory_order_acquire);
                if (orig != nullptr) {
                    Memory::Detail::RedirectCoreRelay(mRelay, orig);
                }
                std::atomic zeroInFlight{0};
                Memory::Detail::QuiesceHookTrampoline(mRelay.entryAddress, mRelay.entrySpan, zeroInFlight, 0);
            }
        }

    private:
        FnPtr                                                             mRawDetour{};
        alignas(std::atomic_ref<void*>::required_alignment) mutable void* mOwnedOriginal{};
        void**                                                            mOriginalSlot{};
        Memory::Detail::CoreRelayHandle                                   mRelay{};
        FnPtr                                                             mEntry{};
    };

} // namespace Detail

template <Detail::FunctionSignature Sig>
using OriginalFunction = Detail::OriginalFunction<Sig>;

template <Detail::FunctionSignature Sig>
class InlineHandle {
public:
    using FnPtr = Detail::FunctionTraits<Sig>::Pointer;

    InlineHandle() = default;
    InlineHandle(Handle handle, std::weak_ptr<Detail::HookState<Sig>> state) noexcept
        : mHandle(std::move(handle)), mState(std::move(state)) {}

    InlineHandle(InlineHandle const&)                        = delete;
    InlineHandle& operator=(InlineHandle const&)             = delete;
    InlineHandle(InlineHandle&&) noexcept                    = default;
    auto operator=(InlineHandle&&) noexcept -> InlineHandle& = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(mHandle);
    }

    [[nodiscard]] auto id() const noexcept -> ResourceId {
        return mHandle.id();
    }

    [[nodiscard]] bool isEnabled() const {
        return mHandle.isEnabled();
    }

    [[nodiscard]] auto original() const noexcept -> FnPtr {
        if (auto state = mState.lock()) {
            return state->original();
        }
        return nullptr;
    }

    [[nodiscard]] auto enable() const -> Expected<void> {
        return mHandle.enable();
    }

    [[nodiscard]] auto disable() const -> Expected<void> {
        return mHandle.disable();
    }

    [[nodiscard]] auto remove() -> Expected<void> {
        return mHandle.remove();
    }

    [[nodiscard]] auto pin() -> Expected<void> {
        return mHandle.pin();
    }

private:
    Handle                                mHandle;
    std::weak_ptr<Detail::HookState<Sig>> mState;
};

template <Detail::FunctionSignature Sig>
class ImportHandle {
public:
    ImportHandle() = default;
    explicit ImportHandle(Handle handle) noexcept : mHandle(std::move(handle)) {}

    ImportHandle(ImportHandle const&)                        = delete;
    ImportHandle& operator=(ImportHandle const&)             = delete;
    ImportHandle(ImportHandle&&) noexcept                    = default;
    auto operator=(ImportHandle&&) noexcept -> ImportHandle& = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(mHandle);
    }

    [[nodiscard]] auto id() const noexcept -> ResourceId {
        return mHandle.id();
    }

    [[nodiscard]] bool isEnabled() const {
        return mHandle.isEnabled();
    }

    [[nodiscard]] auto enable() const -> Expected<void> {
        return mHandle.enable();
    }

    [[nodiscard]] auto disable() const -> Expected<void> {
        return mHandle.disable();
    }

    [[nodiscard]] auto remove() -> Expected<void> {
        return mHandle.remove();
    }

    [[nodiscard]] auto pin() -> Expected<void> {
        return mHandle.pin();
    }

private:
    Handle mHandle;
};

template <Detail::FunctionSignature Sig>
class DirectHandle {
public:
    using FnPtr = Detail::FunctionTraits<Sig>::Pointer;

    DirectHandle() = default;
    DirectHandle(Handle handle, std::weak_ptr<Detail::DirectHookState<Sig>> state) noexcept
        : mHandle(std::move(handle)), mState(std::move(state)) {}

    DirectHandle(DirectHandle const&)                        = delete;
    DirectHandle& operator=(DirectHandle const&)             = delete;
    DirectHandle(DirectHandle&&) noexcept                    = default;
    auto operator=(DirectHandle&&) noexcept -> DirectHandle& = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(mHandle);
    }

    [[nodiscard]] auto id() const noexcept -> ResourceId {
        return mHandle.id();
    }

    [[nodiscard]] bool isEnabled() const {
        return mHandle.isEnabled();
    }

    [[nodiscard]] auto original() const noexcept -> FnPtr {
        if (auto state = mState.lock()) {
            return state->original();
        }
        return nullptr;
    }

    [[nodiscard]] auto enable() const -> Expected<void> {
        return mHandle.enable();
    }

    [[nodiscard]] auto disable() const -> Expected<void> {
        return mHandle.disable();
    }

    [[nodiscard]] auto remove() -> Expected<void> {
        return mHandle.remove();
    }

    [[nodiscard]] auto pin() -> Expected<void> {
        return mHandle.pin();
    }

private:
    Handle                                      mHandle;
    std::weak_ptr<Detail::DirectHookState<Sig>> mState;
};

namespace Inline {

    template <Detail::FunctionSignature Sig>
    [[nodiscard]] auto CreateDirect(const Address                                               target,
                                    typename Detail::FunctionTraits<Sig>::Pointer               detour,
                                    std::atomic<typename Detail::FunctionTraits<Sig>::Pointer>& originalSlot,
                                    const Options                                               options = {})
            -> Expected<DirectHandle<Sig>> {
        using FnPtr = Detail::FunctionTraits<Sig>::Pointer;
        static_assert(sizeof(std::atomic<FnPtr>) == sizeof(void*) && alignof(std::atomic<FnPtr>) == alignof(void*) &&
                              std::atomic<FnPtr>::is_always_lock_free,
                      "std::atomic<FnPtr> must be lock-free and layout-compatible with void*");
        if (target == 0 || detour == nullptr) {
            return Unexpected(MakeMemoryError(ErrorCode::InvalidArgument, "Inline hook target or detour is null"));
        }

        auto state   = std::make_shared<Detail::DirectHookState<Sig>>(detour, reinterpret_cast<void**>(&originalSlot));
        auto payload = std::static_pointer_cast<Memory::Detail::ResourcePayload>(state);
        auto created = Memory::Detail::CreateInlineHook(target,
                                                        reinterpret_cast<Address>(state->rawFunction()),
                                                        options.priority,
                                                        state->originalSlot(),
                                                        options.owner,
                                                        std::move(payload));
        if (!created) {
            return Unexpected(created.error());
        }

        return DirectHandle<Sig>(Handle(created.value()), state);
    }

    template <Detail::FunctionSignature Sig>
    [[nodiscard]] auto CreateDirect(const Address                                 target,
                                    typename Detail::FunctionTraits<Sig>::Pointer detour,
                                    const Options                                 options = {})
            -> Expected<DirectHandle<Sig>> {
        if (target == 0 || detour == nullptr) {
            return Unexpected(MakeMemoryError(ErrorCode::InvalidArgument, "Inline hook target or detour is null"));
        }

        auto state   = std::make_shared<Detail::DirectHookState<Sig>>(detour, nullptr);
        auto payload = std::static_pointer_cast<Memory::Detail::ResourcePayload>(state);
        auto created = Memory::Detail::CreateInlineHook(target,
                                                        reinterpret_cast<Address>(state->rawFunction()),
                                                        options.priority,
                                                        state->originalSlot(),
                                                        options.owner,
                                                        std::move(payload));
        if (!created) {
            return Unexpected(created.error());
        }

        return DirectHandle<Sig>(Handle(created.value()), state);
    }

    template <Detail::FunctionSignature Sig, typename Detour>
        requires Detail::DetourCallable<Detour, Sig>
    [[nodiscard]] auto Create(const Address target, Detour&& detour, const Options options = {})
            -> Expected<InlineHandle<Sig>> {
        if (target == 0) {
            return Unexpected(MakeMemoryError(ErrorCode::InvalidArgument, "Inline hook target is null"));
        }

        auto state = Detail::MakeState<Sig>(std::forward<Detour>(detour));
        if (!state) {
            return Unexpected(state.error());
        }

        auto payload = std::static_pointer_cast<Memory::Detail::ResourcePayload>(state.value());
        auto created = Memory::Detail::CreateInlineHook(target,
                                                        reinterpret_cast<Address>(state.value()->rawFunction()),
                                                        options.priority,
                                                        state.value()->originalSlot(),
                                                        options.owner,
                                                        std::move(payload));
        if (!created) {
            return Unexpected(created.error());
        }

        return InlineHandle<Sig>(Handle(created.value()), state.value());
    }

    template <Detail::FreeFunctionPointer Fn, typename Detour>
    [[nodiscard]] auto Create(Fn fn, Detour&& detour, Options options = {})
            -> Expected<InlineHandle<Detail::DeducedSignature<Fn>>> {
        using Sig = Detail::DeducedSignature<Fn>;
        return Create<Sig>(reinterpret_cast<Address>(fn), std::forward<Detour>(detour), std::move(options));
    }

    template <typename Detour>
        requires Detail::AutoDeducibleDetour<Detour>
    [[nodiscard]] auto Create(const Address target, Detour&& detour, Options options = {})
            -> Expected<InlineHandle<Detail::DetourSignature<Detour>>> {
        using Sig = Detail::DetourSignature<Detour>;
        return Create<Sig>(target, std::forward<Detour>(detour), std::move(options));
    }

    template <auto MemFn, typename Detour>
        requires Detail::MemberFunctionPointer<decltype(MemFn)>
    [[nodiscard]] auto CreateMember(Detour&& detour, Options options = {})
            -> Expected<InlineHandle<typename Detail::MemberToFreeSig<decltype(MemFn)>::Type>> {
        using Sig   = Detail::MemberToFreeSig<decltype(MemFn)>::Type;
        auto target = Detail::MemberFunctionAddress(MemFn);
        return Create<Sig>(target, std::forward<Detour>(detour), std::move(options));
    }

    template <auto MemFn, typename Detour>
        requires Detail::MemberFunctionPointer<decltype(MemFn)>
    [[nodiscard]] auto CreateMember(const Address target, Detour&& detour, Options options = {})
            -> Expected<InlineHandle<typename Detail::MemberToFreeSig<decltype(MemFn)>::Type>> {
        using Sig = Detail::MemberToFreeSig<decltype(MemFn)>::Type;
        return Create<Sig>(target, std::forward<Detour>(detour), std::move(options));
    }

} // namespace Inline

namespace Import {

    template <Detail::FunctionSignature Sig>
    [[nodiscard]] auto CreateDirect(const std::string_view                                      moduleName,
                                    const std::string_view                                      importModule,
                                    const std::string_view                                      functionName,
                                    typename Detail::FunctionTraits<Sig>::Pointer               detour,
                                    std::atomic<typename Detail::FunctionTraits<Sig>::Pointer>& originalSlot,
                                    const Options                                               options = {})
            -> Expected<DirectHandle<Sig>> {
        using FnPtr = typename Detail::FunctionTraits<Sig>::Pointer;
        static_assert(sizeof(std::atomic<FnPtr>) == sizeof(void*) && alignof(std::atomic<FnPtr>) == alignof(void*) &&
                              std::atomic<FnPtr>::is_always_lock_free,
                      "std::atomic<FnPtr> must be lock-free and layout-compatible with void*");
        if (importModule.empty() || functionName.empty() || detour == nullptr) {
            return Unexpected(
                    MakeMemoryError(ErrorCode::InvalidArgument, "Import module, function, and detour are required"));
        }

        auto state   = std::make_shared<Detail::DirectHookState<Sig>>(detour, reinterpret_cast<void**>(&originalSlot));
        auto payload = std::static_pointer_cast<Memory::Detail::ResourcePayload>(state);
        auto created = Memory::Detail::CreateImportHook(moduleName,
                                                        importModule,
                                                        functionName,
                                                        reinterpret_cast<Address>(state->rawFunction()),
                                                        options.priority,
                                                        state->originalSlot(),
                                                        options.owner,
                                                        std::move(payload));
        if (!created) {
            return Unexpected(created.error());
        }

        return DirectHandle<Sig>(Handle(created.value()), state);
    }

    template <Detail::FunctionSignature Sig>
    [[nodiscard]] auto CreateDirect(const std::string_view                        moduleName,
                                    const std::string_view                        importModule,
                                    const std::string_view                        functionName,
                                    typename Detail::FunctionTraits<Sig>::Pointer detour,
                                    const Options                                 options = {})
            -> Expected<DirectHandle<Sig>> {
        if (importModule.empty() || functionName.empty() || detour == nullptr) {
            return Unexpected(
                    MakeMemoryError(ErrorCode::InvalidArgument, "Import module, function, and detour are required"));
        }

        auto state   = std::make_shared<Detail::DirectHookState<Sig>>(detour, nullptr);
        auto payload = std::static_pointer_cast<Memory::Detail::ResourcePayload>(state);
        auto created = Memory::Detail::CreateImportHook(moduleName,
                                                        importModule,
                                                        functionName,
                                                        reinterpret_cast<Address>(state->rawFunction()),
                                                        options.priority,
                                                        state->originalSlot(),
                                                        options.owner,
                                                        std::move(payload));
        if (!created) {
            return Unexpected(created.error());
        }

        return DirectHandle<Sig>(Handle(created.value()), state);
    }

    template <Detail::FunctionSignature Sig, typename Detour>
        requires Detail::DetourCallable<Detour, Sig>
    [[nodiscard]] auto Create(const std::string_view moduleName,
                              const std::string_view importModule,
                              const std::string_view functionName,
                              Detour&&               detour,
                              const Options          options = {}) -> Expected<ImportHandle<Sig>> {
        if (importModule.empty() || functionName.empty()) {
            return Unexpected(MakeMemoryError(ErrorCode::InvalidArgument, "Import module and function are required"));
        }

        auto state = Detail::MakeState<Sig>(std::forward<Detour>(detour));
        if (!state) {
            return Unexpected(state.error());
        }

        auto payload = std::static_pointer_cast<Memory::Detail::ResourcePayload>(state.value());
        auto created = Memory::Detail::CreateImportHook(moduleName,
                                                        importModule,
                                                        functionName,
                                                        reinterpret_cast<Address>(state.value()->rawFunction()),
                                                        options.priority,
                                                        state.value()->originalSlot(),
                                                        options.owner,
                                                        std::move(payload));
        if (!created) {
            return Unexpected(created.error());
        }

        return ImportHandle<Sig>(Handle(created.value()));
    }

} // namespace Import

} // namespace CloverNT::Memory::Hook
