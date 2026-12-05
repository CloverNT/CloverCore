#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>

#include <type_traits>
#include <utility>

namespace CloverNT::Async {

template <class T = void>
using Future = Reflect::Async<T>;

template <class T = void>
class Promise {
public:
    Promise() : mState(Reflect::BridgeAsyncState::create()) {}
    explicit Promise(Reflect::BridgeAsync state) noexcept : mState(std::move(state)) {}

    [[nodiscard]] auto future() const noexcept -> Future<T> {
        return Future<T>{mState};
    }

    [[nodiscard]] auto getFuture() const noexcept -> Future<T> {
        return Future<T>{mState};
    }

    template <class U = T>
        requires(!std::is_void_v<U>)
    void resolve(U&& value) const {
        if (!mState) {
            return;
        }
        const T typed = std::forward<U>(value);
        if (auto bv = Reflect::toBridge(typed); bv) {
            mState->resolve(std::move(*bv));
        } else {
            mState->reject(std::move(bv).error());
        }
    }

    template <class U = T>
        requires std::is_void_v<U>
    void resolve() const {
        if (mState) {
            mState->resolve(Reflect::BridgeValue{nullptr});
        }
    }

    void reject(Error error) const {
        if (mState) {
            mState->reject(std::move(error));
        }
    }

    void settle(Expected<T> outcome) const {
        if (!outcome) {
            reject(std::move(outcome).error());
            return;
        }
        if constexpr (std::is_void_v<T>) {
            resolve();
        } else {
            resolve(std::move(*outcome));
        }
    }

    [[nodiscard]] auto rawState() const noexcept -> const Reflect::BridgeAsync& {
        return mState;
    }

private:
    Reflect::BridgeAsync mState;
};

} // namespace CloverNT::Async
