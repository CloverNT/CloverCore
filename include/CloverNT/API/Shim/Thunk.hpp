#pragma once

#include <CloverNT/API/Shim/Shim.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace CloverNT::Shim {

namespace Detail {

#if defined(_MSC_VER)
    struct __single_inheritance AbiReceiver{};
#else
    struct AbiReceiver {};
#endif

    struct ItaniumMemFnRepr {
        std::uintptr_t ptr;
        std::ptrdiff_t adj;
    };

    template <typename MemFnPtr>
        requires std::is_member_function_pointer_v<MemFnPtr>
    [[nodiscard]] auto AddressToMemberPointer(void* const rawAddress) noexcept -> MemFnPtr {
        if constexpr (sizeof(MemFnPtr) == sizeof(void*)) {
            return std::bit_cast<MemFnPtr>(rawAddress);
        } else if constexpr (sizeof(MemFnPtr) == 2 * sizeof(void*)) {
            return std::bit_cast<MemFnPtr>(ItaniumMemFnRepr{
                    .ptr = reinterpret_cast<std::uintptr_t>(rawAddress),
                    .adj = 0,
            });
        } else {
            static_assert(sizeof(MemFnPtr) == 0, "Unsupported member function pointer representation");
        }
    }

    template <typename MemFnPtr>
        requires std::is_member_function_pointer_v<MemFnPtr>
    [[nodiscard]] auto MemberPointerToAddress(const MemFnPtr fn) noexcept -> void* {
        if constexpr (sizeof(MemFnPtr) == sizeof(void*)) {
            return std::bit_cast<void*>(fn);
        } else if constexpr (sizeof(MemFnPtr) == 2 * sizeof(void*)) {
            const auto repr = std::bit_cast<ItaniumMemFnRepr>(fn);
            return reinterpret_cast<void*>(repr.ptr);
        } else {
            static_assert(sizeof(MemFnPtr) == 0, "Unsupported member function pointer representation");
        }
    }

    template <typename Sig>
    struct MemberSigTraits;

    template <typename R, typename... Args>
    struct MemberSigTraits<R(Args...)> {
        using ReturnType = R;
        using MemFnPtr   = R (AbiReceiver::*)(Args...);
    };

    template <typename R, typename... Args>
    struct MemberSigTraits<R(Args...) const> {
        using ReturnType = R;
        using MemFnPtr   = R (AbiReceiver::*)(Args...) const;
    };

    inline constexpr std::size_t kMaxThunkSlots = 16;

    template <std::size_t N>
    [[nodiscard]] auto AcquireThunkSlot(std::array<std::atomic<void*>, N>& slots, void* const targetAddress) noexcept
            -> std::size_t {
        for (std::size_t i = 0; i < N; ++i) {
            if (slots[i].load(std::memory_order_acquire) == targetAddress) {
                return i;
            }
        }
        for (std::size_t i = 0; i < N; ++i) {
            void* expected = nullptr;
            if (slots[i].compare_exchange_strong(
                        expected, targetAddress, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return i;
            }
            if (expected == targetAddress) {
                return i;
            }
        }
        return N;
    }

    template <typename FromSig, typename ToSig, auto Adapter>
    struct StaticThunkCell;

    template <typename FromR, typename... FromArgs, typename ToR, typename... ToArgs, auto Adapter>
    struct StaticThunkCell<FromR(FromArgs...), ToR(ToArgs...), Adapter> {
        using TargetFn = ToR (*)(ToArgs...);
        using ThunkFn  = FromR (*)(FromArgs...);

        inline static std::array<std::atomic<void*>, kMaxThunkSlots> sTargets{};

        template <std::size_t I>
        static auto invoke(FromArgs... args) -> FromR {
            const auto target = reinterpret_cast<TargetFn>(sTargets[I].load(std::memory_order_acquire));
            return Adapter(target, std::forward<FromArgs>(args)...);
        }

        template <std::size_t... Is>
        static constexpr auto makeTable(std::index_sequence<Is...>) noexcept -> std::array<ThunkFn, kMaxThunkSlots> {
            return {&invoke<Is>...};
        }

        static constexpr auto kTable = makeTable(std::make_index_sequence<kMaxThunkSlots>{});

        static auto bind(void* const targetAddress) noexcept -> void* {
            if (targetAddress == nullptr) {
                return nullptr;
            }
            const std::size_t slot = AcquireThunkSlot(sTargets, targetAddress);
            if (slot >= kMaxThunkSlots) {
                return nullptr;
            }
            return reinterpret_cast<void*>(kTable[slot]);
        }
    };

    template <typename FromSig, typename ToSig, auto Adapter>
    struct MemberThunkCell;

    template <typename FromSig, typename ToSig, auto Adapter>
    struct MemberThunkImpl;

    template <typename FromR, typename... FromArgs, typename ToSig, auto Adapter>
    struct MemberThunkImpl<FromR(FromArgs...), ToSig, Adapter> {
        using ToTraits = MemberSigTraits<ToSig>;
        using ToMemFn  = ToTraits::MemFnPtr;
        using ToR      = ToTraits::ReturnType;

        inline static std::array<std::atomic<void*>, kMaxThunkSlots> sTargets{};

#if defined(_MSC_VER)
        struct __single_inheritance ThunkReceiver : AbiReceiver {
#else
        struct ThunkReceiver : AbiReceiver {
#endif
            template <std::size_t I>
            auto invoke(FromArgs... args) -> FromR {
                void* const raw   = sTargets[I].load(std::memory_order_acquire);
                const auto  memFn = AddressToMemberPointer<ToMemFn>(raw);
                auto        bound = [self = static_cast<AbiReceiver*>(this),
                                     memFn]<typename... CallArgs>(CallArgs&&... callArgs) -> ToR {
                    return (self->*memFn)(std::forward<CallArgs>(callArgs)...);
                };
                return Adapter(bound, static_cast<void*>(this), std::forward<FromArgs>(args)...);
            }
        };

        template <std::size_t I>
        static auto thunkAddress() noexcept -> void* {
            return MemberPointerToAddress(&ThunkReceiver::template invoke<I>);
        }

        static auto bind(void* const targetAddress) noexcept -> void* {
            if (targetAddress == nullptr) {
                return nullptr;
            }
            const std::size_t slot = AcquireThunkSlot(sTargets, targetAddress);
            if (slot >= kMaxThunkSlots) {
                return nullptr;
            }
            static const std::array<void*, kMaxThunkSlots> kTable = []<std::size_t... Is>(std::index_sequence<Is...>) {
                return std::array<void*, kMaxThunkSlots>{thunkAddress<Is>()...};
            }(std::make_index_sequence<kMaxThunkSlots>{});
            return kTable[slot];
        }
    };

    template <typename FromR, typename... FromArgs, typename ToSig, auto Adapter>
    struct MemberThunkCell<FromR(FromArgs...), ToSig, Adapter> : MemberThunkImpl<FromR(FromArgs...), ToSig, Adapter> {};

    template <typename FromR, typename... FromArgs, typename ToSig, auto Adapter>
    struct MemberThunkCell<FromR(FromArgs...) const, ToSig, Adapter>
        : MemberThunkImpl<FromR(FromArgs...), ToSig, Adapter> {};

} // namespace Detail

template <typename FromSig, typename ToSig, auto Adapter>
[[nodiscard]] consteval auto MakeStaticAdapter() noexcept -> AdapterBuilder {
    return &Detail::StaticThunkCell<FromSig, ToSig, Adapter>::bind;
}

template <typename FromMemberSig, typename ToMemberSig, auto Adapter>
[[nodiscard]] consteval auto MakeMemberAdapter() noexcept -> AdapterBuilder {
    return &Detail::MemberThunkCell<FromMemberSig, ToMemberSig, Adapter>::bind;
}

} // namespace CloverNT::Shim
