#pragma once
#include <CloverNT/API/Shim/Shim.hpp>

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
    [[nodiscard]] auto addressToMemberPointer(void* const rawAddress) noexcept -> MemFnPtr {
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
    [[nodiscard]] auto memberPointerToAddress(const MemFnPtr fn) noexcept -> void* {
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

    template <typename FromSig, typename ToSig, auto Adapter>
    struct StaticThunkCell;

    template <typename FromR, typename... FromArgs, typename ToR, typename... ToArgs, auto Adapter>
    struct StaticThunkCell<FromR(FromArgs...), ToR(ToArgs...), Adapter> {
        using TargetFn = ToR (*)(ToArgs...);

        inline static std::atomic<TargetFn> sTarget{nullptr};

        static auto invoke(FromArgs... args) -> FromR {
            const TargetFn target = sTarget.load(std::memory_order_acquire);
            return Adapter(target, std::forward<FromArgs>(args)...);
        }

        static auto bind(void* const targetAddress) noexcept -> void* {
            if (targetAddress == nullptr) {
                return nullptr;
            }
            sTarget.store(reinterpret_cast<TargetFn>(targetAddress), std::memory_order_release);
            return reinterpret_cast<void*>(&invoke);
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

        inline static std::atomic<void*> sTarget{nullptr};

#if defined(_MSC_VER)
        struct __single_inheritance ThunkReceiver : AbiReceiver {
#else
        struct ThunkReceiver : AbiReceiver {
#endif
            auto invoke(FromArgs... args) -> FromR {
                void* const raw   = sTarget.load(std::memory_order_acquire);
                const auto  memFn = addressToMemberPointer<ToMemFn>(raw);
                auto        bound = [self = static_cast<AbiReceiver*>(this),
                                     memFn]<typename... CallArgs>(CallArgs&&... callArgs) -> ToR {
                    return (self->*memFn)(std::forward<CallArgs>(callArgs)...);
                };
                return Adapter(bound, static_cast<void*>(this), std::forward<FromArgs>(args)...);
            }
        };

        static auto bind(void* const targetAddress) noexcept -> void* {
            if (targetAddress == nullptr) {
                return nullptr;
            }
            sTarget.store(targetAddress, std::memory_order_release);
            return memberPointerToAddress(&ThunkReceiver::invoke);
        }
    };

    template <typename FromR, typename... FromArgs, typename ToSig, auto Adapter>
    struct MemberThunkCell<FromR(FromArgs...), ToSig, Adapter> : MemberThunkImpl<FromR(FromArgs...), ToSig, Adapter> {};

    template <typename FromR, typename... FromArgs, typename ToSig, auto Adapter>
    struct MemberThunkCell<FromR(FromArgs...) const, ToSig, Adapter>
        : MemberThunkImpl<FromR(FromArgs...), ToSig, Adapter> {};

} // namespace Detail

template <typename FromSig, typename ToSig, auto Adapter>
[[nodiscard]] consteval auto makeStaticAdapter() noexcept -> AdapterBuilder {
    return &Detail::StaticThunkCell<FromSig, ToSig, Adapter>::bind;
}

template <typename FromMemberSig, typename ToMemberSig, auto Adapter>
[[nodiscard]] consteval auto makeMemberAdapter() noexcept -> AdapterBuilder {
    return &Detail::MemberThunkCell<FromMemberSig, ToMemberSig, Adapter>::bind;
}

} // namespace CloverNT::Shim
