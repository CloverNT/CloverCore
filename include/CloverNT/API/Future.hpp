#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>

#include <atomic>
#include <concepts>
#include <condition_variable>
#include <coroutine>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Async {

class IExecutor {
public:
    IExecutor()                            = default;
    virtual ~IExecutor()                   = default;
    IExecutor(const IExecutor&)            = delete;
    IExecutor& operator=(const IExecutor&) = delete;

    virtual void execute(std::function<void()> task) = 0;
};

template <class T = void>
class Future;

template <class T = void>
class Promise;

namespace Detail {

    template <class Sig>
    class UniqueCallback;

    template <class R, class... Args>
    class UniqueCallback<R(Args...)> {
    public:
        UniqueCallback() noexcept = default;

        template <class F>
            requires(!std::same_as<std::remove_cvref_t<F>, UniqueCallback> && std::invocable<F&, Args...>)
        // ReSharper disable once CppNonExplicitConvertingConstructor
        UniqueCallback(F&& fn) : mImpl(std::make_unique<Model<std::decay_t<F>>>(std::forward<F>(fn))) {}

        UniqueCallback(const UniqueCallback&)                = delete;
        UniqueCallback& operator=(const UniqueCallback&)     = delete;
        UniqueCallback(UniqueCallback&&) noexcept            = default;
        UniqueCallback& operator=(UniqueCallback&&) noexcept = default;

        [[nodiscard]] explicit operator bool() const noexcept {
            return mImpl != nullptr;
        }

        auto operator()(Args... args) -> R {
            return mImpl->call(std::forward<Args>(args)...);
        }

    private:
        struct Concept {
            virtual ~Concept()                   = default;
            virtual auto call(Args... args) -> R = 0;
        };

        template <class F>
        struct Model final : Concept {
            F fn;

            template <class G>
                requires(!std::is_same_v<std::remove_cvref_t<G>, Model>) && std::is_constructible_v<F, G&&>
            explicit Model(G&& g) : fn(std::forward<G>(g)) {}

            auto call(Args... args) -> R override {
                return fn(std::forward<Args>(args)...);
            }
        };

        std::unique_ptr<Concept> mImpl;
    };

    template <class T>
    class FutureState final : public std::enable_shared_from_this<FutureState<T>> {
    public:
        using Callback = UniqueCallback<void(FutureState&, bool /*canMove*/)>;

        struct ContinuationEntry {
            IExecutor* executor{};
            Callback   callback;
        };

        FutureState()                              = default;
        FutureState(const FutureState&)            = delete;
        FutureState& operator=(const FutureState&) = delete;

        void addProducer() noexcept {
            mProducerCount.fetch_add(1, std::memory_order_relaxed);
        }

        void releaseProducer() noexcept {
            if (mProducerCount.fetch_sub(1, std::memory_order_acq_rel) == 1 && !ready()) {
                reject(MakeError(
                        ErrorCategory::General, CommonErrorCode::OperationFailed, "promise destroyed before settling"));
            }
        }

        template <class U = T>
            requires(!std::is_void_v<U>)
        void resolve(U&& value) {
            settle(Expected<T>{std::in_place, std::forward<U>(value)});
        }

        template <class U = T>
            requires std::is_void_v<U>
        void resolve() {
            settle(Expected<void>{});
        }

        void reject(Error error) {
            settle(Expected<T>{Unexpected(std::move(error))});
        }

        void settle(Expected<T> outcome) {
            const auto                     self = this->weak_from_this().lock();
            std::vector<ContinuationEntry> continuations;
            {
                std::lock_guard lock(mMutex);
                if (mOutcome.has_value()) {
                    return;
                }
                mOutcome.emplace(std::move(outcome));
                continuations.swap(mContinuations);
            }
            mCv.notify_all();

            const bool canMoveSingle = continuations.size() == 1 && (!self || self.use_count() == 1);
            for (std::size_t i = 0; i < continuations.size(); ++i) {
                const bool canMove = (canMoveSingle && i == 0) || !IsCopyableOutcome();
                dispatchEntry(std::move(continuations[i]), canMove);
            }
        }

        void addContinuation(IExecutor* executor, Callback callback, const bool callerReleasesHandle = false) {
            if (!callback) {
                return;
            }
            bool settled = false;
            bool canMove = false;
            {
                std::lock_guard lock(mMutex);
                if (mOutcome.has_value()) {
                    settled = true;
                    canMove = !IsCopyableOutcome() || (callerReleasesHandle && this->weak_from_this().use_count() == 1);
                } else {
                    mContinuations.push_back(ContinuationEntry{.executor = executor, .callback = std::move(callback)});
                    return;
                }
            }
            if (settled) {
                dispatchEntry(ContinuationEntry{.executor = executor, .callback = std::move(callback)}, canMove);
            }
        }

        [[nodiscard]] bool ready() const {
            std::lock_guard lock(mMutex);
            return mOutcome.has_value();
        }

        [[nodiscard]] auto copyOutcome() const -> Expected<T>
            requires(std::is_void_v<T> || std::copy_constructible<T>)
        {
            std::unique_lock lock(mMutex);
            mCv.wait(lock, [this] { return mOutcome.has_value(); });
            if (mConsumed) {
                return Unexpected(
                        ErrorCategory::General, CommonErrorCode::InvalidState, "future outcome was already moved out");
            }
            return *mOutcome;
        }

        [[nodiscard]] auto takeOrCopyOutcome(const bool forceMove) -> Expected<T> {
            std::unique_lock lock(mMutex);
            mCv.wait(lock, [this] { return mOutcome.has_value(); });
            if constexpr (std::is_void_v<T>) {
                return *mOutcome;
            } else if constexpr (!std::copy_constructible<T>) {
                if (mConsumed) {
                    return Unexpected(ErrorCategory::General,
                                      CommonErrorCode::InvalidState,
                                      "move-only future outcome was already consumed");
                }
                mConsumed = true;
                return std::move(*mOutcome);
            } else {
                if (mConsumed) {
                    return Unexpected(ErrorCategory::General,
                                      CommonErrorCode::InvalidState,
                                      "future outcome was already moved out");
                }
                if (forceMove) {
                    mConsumed = true;
                    return std::move(*mOutcome);
                }
                return *mOutcome;
            }
        }

    private:
        [[nodiscard]] static consteval bool IsCopyableOutcome() noexcept {
            if constexpr (std::is_void_v<T>) {
                return true;
            } else {
                return std::copy_constructible<T>;
            }
        }

        void dispatchEntry(ContinuationEntry entry, const bool canMove) {
            if (!entry.callback) {
                return;
            }
            if (entry.executor != nullptr) {
                auto self   = this->shared_from_this();
                auto shared = std::make_shared<Callback>(std::move(entry.callback));
                entry.executor->execute([self = std::move(self), shared = std::move(shared), canMove]() mutable {
                    try {
                        (*shared)(*self, canMove);
                    } catch (...) {}
                });
                return;
            }
            try {
                entry.callback(*this, canMove);
            } catch (...) {}
        }

        mutable std::mutex              mMutex;
        mutable std::condition_variable mCv;
        std::optional<Expected<T>>      mOutcome;
        bool                            mConsumed{false};
        std::vector<ContinuationEntry>  mContinuations;
        std::atomic<std::size_t>        mProducerCount{0};
    };

    template <class T>
    struct FuturePromiseBase {
        std::shared_ptr<FutureState<T>> state = std::make_shared<FutureState<T>>();

        ~FuturePromiseBase() noexcept {
            if (state && !state->ready()) {
                try {
                    state->reject(MakeError(ErrorCategory::General,
                                            CommonErrorCode::OperationFailed,
                                            "coroutine destroyed before settling"));
                } catch (...) {}
            }
        }

        [[nodiscard]] auto get_return_object() noexcept -> Future<T> {
            return Future<T>{state};
        }

        [[nodiscard]] auto initial_suspend() noexcept -> std::suspend_never {
            return {};
        }

        [[nodiscard]] auto final_suspend() noexcept -> std::suspend_never {
            return {};
        }

        void unhandled_exception() noexcept {
            state->reject(FromCurrentException(ErrorCategory::General, CommonErrorCode::OperationFailed));
        }
    };

    template <class T>
    struct FuturePromise : FuturePromiseBase<T> {
        template <class V>
            requires(!Reflect::Detail::IsExpected<std::remove_cvref_t<V>>::value &&
                     !Reflect::Detail::IsStdUnexpected<std::remove_cvref_t<V>>::value && std::convertible_to<V, T>)
        void return_value(V&& value) {
            this->state->resolve(std::forward<V>(value));
        }

        void return_value(Expected<T> result) {
            this->state->settle(std::move(result));
        }

        void return_value(std::unexpected<Error> err) {
            this->state->reject(std::move(err).error());
        }
    };

    template <>
    struct FuturePromise<void> : FuturePromiseBase<void> {
        void return_value(Expected<void> result = {}) noexcept {
            this->state->settle(std::move(result));
        }

        void return_value(std::unexpected<Error> err) noexcept {
            this->state->reject(std::move(err).error());
        }
    };

} // namespace Detail

template <class T>
class Future {
public:
    using ValueType    = T;
    using StatePtr     = std::shared_ptr<Detail::FutureState<T>>;
    using promise_type = Detail::FuturePromise<T>;

    Future() : mState(std::make_shared<Detail::FutureState<T>>()) {}

    explicit Future(StatePtr state) noexcept : mState(std::move(state)) {}

    template <class U = T>
        requires(!std::is_void_v<U>)
    [[nodiscard]] static auto resolved(U&& value) -> Future {
        auto state = std::make_shared<Detail::FutureState<T>>();
        state->resolve(std::forward<U>(value));
        return Future{std::move(state)};
    }

    template <class U = T>
        requires std::is_void_v<U>
    [[nodiscard]] static auto resolved() -> Future {
        auto state = std::make_shared<Detail::FutureState<void>>();
        state->resolve();
        return Future{std::move(state)};
    }

    [[nodiscard]] static auto rejected(Error error) -> Future {
        auto state = std::make_shared<Detail::FutureState<T>>();
        state->reject(std::move(error));
        return Future{std::move(state)};
    }

    [[nodiscard]] bool valid() const noexcept {
        return mState != nullptr;
    }

    [[nodiscard]] bool ready() const {
        return mState && mState->ready();
    }

    [[nodiscard]] auto get() const& -> Expected<T>
        requires(std::is_void_v<T> || std::copy_constructible<T>)
    {
        if (!mState) {
            return Unexpected(ErrorCategory::General, CommonErrorCode::InvalidState, "future is empty");
        }
        return mState->copyOutcome();
    }

    [[nodiscard]] auto get() && -> Expected<T> {
        if (!mState) {
            return Unexpected(ErrorCategory::General, CommonErrorCode::InvalidState, "future is empty");
        }
        auto       state     = std::move(mState);
        const bool forceMove = state.use_count() == 1;
        return state->takeOrCopyOutcome(forceMove);
    }

    template <class Fn>
    void then(Fn&& callback) const& {
        if (!mState) {
            return;
        }
        mState->addContinuation(
                nullptr,
                [cb = std::forward<Fn>(callback)](Detail::FutureState<T>& st, const bool canMove) mutable {
                    cb(st.takeOrCopyOutcome(canMove));
                },
                false);
    }

    template <class Fn>
    void then(Fn&& callback) && {
        if (!mState) {
            return;
        }
        auto state = std::move(mState);
        state->addContinuation(
                nullptr,
                [cb = std::forward<Fn>(callback)](Detail::FutureState<T>& st, const bool canMove) mutable {
                    cb(st.takeOrCopyOutcome(canMove));
                },
                true);
    }

    template <class Fn>
    void then(IExecutor& executor, Fn&& callback) const& {
        if (!mState) {
            return;
        }
        mState->addContinuation(
                &executor,
                [cb = std::forward<Fn>(callback)](Detail::FutureState<T>& st, const bool canMove) mutable {
                    cb(st.takeOrCopyOutcome(canMove));
                },
                false);
    }

    template <class Fn>
    void then(IExecutor& executor, Fn&& callback) && {
        if (!mState) {
            return;
        }
        auto state = std::move(mState);
        state->addContinuation(
                &executor,
                [cb = std::forward<Fn>(callback)](Detail::FutureState<T>& st, const bool canMove) mutable {
                    cb(st.takeOrCopyOutcome(canMove));
                },
                true);
    }

    struct LvalueAwaiter {
        StatePtr state;

        [[nodiscard]] bool await_ready() const {
            return !state || state->ready();
        }

        void await_suspend(std::coroutine_handle<> handle) const {
            state->addContinuation(
                    nullptr, [handle](Detail::FutureState<T>&, bool) mutable { handle.resume(); }, false);
        }

        [[nodiscard]] auto await_resume() const -> Expected<T>
            requires(std::is_void_v<T> || std::copy_constructible<T>)
        {
            if (!state) {
                return Unexpected(ErrorCategory::General, CommonErrorCode::InvalidState, "future is empty");
            }
            return state->copyOutcome();
        }
    };

    struct RvalueAwaiter {
        StatePtr state;

        [[nodiscard]] bool await_ready() const {
            return !state || state->ready();
        }

        void await_suspend(std::coroutine_handle<> handle) const {
            state->addContinuation(
                    nullptr, [handle](Detail::FutureState<T>&, bool) mutable { handle.resume(); }, false);
        }

        [[nodiscard]] auto await_resume() -> Expected<T> {
            if (!state) {
                return Unexpected(ErrorCategory::General, CommonErrorCode::InvalidState, "future is empty");
            }
            auto       local     = std::move(state);
            const bool forceMove = local.use_count() == 1;
            return local->takeOrCopyOutcome(forceMove);
        }
    };

    [[nodiscard]] auto operator co_await() const& noexcept -> LvalueAwaiter
        requires(std::is_void_v<T> || std::copy_constructible<T>)
    {
        return LvalueAwaiter{mState};
    }

    [[nodiscard]] auto operator co_await() && noexcept -> RvalueAwaiter {
        return RvalueAwaiter{std::move(mState)};
    }

private:
    StatePtr mState;
};

template <class T>
class Promise {
public:
    using StatePtr = std::shared_ptr<Detail::FutureState<T>>;

    Promise() : mState(std::make_shared<Detail::FutureState<T>>()) {
        mState->addProducer();
    }

    explicit Promise(StatePtr state) noexcept : mState(std::move(state)) {
        if (mState) {
            mState->addProducer();
        }
    }

    Promise(const Promise& other) noexcept : mState(other.mState) {
        if (mState) {
            mState->addProducer();
        }
    }

    Promise(Promise&& other) noexcept = default;

    Promise& operator=(const Promise& other) noexcept {
        if (this != &other) {
            if (other.mState) {
                other.mState->addProducer();
            }
            if (mState) {
                mState->releaseProducer();
            }
            mState = other.mState;
        }
        return *this;
    }

    Promise& operator=(Promise&& other) noexcept {
        if (this != &other) {
            if (mState) {
                mState->releaseProducer();
            }
            mState = std::move(other.mState);
        }
        return *this;
    }

    ~Promise() noexcept {
        if (mState) {
            try {
                mState->releaseProducer();
            } catch (...) {}
        }
    }

    [[nodiscard]] auto future() const noexcept -> Future<T> {
        return Future<T>{mState};
    }

    template <class U = T>
        requires(!std::is_void_v<U>)
    void resolve(U&& value) const {
        if (mState) {
            mState->resolve(std::forward<U>(value));
        }
    }

    template <class U = T>
        requires std::is_void_v<U>
    void resolve() const {
        if (mState) {
            mState->resolve();
        }
    }

    void reject(Error error) const {
        if (mState) {
            mState->reject(std::move(error));
        }
    }

    void settle(Expected<T> outcome) const {
        if (mState) {
            mState->settle(std::move(outcome));
        }
    }

private:
    StatePtr mState;
};

template <class T = void>
[[nodiscard]] auto MakePromise() -> std::pair<Future<T>, Promise<T>> {
    auto state = std::make_shared<Detail::FutureState<T>>();
    return {Future<T>{state}, Promise<T>{state}};
}

} // namespace CloverNT::Async

namespace CloverNT::Reflect {

template <class T>
struct DisableAggregate<CloverNT::Async::Future<T>> : std::true_type {};

template <class T>
struct DisableAggregate<CloverNT::Async::Promise<T>> : std::true_type {};

namespace Detail {
    template <class U>
    struct IsAsync<CloverNT::Async::Future<U>> : std::true_type {
        using ValueType = U;
    };
} // namespace Detail

template <class T>
    requires(std::is_void_v<T> || ToBridgeConvertible<T> || FromBridgeConvertible<T>)
struct MarshalTraits<CloverNT::Async::Future<T>> {
    static auto toBridge(const CloverNT::Async::Future<T>& v, MarshalContext&) -> Expected<BridgeValue>
        requires(std::is_void_v<T> || (std::copy_constructible<T> && ToBridgeConvertible<T>) )
    {
        auto bridgeState = BridgeAsyncState::create();
        v.then([bridgeState](Expected<T> res) {
            if (!res) {
                bridgeState->reject(std::move(res).error());
                return;
            }
            if constexpr (std::is_void_v<T>) {
                bridgeState->resolve(BridgeValue{nullptr});
            } else {
                if (auto bv = Reflect::ToBridge(*res); bv) {
                    bridgeState->resolve(std::move(*bv));
                } else {
                    bridgeState->reject(std::move(bv).error());
                }
            }
        });
        return BridgeValue{std::move(bridgeState)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<CloverNT::Async::Future<T>>
        requires(std::is_void_v<T> || FromBridgeConvertible<T>)
    {
        if (const auto* async = std::get_if<BridgeAsync>(&v.data); async != nullptr && *async) {
            auto [fut, prom] = CloverNT::Async::MakePromise<T>();
            (*async)->then([prom](const Expected<BridgeValue>& raw) {
                if (!raw) {
                    prom.reject(raw.error());
                    return;
                }
                if constexpr (std::is_void_v<T>) {
                    prom.resolve();
                } else {
                    prom.settle(Reflect::FromBridge<T>(*raw));
                }
            });
            return std::move(fut);
        }
        if constexpr (std::is_void_v<T>) {
            return CloverNT::Async::Future<void>::resolved();
        } else {
            auto direct = Reflect::FromBridge<T>(v, ctx);
            if (!direct) {
                return Unexpected(std::move(direct).error());
            }
            return CloverNT::Async::Future<T>::resolved(std::move(*direct));
        }
    }
};

} // namespace CloverNT::Reflect
