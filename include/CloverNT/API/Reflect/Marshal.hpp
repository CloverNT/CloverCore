#pragma once

#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Reflect/Attribute.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Class.hpp>
#include <CloverNT/API/Reflect/ClassDescriptor.hpp>
#include <CloverNT/API/Reflect/Enum.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Reflect {

struct MarshalContext {
    BorrowLease* activeLease{};
    std::size_t  depth{0};

    static constexpr std::size_t kMaxDepth = 64;
};

[[nodiscard]] inline auto PrependErrorPath(Error err, const std::string_view segment) -> Error {
    if (segment.empty()) {
        return err;
    }
    std::string combined{segment};
    if (!err.message.empty() && err.message.front() != '.' && err.message.front() != '[') {
        combined += ": ";
    }
    combined += err.message;
    err.message = std::move(combined);
    return err;
}

template <class T>
struct MarshalTraits;

template <class T>
concept ToBridgeConvertible = requires(const std::remove_cvref_t<T>& val, MarshalContext& ctx) {
    { MarshalTraits<std::remove_cvref_t<T>>::toBridge(val, ctx) } -> std::same_as<Expected<BridgeValue>>;
};

template <class T>
concept FromBridgeConvertible = requires(const BridgeValue& val, MarshalContext& ctx) {
    { MarshalTraits<std::remove_cvref_t<T>>::fromBridge(val, ctx) } -> std::same_as<Expected<std::remove_cvref_t<T>>>;
};

template <class T>
[[nodiscard]] auto ToBridge(const T& value, MarshalContext& ctx) -> Expected<BridgeValue> {
    if (ctx.depth >= MarshalContext::kMaxDepth) {
        return BridgeUnexpected(BridgeErrorCode::DepthExceeded, "maximum object nesting depth (64) exceeded");
    }
    ++ctx.depth;
    auto res = MarshalTraits<std::remove_cvref_t<T>>::toBridge(value, ctx);
    --ctx.depth;
    return res;
}

template <class T>
[[nodiscard]] auto ToBridge(const T& value) -> Expected<BridgeValue> {
    MarshalContext ctx{};
    return ToBridge(value, ctx);
}

template <class T>
[[nodiscard]] auto FromBridge(const BridgeValue& value, MarshalContext& ctx) -> Expected<std::remove_cvref_t<T>> {
    if (ctx.depth >= MarshalContext::kMaxDepth) {
        return BridgeUnexpected(BridgeErrorCode::DepthExceeded, "maximum object nesting depth (64) exceeded");
    }
    ++ctx.depth;
    auto res = MarshalTraits<std::remove_cvref_t<T>>::fromBridge(value, ctx);
    --ctx.depth;
    return res;
}

template <class T>
[[nodiscard]] auto FromBridge(const BridgeValue& value) -> Expected<std::remove_cvref_t<T>> {
    MarshalContext ctx{};
    return FromBridge<T>(value, ctx);
}

template <class T>
[[nodiscard]] auto SchemaOf() -> const TypeSchema*;

template <class T = void>
class Async;

template <class T = void>
class AsyncResolver {
public:
    AsyncResolver() = default;

    explicit AsyncResolver(BridgeAsync state) noexcept : mState(std::move(state)) {}

    template <class U = T>
        requires(!std::is_void_v<U>)
    void resolve(const U& value) const {
        if (!mState) {
            return;
        }
        if (auto converted = ToBridge(value); converted) {
            mState->resolve(std::move(*converted));
        } else {
            mState->reject(std::move(converted).error());
        }
    }

    template <class U = T>
        requires std::is_void_v<U>
    void resolve() const {
        if (mState) {
            mState->resolve(BridgeValue{nullptr});
        }
    }

    void reject(Error error) const {
        if (mState) {
            mState->reject(std::move(error));
        }
    }

private:
    BridgeAsync mState;
};

namespace Detail {
    template <class T>
    struct IsExpected : std::false_type {
        using ValueType = T;
    };

    template <class U>
    struct IsExpected<Expected<U>> : std::true_type {
        using ValueType = U;
    };

    template <class T>
    struct IsStdUnexpected : std::false_type {};

    template <class E>
    struct IsStdUnexpected<std::unexpected<E>> : std::true_type {};

    template <class CoroT>
    struct AsyncPromiseBase {
        BridgeAsync state = BridgeAsyncState::create();

        ~AsyncPromiseBase() noexcept {
            if (state && !state->ready()) {
                try {
                    state->reject(Error(ErrorCategory::Bridge,
                                        static_cast<std::int32_t>(BridgeErrorCode::ExecutionFailed),
                                        "async coroutine destroyed before settling"));
                } catch (...) {}
            }
        }

        [[nodiscard]] auto get_return_object() noexcept -> Async<CoroT> {
            return Async<CoroT>{state};
        }

        [[nodiscard]] auto initial_suspend() noexcept -> std::suspend_never {
            return {};
        }

        [[nodiscard]] auto final_suspend() noexcept -> std::suspend_never {
            return {};
        }

        void unhandled_exception() noexcept {
            state->reject(FromCurrentException(ErrorCategory::Bridge,
                                               static_cast<std::int32_t>(BridgeErrorCode::ExecutionFailed)));
        }
    };

    template <class CoroT>
    struct AsyncPromise : AsyncPromiseBase<CoroT> {
        template <class V>
            requires(!IsExpected<std::remove_cvref_t<V>>::value && !IsStdUnexpected<std::remove_cvref_t<V>>::value &&
                     std::convertible_to<V, CoroT>)
        void return_value(V&& value) {
            const CoroT typed = std::forward<V>(value);
            if (auto converted = ToBridge(typed); converted) {
                this->state->resolve(std::move(*converted));
            } else {
                this->state->reject(std::move(converted).error());
            }
        }

        void return_value(Expected<CoroT> result) {
            if (!result) {
                this->state->reject(std::move(result).error());
                return;
            }
            if (auto converted = ToBridge(*result); converted) {
                this->state->resolve(std::move(*converted));
            } else {
                this->state->reject(std::move(converted).error());
            }
        }

        void return_value(std::unexpected<Error> err) {
            this->state->reject(std::move(err).error());
        }
    };

    template <>
    struct AsyncPromise<void> : AsyncPromiseBase<void> {
        void return_value(Expected<void> result = {}) noexcept {
            if (!result) {
                this->state->reject(std::move(result).error());
                return;
            }
            this->state->resolve(BridgeValue{nullptr});
        }

        void return_value(std::unexpected<Error> err) noexcept {
            this->state->reject(std::move(err).error());
        }
    };
} // namespace Detail

template <class T>
class Async {
public:
    using ValueType    = T;
    using promise_type = Detail::AsyncPromise<T>;

    Async() : mState(BridgeAsyncState::create()) {}

    explicit Async(BridgeAsync state) noexcept : mState(std::move(state)) {}

    template <class U = T>
        requires(!std::is_void_v<U>)
    [[nodiscard]] static auto resolved(const U& value) -> Async {
        auto state = BridgeAsyncState::create();
        if (auto converted = ToBridge(value); converted) {
            state->resolve(std::move(*converted));
        } else {
            state->reject(std::move(converted).error());
        }
        return Async{std::move(state)};
    }

    template <class U = T>
        requires std::is_void_v<U>
    [[nodiscard]] static auto resolved() -> Async {
        auto state = BridgeAsyncState::create();
        state->resolve(BridgeValue{nullptr});
        return Async{std::move(state)};
    }

    [[nodiscard]] static auto rejected(Error error) -> Async {
        auto state = BridgeAsyncState::create();
        state->reject(std::move(error));
        return Async{std::move(state)};
    }

    [[nodiscard]] auto rawState() const noexcept -> const BridgeAsync& {
        return mState;
    }

    [[nodiscard]] bool valid() const noexcept {
        return mState != nullptr;
    }

    [[nodiscard]] bool ready() const {
        return mState && mState->ready();
    }

    [[nodiscard]] auto get() const -> Expected<T> {
        if (!mState) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "async operation is empty");
        }
        const auto& raw = mState->wait();
        if (!raw) {
            return Unexpected(raw.error());
        }
        if constexpr (std::is_void_v<T>) {
            return {};
        } else {
            return FromBridge<T>(*raw);
        }
    }

    template <class Fn>
    void then(Fn&& callback) const {
        if (!mState) {
            return;
        }
        mState->then([cb = std::forward<Fn>(callback)](const Expected<BridgeValue>& raw) mutable {
            if constexpr (std::is_void_v<T>) {
                if (!raw) {
                    cb(Expected<void>{Unexpected(raw.error())});
                } else {
                    cb(Expected<void>{});
                }
            } else {
                if (!raw) {
                    cb(Expected<T>{Unexpected(raw.error())});
                } else {
                    cb(FromBridge<T>(*raw));
                }
            }
        });
    }

    struct Awaiter {
        BridgeAsync state;

        [[nodiscard]] bool await_ready() const {
            return !state || state->ready();
        }

        void await_suspend(std::coroutine_handle<> handle) const {
            state->then([handle](const Expected<BridgeValue>&) mutable { handle.resume(); });
        }

        [[nodiscard]] auto await_resume() const -> Expected<T> {
            return Async<T>{state}.get();
        }
    };

    [[nodiscard]] auto operator co_await() const noexcept -> Awaiter {
        return Awaiter{mState};
    }

private:
    BridgeAsync mState;
};

template <class T>
struct DisableAggregate<Async<T>> : std::true_type {};

template <class T = void>
[[nodiscard]] auto MakeAsync() -> std::pair<Async<T>, AsyncResolver<T>> {
    auto state = BridgeAsyncState::create();
    return {Async<T>{state}, AsyncResolver<T>{state}};
}

namespace Detail {

    template <class T>
    struct IsAsync : std::false_type {
        using ValueType = T;
    };

    template <class U>
    struct IsAsync<Async<U>> : std::true_type {
        using ValueType = U;
    };

    template <class T>
    struct IsOptional : std::false_type {};

    template <class U>
    struct IsOptional<std::optional<U>> : std::true_type {};

    template <class... T>
    [[nodiscard]] auto PackBridgeArgs([[maybe_unused]] MarshalContext& ctx, const T&... args)
            -> Expected<std::vector<BridgeValue>> {
        std::vector<BridgeValue> packed;
        packed.reserve(sizeof...(T));
        [[maybe_unused]] std::size_t idx = 0;
        std::optional<Error>         err;
        (
                [&] {
                    if (err) {
                        return;
                    }
                    auto v = ToBridge(args, ctx);
                    if (!v) {
                        err = PrependErrorPath(std::move(v).error(), "arg[" + std::to_string(idx) + "]");
                        return;
                    }
                    packed.push_back(std::move(*v));
                    ++idx;
                }(),
                ...);
        if (err) {
            return Unexpected(*err);
        }
        return packed;
    }

    template <class Tuple, std::size_t... Is>
    [[nodiscard]] constexpr auto CountMinArgs(std::index_sequence<Is...>) noexcept -> std::size_t {
        std::size_t minCount = sizeof...(Is);
        auto        scan     = [&]<std::size_t I>() {
            using Elem = std::remove_cvref_t<std::tuple_element_t<I, Tuple>>;
            if (minCount == I + 1 && IsOptional<Elem>::value) {
                minCount = I;
            }
        };
        auto walkBack = [&]<std::size_t... Rev>(std::index_sequence<Rev...>) {
            (scan.template operator()<sizeof...(Is) - 1 - Rev>(), ...);
        };
        if constexpr (sizeof...(Is) > 0) {
            walkBack(std::make_index_sequence<sizeof...(Is)>{});
        }
        return minCount;
    }

    template <class Tuple, std::size_t... Is>
    [[nodiscard]] auto
    UnpackBridgeArgs(std::span<const BridgeValue> args, MarshalContext& ctx, std::index_sequence<Is...>)
            -> Expected<std::tuple<std::remove_cvref_t<std::tuple_element_t<Is, Tuple>>...>> {
        constexpr std::size_t kMin = CountMinArgs<Tuple>(std::index_sequence<Is...>{});
        if (args.size() < kMin) {
            return BridgeUnexpected(BridgeErrorCode::ArityMismatch,
                                    "expected at least " + std::to_string(kMin) + " argument(s), got " +
                                            std::to_string(args.size()));
        }
        std::tuple<std::remove_cvref_t<std::tuple_element_t<Is, Tuple>>...> out{};
        std::optional<Error>                                                firstErr;
        (
                [&] {
                    if (firstErr) {
                        return;
                    }
                    using Param = std::remove_cvref_t<std::tuple_element_t<Is, Tuple>>;
                    if (Is >= args.size()) {
                        return;
                    }
                    auto converted = FromBridge<Param>(args[Is], ctx);
                    if (!converted) {
                        firstErr = PrependErrorPath(std::move(converted).error(), "arg[" + std::to_string(Is) + "]");
                        return;
                    }
                    std::get<Is>(out) = std::move(*converted);
                }(),
                ...);
        if (firstErr) {
            return Unexpected(*firstErr);
        }
        return out;
    }

    template <class R, class InvokeFn>
    [[nodiscard]] auto InvokeAndMarshalReturn(MarshalContext& ctx, InvokeFn&& fn) -> Expected<BridgeValue> {
        try {
            if constexpr (std::is_void_v<R>) {
                fn();
                return BridgeValue{nullptr};
            } else if constexpr (IsExpected<R>::value) {
                auto result = fn();
                if (!result) {
                    return Unexpected(std::move(result).error());
                }
                if constexpr (std::is_void_v<typename IsExpected<R>::ValueType>) {
                    return BridgeValue{nullptr};
                } else {
                    return ToBridge(*result, ctx);
                }
            } else {
                auto result = fn();
                return ToBridge(result, ctx);
            }
        } catch (...) {
            return Unexpected(FromCurrentException(ErrorCategory::Bridge,
                                                   static_cast<std::int32_t>(BridgeErrorCode::ExecutionFailed)));
        }
    }

    template <class Fn, class R, class... Args>
    [[nodiscard]] auto MakeCppBridgeCallable(Fn fn, std::string ownerPlugin = CurrentOwnerPluginName())
            -> BridgeCallable {
        using DecayedFn = std::decay_t<Fn>;
        auto holder     = std::make_shared<DecayedFn>(std::move(fn));
        auto activity   = AcquirePluginActivity(ownerPlugin);
        auto cell       = RevocableObjectCell::create(holder,
                                                      holder.get(),
                                                      nullptr,
                                                      /*isConst=*/false,
                                                      ownerPlugin,
                                                      std::move(activity),
                                                      "Callable");
        RegisterPluginObjectCell(ownerPlugin, cell);

        const CoreBridgeCallable::InvokeFn invokeFn =
                +[](void* rawFn, const std::span<const BridgeValue> args) -> Expected<BridgeValue> {
            const BorrowScopeGuard borrowScope;
            MarshalContext         ctx{.activeLease = borrowScope.lease().get()};
            auto unpacked = UnpackBridgeArgs<std::tuple<Args...>>(args, ctx, std::index_sequence_for<Args...>{});
            if (!unpacked) {
                return Unexpected(std::move(unpacked).error());
            }
            auto& callable = *static_cast<DecayedFn*>(rawFn);
            return InvokeAndMarshalReturn<R>(ctx, [&]() -> decltype(auto) {
                return std::apply([&](auto&... callArgs) -> decltype(auto) { return callable(std::move(callArgs)...); },
                                  *unpacked);
            });
        };

        return CoreBridgeCallable::create(std::move(cell), invokeFn);
    }

} // namespace Detail

template <class Sig>
class Callable;

template <class R, class... Args>
class Callable<R(Args...)> {
public:
    using UnwrappedAsyncReturn = Detail::IsAsync<R>::ValueType;

    Callable() = default;

    explicit Callable(BridgeCallable impl) noexcept : mImpl(std::move(impl)) {}

    template <class Fn>
        requires(!std::same_as<std::remove_cvref_t<Fn>, Callable> && std::invocable<Fn&, Args...>)
    // ReSharper disable once CppNonExplicitConvertingConstructor
    Callable(Fn&& fn)
        : mImpl(Detail::MakeCppBridgeCallable<std::decay_t<Fn>, std::invoke_result_t<Fn&, Args...>, Args...>(
                  std::forward<Fn>(fn))) {}

    [[nodiscard]] bool valid() const noexcept {
        return mImpl != nullptr;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    [[nodiscard]] auto raw() const noexcept -> const BridgeCallable& {
        return mImpl;
    }

    [[nodiscard]] bool canInvokeSync() const noexcept {
        return mImpl && mImpl->alive() && mImpl->canInvokeSyncHere();
    }

    [[nodiscard]] auto post(const Args&... args) const -> Expected<void> {
        if (!mImpl) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "callback is empty");
        }
        MarshalContext ctx{};
        auto           packed = Detail::PackBridgeArgs(ctx, args...);
        if (!packed) {
            return Unexpected(std::move(packed).error());
        }
        return mImpl->post(std::move(*packed));
    }

    [[nodiscard]] auto invokeAsync(const Args&... args) const -> Async<UnwrappedAsyncReturn> {
        if (!mImpl) {
            return Async<UnwrappedAsyncReturn>::rejected(
                    BridgeError(BridgeErrorCode::ExecutionFailed, "callback is empty"));
        }
        MarshalContext ctx{};
        auto           packed = Detail::PackBridgeArgs(ctx, args...);
        if (!packed) {
            return Async<UnwrappedAsyncReturn>::rejected(std::move(packed).error());
        }
        return Async<UnwrappedAsyncReturn>{mImpl->invokeAsync(std::move(*packed))};
    }

    [[nodiscard]] auto tryInvoke(const Args&... args) const -> Expected<R> {
        if (!mImpl) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "callback is empty");
        }
        if constexpr (Detail::IsAsync<R>::value) {
            if constexpr (std::same_as<R, Async<UnwrappedAsyncReturn>>) {
                return invokeAsync(args...);
            } else {
                MarshalContext ctx{};
                auto           packed = Detail::PackBridgeArgs(ctx, args...);
                if (!packed) {
                    return Unexpected(std::move(packed).error());
                }
                return FromBridge<R>(BridgeValue{mImpl->invokeAsync(std::move(*packed))});
            }
        } else {
            if (!mImpl->alive()) {
                return BridgeUnexpected(BridgeErrorCode::ObjectRevoked, "callback is no longer available");
            }
            if (!mImpl->canInvokeSyncHere()) {
                if constexpr (std::is_void_v<R>) {
                    return post(args...);
                } else {
                    return BridgeUnexpected(
                            BridgeErrorCode::CrossThreadSyncCallForbidden,
                            "cannot synchronously call non-void JavaScript function from a background thread");
                }
            }
            const BorrowScopeGuard borrowScope;
            MarshalContext         ctx{.activeLease = borrowScope.lease().get()};
            auto                   packed = Detail::PackBridgeArgs(ctx, args...);
            if (!packed) {
                return Unexpected(std::move(packed).error());
            }
            auto rawRet = mImpl->invoke(*packed);
            if (!rawRet) {
                return Unexpected(std::move(rawRet).error());
            }
            if constexpr (std::is_void_v<R>) {
                return {};
            } else {
                if (std::holds_alternative<BridgeAsync>(rawRet->data)) {
                    return BridgeUnexpected(
                            BridgeErrorCode::PromiseReturnedToSyncCaller,
                            "function returned a Promise where a synchronous return value was expected");
                }
                return FromBridge<R>(*rawRet, ctx);
            }
        }
    }

    auto operator()(const Args&... args) const -> R {
        auto result = tryInvoke(args...);
        if (!result) {
            throw std::runtime_error(result.error().message);
        }
        if constexpr (!std::is_void_v<R>) {
            return std::move(*result);
        }
        return R{};
    }

private:
    BridgeCallable mImpl;
};

template <class Sig>
struct DisableAggregate<Callable<Sig>> : std::true_type {};

template <class R, class... Args>
struct DisableAggregate<std::function<R(Args...)>> : std::true_type {};

class ObjectRef {
public:
    ObjectRef() = default;

    explicit ObjectRef(RemoteObject impl) noexcept : mImpl(std::move(impl)) {}

    [[nodiscard]] bool valid() const noexcept {
        return mImpl != nullptr;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    [[nodiscard]] auto raw() const noexcept -> const RemoteObject& {
        return mImpl;
    }

    [[nodiscard]] bool canAccessSync() const noexcept {
        return mImpl && mImpl->canAccessSyncHere();
    }

    [[nodiscard]] auto has(const std::string_view key) const -> Expected<bool> {
        if (!mImpl) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "object reference is empty");
        }
        return mImpl->hasProperty(key);
    }

    template <class T = BridgeValue>
    [[nodiscard]] auto get(const std::string_view key) const -> Expected<T> {
        if (!mImpl) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "object reference is empty");
        }
        auto rawVal = mImpl->getProperty(key);
        if (!rawVal) {
            return Unexpected(std::move(rawVal).error());
        }
        return FromBridge<T>(*rawVal);
    }

    template <class T = BridgeValue>
    [[nodiscard]] auto getAsync(const std::string_view key) const -> Async<T> {
        if (!mImpl) {
            return Async<T>::rejected(BridgeError(BridgeErrorCode::ExecutionFailed, "object reference is empty"));
        }
        return Async<T>{mImpl->getPropertyAsync(key)};
    }

    template <class T>
    [[nodiscard]] auto set(const std::string_view key, const T& value) const -> Expected<void> {
        if (!mImpl) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "object reference is empty");
        }
        auto bridged = ToBridge(value);
        if (!bridged) {
            return Unexpected(PrependErrorPath(std::move(bridged).error(), key));
        }
        return mImpl->setProperty(key, std::move(*bridged));
    }

    template <class R = void, class... Args>
    [[nodiscard]] auto call(const std::string_view method, const Args&... args) const -> Expected<R> {
        if (!mImpl) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "object reference is empty");
        }
        if constexpr (Detail::IsAsync<R>::value) {
            using ValT = Detail::IsAsync<R>::ValueType;
            if constexpr (std::same_as<R, Async<ValT>>) {
                return callAsync<ValT>(method, args...);
            } else {
                MarshalContext ctx{};
                auto           packed = Detail::PackBridgeArgs(ctx, args...);
                if (!packed) {
                    return Unexpected(PrependErrorPath(std::move(packed).error(), method));
                }
                return FromBridge<R>(BridgeValue{mImpl->invokeMethodAsync(method, std::move(*packed))});
            }
        } else {
            if (!mImpl->canAccessSyncHere()) {
                if constexpr (std::is_void_v<R>) {
                    return post(method, args...);
                } else {
                    return BridgeUnexpected(BridgeErrorCode::CrossThreadSyncCallForbidden,
                                            "cannot synchronously call JavaScript method '" + std::string(method) +
                                                    "' from a background thread");
                }
            }
            BorrowScopeGuard borrowScope;
            MarshalContext   ctx{.activeLease = borrowScope.lease().get()};
            auto             packed = Detail::PackBridgeArgs(ctx, args...);
            if (!packed) {
                return Unexpected(PrependErrorPath(std::move(packed).error(), method));
            }
            auto rawRet = mImpl->invokeMethod(method, *packed);
            if (!rawRet) {
                return Unexpected(std::move(rawRet).error());
            }
            if constexpr (std::is_void_v<R>) {
                return {};
            } else {
                if (std::holds_alternative<BridgeAsync>(rawRet->data)) {
                    return BridgeUnexpected(
                            BridgeErrorCode::PromiseReturnedToSyncCaller,
                            "method '" + std::string(method) +
                                    "' returned a Promise where a synchronous return value was expected");
                }
                return FromBridge<R>(*rawRet, ctx);
            }
        }
    }

    template <class... Args>
    [[nodiscard]] auto post(const std::string_view method, const Args&... args) const -> Expected<void> {
        if (!mImpl) {
            return BridgeUnexpected(BridgeErrorCode::ExecutionFailed, "object reference is empty");
        }
        MarshalContext ctx{};
        auto           packed = Detail::PackBridgeArgs(ctx, args...);
        if (!packed) {
            return Unexpected(PrependErrorPath(std::move(packed).error(), method));
        }
        return mImpl->postMethod(method, std::move(*packed));
    }

    template <class R = void, class... Args>
    [[nodiscard]] auto callAsync(const std::string_view method, const Args&... args) const -> Async<R> {
        if (!mImpl) {
            return Async<R>::rejected(BridgeError(BridgeErrorCode::ExecutionFailed, "object reference is empty"));
        }
        MarshalContext ctx{};
        auto           packed = Detail::PackBridgeArgs(ctx, args...);
        if (!packed) {
            return Async<R>::rejected(PrependErrorPath(std::move(packed).error(), method));
        }
        return Async<R>{mImpl->invokeMethodAsync(method, std::move(*packed))};
    }

private:
    RemoteObject mImpl;
};

template <>
struct DisableAggregate<ObjectRef> : std::true_type {};

namespace Detail {

    template <class I, auto MemberPtr>
    [[nodiscard]] consteval auto ResolveInterfaceMemberName() noexcept -> std::string_view {
        if constexpr (ReflectedInterfaceType<I>) {
            std::string_view matched{};
            const auto       tup = Interface<I>::members;
            std::apply(
                    [&](const auto&... descs) {
                        (
                                [&]<typename T0>([[maybe_unused]] const T0& d) {
                                    using D = std::remove_cvref_t<T0>;
                                    if constexpr (D::kind == MemberDescKind::Method ||
                                                  D::kind == MemberDescKind::Field) {
                                        if constexpr (std::same_as<decltype(D::pointer), decltype(MemberPtr)>) {
                                            if (D::pointer == MemberPtr) {
                                                matched = D::name;
                                            }
                                        }
                                    }
                                }(descs),
                                ...);
                    },
                    tup);
            if (!matched.empty()) {
                return matched;
            }
        }
        return memberNameOf<MemberPtr>.view();
    }

} // namespace Detail

template <class InterfaceType>
class Proxy {
public:
    Proxy() = default;

    explicit Proxy(ObjectRef object) noexcept : mObject(std::move(object)) {}

    [[nodiscard]] bool valid() const noexcept {
        return mObject.valid();
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    [[nodiscard]] auto object() const noexcept -> const ObjectRef& {
        return mObject;
    }

    template <auto MethodPtr, class... CallArgs>
        requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>::isMemberFn)
    [[nodiscard]] auto call(const CallArgs&... args) const {
        using Traits         = MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>;
        using R              = Traits::ReturnType;
        constexpr auto kName = Detail::ResolveInterfaceMemberName<InterfaceType, MethodPtr>();
        return mObject.call<R>(kName, args...);
    }

    template <auto MethodPtr, class... CallArgs>
        requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>::isMemberFn)
    [[nodiscard]] auto callAsync(const CallArgs&... args) const {
        using Traits         = MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>;
        using R              = Detail::IsAsync<typename Traits::ReturnType>::ValueType;
        constexpr auto kName = Detail::ResolveInterfaceMemberName<InterfaceType, MethodPtr>();
        return mObject.callAsync<R>(kName, args...);
    }

    template <auto MethodPtr, class... CallArgs>
        requires(MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>::isMemberFn)
    [[nodiscard]] auto post(const CallArgs&... args) const -> Expected<void> {
        constexpr auto kName = Detail::ResolveInterfaceMemberName<InterfaceType, MethodPtr>();
        return mObject.post(kName, args...);
    }

    template <auto FieldPtr>
        requires(FieldPointerTraits<std::remove_cvref_t<decltype(FieldPtr)>>::isFieldPointer)
    [[nodiscard]] auto get() const {
        using F = std::remove_cv_t<typename FieldPointerTraits<std::remove_cvref_t<decltype(FieldPtr)>>::FieldType>;
        constexpr auto kName = Detail::ResolveInterfaceMemberName<InterfaceType, FieldPtr>();
        return mObject.get<F>(kName);
    }

    template <auto FieldPtr, class Val>
        requires(FieldPointerTraits<std::remove_cvref_t<decltype(FieldPtr)>>::isFieldPointer &&
                 !FieldPointerTraits<std::remove_cvref_t<decltype(FieldPtr)>>::isConst)
    [[nodiscard]] auto set(const Val& value) const -> Expected<void> {
        using F              = FieldPointerTraits<std::remove_cvref_t<decltype(FieldPtr)>>::FieldType;
        constexpr auto kName = Detail::ResolveInterfaceMemberName<InterfaceType, FieldPtr>();
        return mObject.set<F>(kName, static_cast<const F&>(value));
    }

private:
    ObjectRef mObject;
};

template <class I>
struct DisableAggregate<Proxy<I>> : std::true_type {};

template <ReflectedClassType T>
[[nodiscard]] auto ClassDescriptorOf() -> const ClassDescriptor*;

namespace Detail {

    template <class T>
    [[nodiscard]] consteval auto ReflectedClassName() noexcept -> std::string_view {
        if constexpr (requires {
                          { Class<T>::name } -> std::convertible_to<std::string_view>;
                      }) {
            return Class<T>::name;
        } else {
            return shortTypeNameOf<T>.view();
        }
    }

    template <class T>
    using BaseClassOf = ReflectedBaseOf<T>;

    template <class Derived, class CurrentBase>
    void CollectBaseChain(std::vector<BaseCastEntry>& out) {
        if constexpr (!std::is_void_v<CurrentBase>) {
            static_assert(std::derived_from<Derived, CurrentBase>,
                          "CloverNT::Reflect: Class<Derived>::base must be an accessible base of Derived");
            out.push_back(BaseCastEntry{
                    .baseTypeId = typeIdOf<CurrentBase>,
                    .upcast     = +[](void* ptr) noexcept -> void* {
                        return static_cast<CurrentBase*>(static_cast<Derived*>(ptr));
                    },
            });
            CollectBaseChain<Derived, typename BaseClassOf<CurrentBase>::Type>(out);
        }
    }

    template <class Tuple>
    [[nodiscard]] auto ParamSchemasOf() -> std::span<const TypeSchema* const> {
        if constexpr (std::tuple_size_v<Tuple> == 0) {
            return {};
        } else {
            static const auto storage = []<std::size_t... Is>(std::index_sequence<Is...>) {
                return std::array<const TypeSchema*, sizeof...(Is)>{
                        SchemaOf<std::remove_cvref_t<std::tuple_element_t<Is, Tuple>>>()...};
            }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
            return storage;
        }
    }

    template <class Ret, class ArgsTuple>
    [[nodiscard]] auto CallableSchemaOf() -> const CallableSchema* {
        using EffectiveRet = IsExpected<Ret>::ValueType;
        static const CallableSchema schema{
                .returnType = SchemaOf<EffectiveRet>(),
                .paramTypes = ParamSchemasOf<ArgsTuple>(),
                .minArgs    = CountMinArgs<ArgsTuple>(std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{}),
        };
        return &schema;
    }

    template <class C, auto MethodPtr>
    [[nodiscard]] auto InvokeSingleMemberMethod(void*                        self,
                                                const bool                   isConstReceiver,
                                                std::span<const BridgeValue> args,
                                                BorrowLease*                 activeLease) -> Expected<BridgeValue> {
        using Traits    = MemberFunctionPointerTraits<std::remove_cvref_t<decltype(MethodPtr)>>;
        using R         = Traits::ReturnType;
        using ArgsTuple = Traits::ArgsTuple;

        if constexpr (!Traits::isConst) {
            if (isConstReceiver) {
                return BridgeUnexpected(BridgeErrorCode::ReadonlyViolation,
                                        "cannot call mutating method on read-only object");
            }
        }
        MarshalContext ctx{.activeLease = activeLease};
        auto           unpacked =
                UnpackBridgeArgs<ArgsTuple>(args, ctx, std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{});
        if (!unpacked) {
            return Unexpected(std::move(unpacked).error());
        }
        return InvokeAndMarshalReturn<R>(ctx, [&]() -> decltype(auto) {
            if constexpr (Traits::isConst) {
                const auto* obj = static_cast<const C*>(self);
                return std::apply([&](auto&... a) -> decltype(auto) { return (obj->*MethodPtr)(std::move(a)...); },
                                  *unpacked);
            } else {
                auto* obj = static_cast<C*>(self);
                return std::apply([&](auto&... a) -> decltype(auto) { return (obj->*MethodPtr)(std::move(a)...); },
                                  *unpacked);
            }
        });
    }

    template <class S>
    [[nodiscard]] consteval auto FastScalarKindOf() noexcept -> FastScalarKind {
        using CleanS = std::remove_cvref_t<S>;
        if constexpr (std::is_void_v<CleanS>) {
            return FastScalarKind::Void;
        } else if constexpr (std::same_as<CleanS, bool>) {
            return FastScalarKind::Bool;
        } else if constexpr (std::floating_point<CleanS>) {
            return FastScalarKind::Float64;
        } else if constexpr (std::integral<CleanS> && !std::same_as<CleanS, char> && sizeof(CleanS) <= 4) {
            return std::is_signed_v<CleanS> ? FastScalarKind::Int32 : FastScalarKind::Uint32;
        } else {
            return FastScalarKind::None;
        }
    }

    template <class ArgsTuple, std::size_t... Is>
    [[nodiscard]] consteval bool FastParamsCompatibleImpl(std::index_sequence<Is...>) noexcept {
        return ((!(std::is_reference_v<std::tuple_element_t<Is, ArgsTuple>> &&
                   !std::is_const_v<std::remove_reference_t<std::tuple_element_t<Is, ArgsTuple>>>) &&
                 FastScalarKindOf<std::tuple_element_t<Is, ArgsTuple>>() != FastScalarKind::None &&
                 FastScalarKindOf<std::tuple_element_t<Is, ArgsTuple>>() != FastScalarKind::Void) &&
                ... && true);
    }

    template <class C, class Desc>
    void AppendClassMemberDesc(std::vector<PropertyDescriptor>& props,
                               std::vector<MethodDescriptor>&   methods,
                               std::vector<CtorDescriptor>&     ctors,
                               const Desc&) {
        if constexpr (Desc::kind == MemberDescKind::Field) {
            constexpr auto kPtr = Desc::pointer;
            using Traits        = FieldPointerTraits<std::remove_cvref_t<decltype(kPtr)>>;
            using F             = std::remove_cv_t<typename Traits::FieldType>;
            PropertyDescriptor p{
                    .name        = Desc::name,
                    .schema      = SchemaOf<F>(),
                    .readonly    = Desc::isReadonly,
                    .transient   = Desc::isTransient,
                    .description = Desc::description,
                    .get         = +[](const void* self, BorrowLease* activeLease) -> Expected<BridgeValue> {
                        MarshalContext ctx{.activeLease = activeLease};
                        return ToBridge(static_cast<const C*>(self)->*kPtr, ctx);
                    },
                    .set      = nullptr,
                    .rawConst = +[](const void* self) noexcept -> AnyConstRef {
                        return MakeAnyConstRef(static_cast<const C*>(self)->*kPtr);
                    },
                    .rawMut = nullptr,
            };
            if constexpr (!Desc::isReadonly) {
                p.set = +[](void* self, const BridgeValue& val) -> Expected<void> {
                    auto converted = FromBridge<F>(val);
                    if (!converted) {
                        return Unexpected(PrependErrorPath(std::move(converted).error(), Desc::name));
                    }
                    static_cast<C*>(self)->*kPtr = std::move(*converted);
                    return {};
                };
                p.rawMut = +[](void* self) noexcept -> AnyRef { return MakeAnyRef(static_cast<C*>(self)->*kPtr); };
            }
            props.push_back(p);
        } else if constexpr (Desc::kind == MemberDescKind::Accessor) {
            constexpr auto kGet = Desc::getter;
            using GetTraits     = MemberFunctionPointerTraits<std::remove_cvref_t<decltype(kGet)>>;
            using ValType       = std::remove_cvref_t<typename IsExpected<typename GetTraits::ReturnType>::ValueType>;
            PropertyDescriptor p{
                    .name        = Desc::name,
                    .schema      = SchemaOf<ValType>(),
                    .readonly    = Desc::isReadonly,
                    .transient   = Desc::isTransient,
                    .description = Desc::description,
                    .get         = +[](const void* self, BorrowLease* activeLease) -> Expected<BridgeValue> {
                        return InvokeSingleMemberMethod<C, kGet>(const_cast<void*>(self), true, {}, activeLease);
                    },
                    .set = nullptr,
            };
            if constexpr (!Desc::isReadonly) {
                constexpr auto kSet = Desc::setter;
                p.set               = +[](void* self, const BridgeValue& val) -> Expected<void> {
                    const BridgeValue single[1]{val};
                    auto              res = InvokeSingleMemberMethod<C, kSet>(self, false, single, nullptr);
                    if (!res) {
                        return Unexpected(PrependErrorPath(std::move(res).error(), Desc::name));
                    }
                    return {};
                };
            }
            props.push_back(p);
        } else if constexpr (Desc::kind == MemberDescKind::Method) {
            constexpr auto kFn = Desc::pointer;
            using Traits       = MemberFunctionPointerTraits<std::remove_cvref_t<decltype(kFn)>>;
            using ArgsTuple    = Traits::ArgsTuple;
            using RetT         = std::remove_cv_t<typename Traits::ReturnType>;

            auto fastDesc = []() -> FastMethodDescriptor {
                constexpr FastScalarKind kRetKind = !std::is_reference_v<typename Traits::ReturnType>
                                                            ? FastScalarKindOf<RetT>()
                                                            : FastScalarKind::None;
                if constexpr (constexpr std::size_t kArity = std::tuple_size_v<ArgsTuple>;
                              kRetKind == FastScalarKind::None || kArity > 4) {
                    return {};
                } else {
                    constexpr bool kParamsOk = FastParamsCompatibleImpl<ArgsTuple>(std::make_index_sequence<kArity>{});
                    if constexpr (!kParamsOk) {
                        return {};
                    } else {
                        FastMethodDescriptor fd{};
                        fd.returnKind = kRetKind;
                        fd.arity      = static_cast<std::uint8_t>(kArity);
                        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                            ((fd.paramKinds[Is] = FastScalarKindOf<std::tuple_element_t<Is, ArgsTuple>>()), ...);
                        }(std::make_index_sequence<kArity>{});
                        fd.invoke = +[](void*                 self,
                                        const bool            isConstReceiver,
                                        const FastScalarSlot* rawArgs) -> Expected<FastScalarSlot> {
                            if constexpr (!Traits::isConst) {
                                if (isConstReceiver) {
                                    return BridgeUnexpected(BridgeErrorCode::ReadonlyViolation,
                                                            "cannot call mutating method on read-only object");
                                }
                            }
                            auto unpackSlot = []<class ParamT>(const FastScalarSlot& slot) -> Expected<ParamT> {
                                using CleanP = std::remove_cvref_t<ParamT>;
                                if constexpr (std::same_as<CleanP, bool>) {
                                    return slot.b;
                                } else if constexpr (std::floating_point<CleanP>) {
                                    return static_cast<CleanP>(slot.f64);
                                } else {
                                    const double d = slot.f64;
                                    if (!std::isfinite(d) || std::trunc(d) != d ||
                                        d < static_cast<double>((std::numeric_limits<CleanP>::min)()) ||
                                        d > static_cast<double>((std::numeric_limits<CleanP>::max)())) {
                                        return BridgeUnexpected(BridgeErrorCode::IntegerOverflow,
                                                                "fast call integer argument out of range");
                                    }
                                    return static_cast<CleanP>(d);
                                }
                            };
                            try {
                                return [&]<std::size_t... Is>(std::index_sequence<Is...>) -> Expected<FastScalarSlot> {
                                    std::tuple<Expected<std::remove_cvref_t<std::tuple_element_t<Is, ArgsTuple>>>...>
                                            converted{unpackSlot.template operator()<
                                                    std::remove_cvref_t<std::tuple_element_t<Is, ArgsTuple>>>(
                                                    rawArgs[Is])...};
                                    std::optional<Error> argErr;
                                    (
                                            [&] {
                                                if (!argErr && !std::get<Is>(converted)) {
                                                    argErr = std::get<Is>(converted).error();
                                                }
                                            }(),
                                            ...);
                                    if (argErr) {
                                        return Unexpected(*argErr);
                                    }
                                    FastScalarSlot out{};
                                    if constexpr (std::is_void_v<RetT>) {
                                        if constexpr (Traits::isConst) {
                                            (static_cast<const C*>(self)->*(Desc::pointer))(
                                                    *std::get<Is>(converted)...);
                                        } else {
                                            (static_cast<C*>(self)->*(Desc::pointer))(*std::get<Is>(converted)...);
                                        }
                                    } else {
                                        const auto r = [&] {
                                            if constexpr (Traits::isConst) {
                                                return (static_cast<const C*>(self)->*(Desc::pointer))(
                                                        *std::get<Is>(converted)...);
                                            } else {
                                                return (static_cast<C*>(self)->*(Desc::pointer))(
                                                        *std::get<Is>(converted)...);
                                            }
                                        }();
                                        if constexpr (constexpr FastScalarKind kInnerRet = FastScalarKindOf<RetT>();
                                                      kInnerRet == FastScalarKind::Bool) {
                                            out.b = static_cast<bool>(r);
                                        } else if constexpr (kInnerRet == FastScalarKind::Int32) {
                                            out.i32 = static_cast<std::int32_t>(r);
                                        } else if constexpr (kInnerRet == FastScalarKind::Uint32) {
                                            out.u32 = static_cast<std::uint32_t>(r);
                                        } else {
                                            out.f64 = static_cast<double>(r);
                                        }
                                    }
                                    return out;
                                }(std::make_index_sequence<kArity>{});
                            } catch (...) {
                                return Unexpected(FromCurrentException(
                                        ErrorCategory::Bridge,
                                        static_cast<std::int32_t>(BridgeErrorCode::ExecutionFailed)));
                            }
                        };
                        return fd;
                    }
                }
            }();

            methods.push_back(MethodDescriptor{
                    .name        = Desc::name,
                    .isConst     = Traits::isConst,
                    .minArity    = CountMinArgs<ArgsTuple>(std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{}),
                    .maxArity    = std::tuple_size_v<ArgsTuple>,
                    .signature   = CallableSchemaOf<typename Traits::ReturnType, ArgsTuple>(),
                    .invoke      = &InvokeSingleMemberMethod<C, kFn>,
                    .fast        = fastDesc,
                    .description = Desc::description,
            });
        } else if constexpr (Desc::kind == MemberDescKind::Overload) {
            [&]<FixedString Name, auto... Ptrs>(const OverloadDesc<Name, Ptrs...>&) {
                constexpr bool kAllConst =
                        (MemberFunctionPointerTraits<std::remove_cvref_t<decltype(Ptrs)>>::isConst && ...);
                constexpr std::size_t kMin = (std::min) ({CountMinArgs<
                        typename MemberFunctionPointerTraits<std::remove_cvref_t<decltype(Ptrs)>>::ArgsTuple>(
                        std::make_index_sequence<std::tuple_size_v<typename MemberFunctionPointerTraits<
                                std::remove_cvref_t<decltype(Ptrs)>>::ArgsTuple>>{})...});
                constexpr std::size_t kMax = (std::max) ({std::tuple_size_v<
                        typename MemberFunctionPointerTraits<std::remove_cvref_t<decltype(Ptrs)>>::ArgsTuple>...});
                methods.push_back(MethodDescriptor{
                        .name      = Desc::name,
                        .isConst   = kAllConst,
                        .minArity  = kMin,
                        .maxArity  = kMax,
                        .signature = nullptr,
                        .invoke    = +[](void*                              self,
                                         const bool                         isConstReceiver,
                                         const std::span<const BridgeValue> args,
                                         BorrowLease*                       activeLease) -> Expected<BridgeValue> {
                            std::optional<Expected<BridgeValue>> matched;
                            std::optional<Error>                 lastErr;
                            (void) (([&] {
                                        using T = MemberFunctionPointerTraits<std::remove_cvref_t<decltype(Ptrs)>>;
                                        using A = T::ArgsTuple;
                                        constexpr auto minA =
                                                CountMinArgs<A>(std::make_index_sequence<std::tuple_size_v<A>>{});
                                        if (args.size() < minA || args.size() > std::tuple_size_v<A>) {
                                            return false;
                                        }
                                        auto res = InvokeSingleMemberMethod<C, Ptrs>(
                                                self, isConstReceiver, args, activeLease);
                                        if (res) {
                                            matched.emplace(std::move(res));
                                            return true;
                                        }
                                        lastErr = std::move(res).error();
                                        return false;
                                    }()) ||
                                    ...);
                            if (matched) {
                                return std::move(*matched);
                            }
                            if (lastErr) {
                                return Unexpected(*lastErr);
                            }
                            return BridgeUnexpected(BridgeErrorCode::ArityMismatch,
                                                    "no overload of '" + std::string(Desc::name) + "' accepts " +
                                                            std::to_string(args.size()) + " argument(s)");
                        },
                });
            }(Desc{});
        } else if constexpr (Desc::kind == MemberDescKind::Ctor) {
            using ArgsTuple = Desc::ArgsTuple;
            ctors.push_back(CtorDescriptor{
                    .minArity   = CountMinArgs<ArgsTuple>(std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{}),
                    .maxArity   = std::tuple_size_v<ArgsTuple>,
                    .paramTypes = ParamSchemasOf<ArgsTuple>(),
                    .construct =
                            +[](std::span<const BridgeValue> args) -> Expected<std::shared_ptr<RevocableObjectCell>> {
                        MarshalContext ctx{};
                        auto           unpacked = UnpackBridgeArgs<ArgsTuple>(
                                args, ctx, std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{});
                        if (!unpacked) {
                            return Unexpected(std::move(unpacked).error());
                        }
                        try {
                            auto instance = std::apply([](auto&... a) { return std::make_shared<C>(std::move(a)...); },
                                                       *unpacked);
                            auto owner    = CurrentOwnerPluginName();
                            auto cell     = RevocableObjectCell::create(instance,
                                                                        instance.get(),
                                                                        ClassDescriptorOf<C>(),
                                                                        false,
                                                                        owner,
                                                                        AcquirePluginActivity(owner));
                            RegisterPluginObjectCell(owner, cell);
                            return cell;
                        } catch (...) {
                            return Unexpected(
                                    FromCurrentException(ErrorCategory::Bridge,
                                                         static_cast<std::int32_t>(BridgeErrorCode::ExecutionFailed)));
                        }
                    },
            });
        }
    }

} // namespace Detail

template <ReflectedClassType T>
[[nodiscard]] auto ClassDescriptorOf() -> const ClassDescriptor* {
    using Clean = std::remove_cvref_t<T>;
    using Base  = Detail::BaseClassOf<Clean>::Type;

    struct Holder {
        ClassDescriptor                 desc{.name = Detail::ReflectedClassName<Clean>(), .typeId = typeIdOf<Clean>};
        std::vector<BaseCastEntry>      bases;
        std::vector<PropertyDescriptor> props;
        std::vector<MethodDescriptor>   methods;
        std::vector<CtorDescriptor>     ctors;
    };

    static Holder         holder{};
    static std::once_flag initFlag;
    thread_local bool     initializing = false;
    if (!initializing) {
        std::call_once(initFlag, [] {
            initializing = true;
            struct ResetGuard {
                bool& flag;
                ~ResetGuard() {
                    flag = false;
                }
            } guard{initializing};

            if constexpr (!std::is_void_v<Base>) {
                holder.desc.base = ClassDescriptorOf<Base>();
                Detail::CollectBaseChain<Clean, Base>(holder.bases);
                holder.desc.baseChain = holder.bases;
            }
            if constexpr (requires { Class<Clean>::members; }) {
                std::apply(
                        [&](const auto&... m) {
                            (Detail::AppendClassMemberDesc<Clean>(holder.props, holder.methods, holder.ctors, m), ...);
                        },
                        Class<Clean>::members);
            }
            holder.desc.properties = holder.props;
            holder.desc.methods    = holder.methods;
            holder.desc.ctors      = holder.ctors;
        });
    }
    return &holder.desc;
}

template <ReflectedInterfaceType I>
[[nodiscard]] auto InterfaceDescriptorOf() -> const InterfaceDescriptor* {
    using Clean = std::remove_cvref_t<I>;

    struct Holder {
        InterfaceDescriptor                     desc{};
        std::vector<InterfaceMemberRequirement> reqs;
    };

    static Holder            holder{};
    static std::once_flag    initFlag;
    static thread_local bool initializing = false;
    if (!initializing) {
        std::call_once(initFlag, [] {
            initializing = true;
            struct ResetGuard {
                bool& flag;
                ~ResetGuard() {
                    flag = false;
                }
            } guard{initializing};

            if constexpr (requires {
                              { Interface<Clean>::name } -> std::convertible_to<std::string_view>;
                          }) {
                holder.desc.name = Interface<Clean>::name;
            } else {
                holder.desc.name = shortTypeNameOf<Clean>.view();
            }
            holder.desc.typeId = typeIdOf<Clean>;
            if constexpr (requires { Interface<Clean>::members; }) {
                std::apply(
                        [&](const auto&... m) {
                            (
                                    [&]<typename T0>([[maybe_unused]] const T0& d) {
                                        using D = std::remove_cvref_t<T0>;
                                        if constexpr (D::kind == MemberDescKind::Method ||
                                                      D::kind == MemberDescKind::Overload) {
                                            holder.reqs.push_back(
                                                    {.name = D::name, .isMethod = true, .readonly = true});
                                        } else if constexpr (D::kind == MemberDescKind::Field ||
                                                             D::kind == MemberDescKind::Accessor) {
                                            holder.reqs.push_back(
                                                    {.name = D::name, .isMethod = false, .readonly = D::isReadonly});
                                        }
                                    }(m),
                                    ...);
                        },
                        Interface<Clean>::members);
            }
            holder.desc.requirements = holder.reqs;
        });
    }
    return &holder.desc;
}

template <>
struct MarshalTraits<BridgeValue> {
    static auto toBridge(const BridgeValue& v, MarshalContext&) -> Expected<BridgeValue> {
        return v;
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<BridgeValue> {
        return v;
    }
};

template <>
struct MarshalTraits<std::nullptr_t> {
    static auto toBridge(std::nullptr_t, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{nullptr};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<std::nullptr_t> {
        if (!v.isNull()) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected null, got " + std::string(v.kindName()));
        }
        return nullptr;
    }
};

template <>
struct MarshalTraits<std::nullopt_t> {
    static auto toBridge(std::nullopt_t, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{nullptr};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<std::nullopt_t> {
        if (!v.isNull()) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected null, got " + std::string(v.kindName()));
        }
        return std::nullopt;
    }
};

template <>
struct MarshalTraits<bool> {
    static auto toBridge(const bool v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{v};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<bool> {
        if (const auto* b = std::get_if<bool>(&v.data)) {
            return *b;
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected boolean, got " + std::string(v.kindName()));
    }
};

template <std::integral Int>
    requires(!std::same_as<Int, bool>)
struct MarshalTraits<Int> {
    static constexpr std::int64_t  kMaxSafeJsInt  = 9007199254740991ll;  // 2^53 - 1
    static constexpr std::uint64_t kMaxSafeJsUInt = 9007199254740991ull; // 2^53 - 1

    static auto toBridge(const Int v, MarshalContext&) -> Expected<BridgeValue> {
        if constexpr (std::is_signed_v<Int>) {
            return BridgeValue{static_cast<std::int64_t>(v)};
        } else {
            return BridgeValue{static_cast<std::uint64_t>(v)};
        }
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<Int> {
        constexpr auto lo = (std::numeric_limits<Int>::min)();
        constexpr auto hi = (std::numeric_limits<Int>::max)();

        if (const auto* i = std::get_if<std::int64_t>(&v.data)) {
            if constexpr (std::is_signed_v<Int>) {
                if (*i < static_cast<std::int64_t>(lo) || *i > static_cast<std::int64_t>(hi)) {
                    return BridgeUnexpected(BridgeErrorCode::IntegerOverflow,
                                            "integer " + std::to_string(*i) + " out of range for " +
                                                    std::string(shortTypeNameOf<Int>.view()));
                }
                return static_cast<Int>(*i);
            } else {
                if (*i < 0 || static_cast<std::uint64_t>(*i) > static_cast<std::uint64_t>(hi)) {
                    return BridgeUnexpected(BridgeErrorCode::IntegerOverflow,
                                            "integer " + std::to_string(*i) + " out of range for unsigned " +
                                                    std::string(shortTypeNameOf<Int>.view()));
                }
                return static_cast<Int>(static_cast<std::uint64_t>(*i));
            }
        }
        if (const auto* u = std::get_if<std::uint64_t>(&v.data)) {
            if (*u > static_cast<std::uint64_t>(hi)) {
                return BridgeUnexpected(BridgeErrorCode::IntegerOverflow,
                                        "unsigned integer " + std::to_string(*u) + " out of range for " +
                                                std::string(shortTypeNameOf<Int>.view()));
            }
            return static_cast<Int>(*u);
        }
        if (const auto* d = std::get_if<double>(&v.data)) {
            if (!std::isfinite(*d) || std::trunc(*d) != *d) {
                return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                        "expected an exact integer, got non-integer number");
            }
            if constexpr (std::is_signed_v<Int>) {
                if (*d < -static_cast<double>(kMaxSafeJsInt) || *d > static_cast<double>(kMaxSafeJsInt)) {
                    return BridgeUnexpected(
                            BridgeErrorCode::IntegerOverflow,
                            "number exceeds 53-bit safe integer precision; use BigInt for 64-bit integers");
                }
                const auto iv = static_cast<std::int64_t>(*d);
                if (iv < static_cast<std::int64_t>(lo) || iv > static_cast<std::int64_t>(hi)) {
                    return BridgeUnexpected(BridgeErrorCode::IntegerOverflow,
                                            "integer out of range for " + std::string(shortTypeNameOf<Int>.view()));
                }
                return static_cast<Int>(iv);
            } else {
                if (*d < 0.0 || *d > static_cast<double>(kMaxSafeJsUInt)) {
                    return BridgeUnexpected(BridgeErrorCode::IntegerOverflow,
                                            "number out of unsigned safe integer range");
                }
                const auto uv = static_cast<std::uint64_t>(*d);
                if (uv > static_cast<std::uint64_t>(hi)) {
                    return BridgeUnexpected(BridgeErrorCode::IntegerOverflow,
                                            "integer out of range for " + std::string(shortTypeNameOf<Int>.view()));
                }
                return static_cast<Int>(uv);
            }
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                "expected integer (" + std::string(shortTypeNameOf<Int>.view()) + "), got " +
                                        std::string(v.kindName()));
    }
};

template <std::floating_point Float>
struct MarshalTraits<Float> {
    static auto toBridge(const Float v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{static_cast<double>(v)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<Float> {
        if (const auto* d = std::get_if<double>(&v.data)) {
            return static_cast<Float>(*d);
        }
        if (const auto* i = std::get_if<std::int64_t>(&v.data)) {
            return static_cast<Float>(*i);
        }
        if (const auto* u = std::get_if<std::uint64_t>(&v.data)) {
            return static_cast<Float>(*u);
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected number, got " + std::string(v.kindName()));
    }
};

template <class E>
    requires std::is_enum_v<E>
struct MarshalTraits<E> {
    using Underlying = std::underlying_type_t<E>;

    static auto toBridge(const E v, MarshalContext& ctx) -> Expected<BridgeValue> {
        return MarshalTraits<Underlying>::toBridge(static_cast<Underlying>(v), ctx);
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<E> {
        if (const auto* str = std::get_if<std::string>(&v.data)) {
            if (const auto byName = EnumFromName<E>(*str)) {
                return *byName;
            }
            return BridgeUnexpected(BridgeErrorCode::EnumOutOfRange,
                                    "unknown enumerator '" + *str + "' for " + std::string(shortTypeNameOf<E>.view()));
        }
        auto raw = MarshalTraits<Underlying>::fromBridge(v, ctx);
        if (!raw) {
            return Unexpected(std::move(raw).error());
        }
        return static_cast<E>(*raw);
    }
};

template <>
struct MarshalTraits<std::string> {
    static auto toBridge(const std::string& v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{v};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<std::string> {
        if (const auto* s = std::get_if<std::string>(&v.data)) {
            return *s;
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected string, got " + std::string(v.kindName()));
    }
};

template <>
struct MarshalTraits<std::string_view> {
    static auto toBridge(const std::string_view v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{std::string{v}};
    }
};

template <std::size_t N>
struct MarshalTraits<char[N]> {
    static auto toBridge(const char (&v)[N], MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{std::string{v}};
    }
};

template <>
struct MarshalTraits<const char*> {
    static auto toBridge(const char* const v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{v != nullptr ? std::string{v} : std::string{}};
    }
};

template <>
struct MarshalTraits<std::vector<std::uint8_t>> {
    static auto toBridge(const std::vector<std::uint8_t>& v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{BridgeValue::Bytes{v}};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<std::vector<std::uint8_t>> {
        if (const auto* bytes = std::get_if<BridgeValue::Bytes>(&v.data)) {
            return *bytes;
        }
        if (const auto* typed = std::get_if<BridgeTypedBytes>(&v.data)) {
            if (!typed->buffer.alive()) {
                return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
            }
            const auto span = typed->buffer.u8Span();
            return std::vector<std::uint8_t>{span.begin(), span.end()};
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected bytes, got " + std::string(v.kindName()));
    }
};

template <>
struct MarshalTraits<std::span<const std::uint8_t>> {
    static auto toBridge(const std::span<const std::uint8_t> v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{BridgeValue::Bytes{v.begin(), v.end()}};
    }
};

template <std::size_t N>
struct MarshalTraits<std::array<std::uint8_t, N>> {
    static auto toBridge(const std::array<std::uint8_t, N>& v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{BridgeValue::Bytes{v.begin(), v.end()}};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<std::array<std::uint8_t, N>> {
        std::span<const std::uint8_t> span;
        if (const auto* bytes = std::get_if<BridgeValue::Bytes>(&v.data)) {
            span = *bytes;
        } else if (const auto* typed = std::get_if<BridgeTypedBytes>(&v.data)) {
            if (!typed->buffer.alive()) {
                return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
            }
            span = typed->buffer.u8Span();
        } else {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                    "expected bytes[" + std::to_string(N) + "], got " + std::string(v.kindName()));
        }
        if (span.size() != N) {
            return BridgeUnexpected(BridgeErrorCode::ArityMismatch,
                                    "expected bytes of length " + std::to_string(N) + ", got length " +
                                            std::to_string(span.size()));
        }
        std::array<std::uint8_t, N> out{};
        for (std::size_t i = 0; i < N; ++i) {
            out[i] = span[i];
        }
        return out;
    }
};

template <>
struct MarshalTraits<ByteBuffer> {
    static auto toBridge(const ByteBuffer& v, MarshalContext&) -> Expected<BridgeValue> {
        if (!v.alive()) {
            return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
        }
        return BridgeValue{BridgeTypedBytes{
                .buffer        = v,
                .elementKind   = ScalarElementKind::Uint8,
                .asArrayBuffer = v.isShared(),
        }};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<ByteBuffer> {
        if (const auto* typed = std::get_if<BridgeTypedBytes>(&v.data)) {
            if (!typed->buffer.alive()) {
                return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
            }
            return typed->buffer;
        }
        if (const auto* bytes = std::get_if<BridgeValue::Bytes>(&v.data)) {
            return ByteBuffer::copyOf(std::span{bytes->data(), bytes->size()});
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                "expected bytes or buffer, got " + std::string(v.kindName()));
    }
};

template <>
struct MarshalTraits<ByteView> {
    static auto toBridge(const ByteView& v, MarshalContext&) -> Expected<BridgeValue> {
        auto s = v.span();
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        return BridgeValue{BridgeTypedBytes{
                .buffer        = ByteBuffer::copyOf(*s),
                .elementKind   = ScalarElementKind::Uint8,
                .asArrayBuffer = false,
        }};
    }

    static auto fromBridge(const BridgeValue& v, const MarshalContext& ctx) -> Expected<ByteView> {
        if (const auto* typed = std::get_if<BridgeTypedBytes>(&v.data)) {
            if (!typed->buffer.alive()) {
                return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
            }
            if (typed->buffer.block() && typed->buffer.block()->isUserResizable() && !typed->buffer.isShared()) {
                return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                        "resizable buffer cannot be borrowed as zero-copy ByteView");
            }
            std::shared_ptr<BorrowLease> subLease;
            if (ctx.activeLease != nullptr) {
                subLease = std::make_shared<BorrowLease>();
                ctx.activeLease->addRevokeHook([subLease]() noexcept { subLease->revoke(); });
            }
            if (typed->buffer.block() && typed->buffer.block()->mode() == BufferBackingMode::ExternalOwned) {
                if (const auto& leaseCopy = subLease) {
                    if (const auto token =
                                typed->buffer.block()->addRevokeHook([leaseCopy]() noexcept { leaseCopy->revoke(); });
                        token != 0) {
                        std::weak_ptr weakBlock = typed->buffer.block();
                        leaseCopy->addRevokeHook([weakBlock = std::move(weakBlock), token]() noexcept {
                            if (const auto blk = weakBlock.lock()) {
                                blk->removeRevokeHook(token);
                            }
                        });
                    }
                }
            }
            return ByteView{typed->buffer.data(), typed->buffer.size(), std::move(subLease)};
        }
        if (const auto* bytes = std::get_if<BridgeValue::Bytes>(&v.data)) {
            std::shared_ptr<BorrowLease> subLease;
            if (ctx.activeLease != nullptr) {
                subLease = std::make_shared<BorrowLease>();
                ctx.activeLease->addRevokeHook([subLease]() noexcept { subLease->revoke(); });
            }
            return ByteView{reinterpret_cast<const std::byte*>(bytes->data()), bytes->size(), std::move(subLease)};
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                "expected bytes or buffer, got " + std::string(v.kindName()));
    }
};

template <TypedScalarElement T>
struct MarshalTraits<TypedBuffer<T>> {
    static auto toBridge(const TypedBuffer<T>& v, MarshalContext&) -> Expected<BridgeValue> {
        if (!v.alive()) {
            return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
        }
        return BridgeValue{BridgeTypedBytes{
                .buffer        = v.bytes(),
                .elementKind   = TypedBuffer<T>::kElementKind,
                .asArrayBuffer = false,
        }};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<TypedBuffer<T>> {
        if (const auto* typed = std::get_if<BridgeTypedBytes>(&v.data)) {
            if (!typed->asArrayBuffer && typed->elementKind != TypedBuffer<T>::kElementKind &&
                !(TypedBuffer<T>::kElementKind == ScalarElementKind::Uint8 &&
                  typed->elementKind == ScalarElementKind::Uint8)) {
                return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                        "expected " + std::string(TypedBuffer<T>::kElementName) + " buffer, got " +
                                                std::string(v.kindName()));
            }
            return TypedBuffer<T>::fromBytes(typed->buffer);
        }
        if constexpr (TypedBuffer<T>::kElementKind == ScalarElementKind::Uint8) {
            if (const auto* bytes = std::get_if<BridgeValue::Bytes>(&v.data)) {
                return TypedBuffer<T>::fromBytes(ByteBuffer::copyOf(std::span{bytes->data(), bytes->size()}));
            }
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                "expected " + std::string(TypedBuffer<T>::kElementName) + " buffer, got " +
                                        std::string(v.kindName()));
    }
};

template <TypedScalarElement T>
struct MarshalTraits<TypedView<T>> {
    static auto toBridge(const TypedView<T>& v, MarshalContext&) -> Expected<BridgeValue> {
        auto s = v.span();
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        auto copied = TypedBuffer<std::remove_cv_t<T>>::copyOf(*s);
        return BridgeValue{BridgeTypedBytes{
                .buffer        = copied.bytes(),
                .elementKind   = TypedView<T>::kElementKind,
                .asArrayBuffer = false,
        }};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<TypedView<T>> {
        if (const auto* typed = std::get_if<BridgeTypedBytes>(&v.data)) {
            if (!typed->buffer.alive()) {
                return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
            }
            if (typed->buffer.block() && typed->buffer.block()->isUserResizable() && !typed->buffer.isShared()) {
                return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                        "resizable buffer cannot be borrowed as zero-copy TypedView");
            }
            if (!typed->asArrayBuffer && typed->elementKind != TypedView<T>::kElementKind) {
                return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                        "expected " + std::string(TypedView<T>::kElementName) + " view, got " +
                                                std::string(v.kindName()));
            }
            auto checked = TypedBuffer<const std::remove_cv_t<T>>::fromBytes(typed->buffer);
            if (!checked) {
                return Unexpected(std::move(checked).error());
            }
            std::shared_ptr<BorrowLease> subLease;
            if (ctx.activeLease != nullptr) {
                subLease = std::make_shared<BorrowLease>();
                ctx.activeLease->addRevokeHook([subLease]() noexcept { subLease->revoke(); });
            }
            if (typed->buffer.block() && typed->buffer.block()->mode() == BufferBackingMode::ExternalOwned &&
                subLease) {
                const auto& leaseCopy = subLease;
                const auto  token =
                        typed->buffer.block()->addRevokeHook([leaseCopy]() noexcept { leaseCopy->revoke(); });
                if (token != 0) {
                    std::weak_ptr weakBlock = typed->buffer.block();
                    leaseCopy->addRevokeHook([weakBlock = std::move(weakBlock), token]() noexcept {
                        if (const auto blk = weakBlock.lock()) {
                            blk->removeRevokeHook(token);
                        }
                    });
                }
            }
            return TypedView<T>{checked->data(), checked->size(), std::move(subLease)};
        }
        if constexpr (TypedView<T>::kElementKind == ScalarElementKind::Uint8) {
            if (const auto* bytes = std::get_if<BridgeValue::Bytes>(&v.data)) {
                std::shared_ptr<BorrowLease> subLease;
                if (ctx.activeLease != nullptr) {
                    subLease = std::make_shared<BorrowLease>();
                    ctx.activeLease->addRevokeHook([subLease]() noexcept { subLease->revoke(); });
                }
                return TypedView<T>{reinterpret_cast<const TypedView<T>::ElementType*>(bytes->data()),
                                    bytes->size(),
                                    std::move(subLease)};
            }
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                "expected " + std::string(TypedView<T>::kElementName) + " view, got " +
                                        std::string(v.kindName()));
    }
};

template <class T>
struct MarshalTraits<std::optional<T>> {
    static auto toBridge(const std::optional<T>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        if (!v.has_value()) {
            return BridgeValue{nullptr};
        }
        return Reflect::ToBridge(*v, ctx);
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::optional<T>> {
        if (v.isNull()) {
            return std::optional<T>{std::nullopt};
        }
        auto inner = Reflect::FromBridge<T>(v, ctx);
        if (!inner) {
            return Unexpected(std::move(inner).error());
        }
        return std::optional<T>{std::move(*inner)};
    }
};

template <class... Ts>
struct MarshalTraits<std::variant<Ts...>> {
    static auto toBridge(const std::variant<Ts...>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        return std::visit([&](const auto& alt) { return Reflect::ToBridge(alt, ctx); }, v);
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::variant<Ts...>> {
        std::optional<std::variant<Ts...>> matched;
        (void) (([&]<class Alt>(std::type_identity<Alt>) {
                    auto res = Reflect::FromBridge<Alt>(v, ctx);
                    if (res) {
                        matched.emplace(std::in_place_type<Alt>, std::move(*res));
                        return true;
                    }
                    return false;
                }(std::type_identity<Ts>{})) ||
                ...);
        if (!matched) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                    "value of type " + std::string(v.kindName()) +
                                            " did not match any variant alternative");
        }
        return std::move(*matched);
    }
};

template <class A, class B>
struct MarshalTraits<std::pair<A, B>> {
    static auto toBridge(const std::pair<A, B>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        auto first = Reflect::ToBridge(v.first, ctx);
        if (!first) {
            return Unexpected(PrependErrorPath(std::move(first).error(), "[0]"));
        }
        auto second = Reflect::ToBridge(v.second, ctx);
        if (!second) {
            return Unexpected(PrependErrorPath(std::move(second).error(), "[1]"));
        }
        BridgeValue::Array arr;
        arr.reserve(2);
        arr.push_back(std::move(*first));
        arr.push_back(std::move(*second));
        return BridgeValue{std::move(arr)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::pair<A, B>> {
        const auto* arr = std::get_if<BridgeValue::Array>(&v.data);
        if (arr == nullptr || arr->size() != 2) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected 2-element tuple array");
        }
        auto first = Reflect::FromBridge<A>((*arr)[0], ctx);
        if (!first) {
            return Unexpected(PrependErrorPath(std::move(first).error(), "[0]"));
        }
        auto second = Reflect::FromBridge<B>((*arr)[1], ctx);
        if (!second) {
            return Unexpected(PrependErrorPath(std::move(second).error(), "[1]"));
        }
        return std::pair<A, B>{std::move(*first), std::move(*second)};
    }
};

template <class... Ts>
struct MarshalTraits<std::tuple<Ts...>> {
    static auto toBridge(const std::tuple<Ts...>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        BridgeValue::Array arr;
        arr.reserve(sizeof...(Ts));
        std::optional<Error> err;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if (err) {
                            return;
                        }
                        auto elem = Reflect::ToBridge(std::get<Is>(v), ctx);
                        if (!elem) {
                            err = PrependErrorPath(std::move(elem).error(), "[" + std::to_string(Is) + "]");
                            return;
                        }
                        arr.push_back(std::move(*elem));
                    }(),
                    ...);
        }(std::index_sequence_for<Ts...>{});
        if (err) {
            return Unexpected(*err);
        }
        return BridgeValue{std::move(arr)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::tuple<Ts...>> {
        const auto* arr = std::get_if<BridgeValue::Array>(&v.data);
        if (arr == nullptr || arr->size() != sizeof...(Ts)) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                    "expected " + std::to_string(sizeof...(Ts)) + "-element tuple array");
        }
        std::tuple<Ts...>    out{};
        std::optional<Error> err;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if (err) {
                            return;
                        }
                        auto elem = Reflect::FromBridge<Ts>((*arr)[Is], ctx);
                        if (!elem) {
                            err = PrependErrorPath(std::move(elem).error(), "[" + std::to_string(Is) + "]");
                            return;
                        }
                        std::get<Is>(out) = std::move(*elem);
                    }(),
                    ...);
        }(std::index_sequence_for<Ts...>{});
        if (err) {
            return Unexpected(*err);
        }
        return out;
    }
};

template <class T>
    requires(!std::same_as<T, std::uint8_t>)
struct MarshalTraits<std::vector<T>> {
    static auto toBridge(const std::vector<T>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        BridgeValue::Array arr;
        arr.reserve(v.size());
        for (std::size_t i = 0; i < v.size(); ++i) {
            auto elem = Reflect::ToBridge(v[i], ctx);
            if (!elem) {
                return Unexpected(PrependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
            }
            arr.push_back(std::move(*elem));
        }
        return BridgeValue{std::move(arr)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::vector<T>> {
        if constexpr (TypedScalarElement<T>) {
            if (const auto* typed = std::get_if<BridgeTypedBytes>(&v.data)) {
                if (!typed->buffer.alive()) {
                    return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
                }
                if (typed->elementKind == ScalarElementTraits<std::remove_cv_t<T>>::kind) {
                    if (const std::size_t byteLen = typed->buffer.size(); byteLen % sizeof(T) == 0) {
                        std::vector<T> out(byteLen / sizeof(T));
                        if (!out.empty()) {
                            std::memcpy(out.data(), typed->buffer.data(), byteLen);
                        }
                        return out;
                    }
                }
            }
        }
        const auto* arr = std::get_if<BridgeValue::Array>(&v.data);
        if (arr == nullptr) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected array, got " + std::string(v.kindName()));
        }
        std::vector<T> out;
        out.reserve(arr->size());
        for (std::size_t i = 0; i < arr->size(); ++i) {
            auto elem = Reflect::FromBridge<T>((*arr)[i], ctx);
            if (!elem) {
                return Unexpected(PrependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
            }
            out.push_back(std::move(*elem));
        }
        return out;
    }
};

template <class T, std::size_t N>
    requires(!std::same_as<T, std::uint8_t>)
struct MarshalTraits<std::array<T, N>> {
    static auto toBridge(const std::array<T, N>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        BridgeValue::Array arr;
        arr.reserve(N);
        for (std::size_t i = 0; i < N; ++i) {
            auto elem = Reflect::ToBridge(v[i], ctx);
            if (!elem) {
                return Unexpected(PrependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
            }
            arr.push_back(std::move(*elem));
        }
        return BridgeValue{std::move(arr)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::array<T, N>> {
        const auto* arr = std::get_if<BridgeValue::Array>(&v.data);
        if (arr == nullptr || arr->size() != N) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected array of length " + std::to_string(N));
        }
        std::array<T, N> out{};
        for (std::size_t i = 0; i < N; ++i) {
            auto elem = Reflect::FromBridge<T>((*arr)[i], ctx);
            if (!elem) {
                return Unexpected(PrependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
            }
            out[i] = std::move(*elem);
        }
        return out;
    }
};

template <class V, class Compare, class Alloc>
struct MarshalTraits<std::map<std::string, V, Compare, Alloc>> {
    using MapType = std::map<std::string, V, Compare, Alloc>;

    static auto toBridge(const MapType& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        BridgeValue::Object obj;
        obj.reserve(v.size());
        for (const auto& [k, val]: v) {
            auto elem = Reflect::ToBridge(val, ctx);
            if (!elem) {
                return Unexpected(PrependErrorPath(std::move(elem).error(), "." + k));
            }
            obj.emplace_back(k, std::move(*elem));
        }
        return BridgeValue{std::move(obj)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<MapType> {
        if (const auto* obj = std::get_if<BridgeValue::Object>(&v.data)) {
            MapType out;
            for (const auto& [k, val]: *obj) {
                auto elem = Reflect::FromBridge<V>(val, ctx);
                if (!elem) {
                    return Unexpected(PrependErrorPath(std::move(elem).error(), "." + k));
                }
                out.insert_or_assign(k, std::move(*elem));
            }
            return out;
        }
        if (const auto* remote = std::get_if<RemoteObject>(&v.data); remote != nullptr && *remote) {
            auto keys = (*remote)->propertyNames();
            if (!keys) {
                return Unexpected(std::move(keys).error());
            }
            MapType out;
            for (const auto& k: *keys) {
                auto rawProp = (*remote)->getProperty(k);
                if (!rawProp) {
                    return Unexpected(PrependErrorPath(std::move(rawProp).error(), "." + k));
                }
                auto elem = Reflect::FromBridge<V>(*rawProp, ctx);
                if (!elem) {
                    return Unexpected(PrependErrorPath(std::move(elem).error(), "." + k));
                }
                out.insert_or_assign(k, std::move(*elem));
            }
            return out;
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected object map, got " + std::string(v.kindName()));
    }
};

template <class V, class Hash, class Eq, class Alloc>
struct MarshalTraits<std::unordered_map<std::string, V, Hash, Eq, Alloc>> {
    using MapType = std::unordered_map<std::string, V, Hash, Eq, Alloc>;

    static auto toBridge(const MapType& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        BridgeValue::Object obj;
        obj.reserve(v.size());
        for (const auto& [k, val]: v) {
            auto elem = Reflect::ToBridge(val, ctx);
            if (!elem) {
                return Unexpected(PrependErrorPath(std::move(elem).error(), "." + k));
            }
            obj.emplace_back(k, std::move(*elem));
        }
        return BridgeValue{std::move(obj)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<MapType> {
        auto ordered = MarshalTraits<std::map<std::string, V>>::fromBridge(v, ctx);
        if (!ordered) {
            return Unexpected(std::move(ordered).error());
        }
        return MapType{ordered->begin(), ordered->end()};
    }
};

template <class T>
struct MarshalTraits<Async<T>> {
    static auto toBridge(const Async<T>& v, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeValue{v.rawState()};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<Async<T>> {
        if (const auto* async = std::get_if<BridgeAsync>(&v.data); async != nullptr && *async) {
            return Async<T>{*async};
        }
        if constexpr (std::is_void_v<T>) {
            return Async<>::resolved();
        } else {
            auto direct = Reflect::FromBridge<T>(v, ctx);
            if (!direct) {
                return Unexpected(std::move(direct).error());
            }
            return Async<T>::resolved(*direct);
        }
    }
};

template <class R, class... Args>
struct MarshalTraits<Callable<R(Args...)>> {
    static auto toBridge(const Callable<R(Args...)>& v, MarshalContext&) -> Expected<BridgeValue> {
        if (!v.valid()) {
            return BridgeValue{nullptr};
        }
        return BridgeValue{v.raw()};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<Callable<R(Args...)>> {
        if (const auto* fn = std::get_if<BridgeCallable>(&v.data); fn != nullptr && *fn) {
            return Callable<R(Args...)>{*fn};
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "expected function, got " + std::string(v.kindName()));
    }
};

template <class R, class... Args>
struct MarshalTraits<std::function<R(Args...)>> {
    static auto toBridge(const std::function<R(Args...)>& v, MarshalContext&) -> Expected<BridgeValue> {
        if (!v) {
            return BridgeValue{nullptr};
        }
        return BridgeValue{Detail::MakeCppBridgeCallable<std::function<R(Args...)>, R, Args...>(v)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::function<R(Args...)>> {
        if (v.isNull()) {
            return std::function<R(Args...)>{};
        }
        auto callable = MarshalTraits<Callable<R(Args...)>>::fromBridge(v, ctx);
        if (!callable) {
            return Unexpected(std::move(callable).error());
        }
        return std::function<R(Args...)>{
                [c = std::move(*callable)](Args... args) -> R { return c(std::forward<Args>(args)...); }};
    }
};

template <class Fn>
    requires(MonomorphicCallable<Fn> && !ReflectedClassType<Fn> && !ReflectedAggregate<Fn> && !std::is_function_v<Fn> &&
             !std::is_pointer_v<Fn> && !Detail::IsOptional<Fn>::value && !DisableAggregate<Fn>::value)
struct MarshalTraits<Fn> {
    using Traits = CallableTraits<Fn>;

    static auto toBridge(const Fn& fn, MarshalContext&) -> Expected<BridgeValue> {
        return [&]<class... Args>(std::type_identity<std::tuple<Args...>>) -> Expected<BridgeValue> {
            return BridgeValue{Detail::MakeCppBridgeCallable<Fn, typename Traits::ReturnType, Args...>(fn)};
        }(std::type_identity<typename Traits::ArgsTuple>{});
    }
};

template <>
struct MarshalTraits<ObjectRef> {
    static auto toBridge(const ObjectRef& v, MarshalContext&) -> Expected<BridgeValue> {
        if (!v.valid()) {
            return BridgeValue{nullptr};
        }
        return BridgeValue{v.raw()};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<ObjectRef> {
        if (const auto* remote = std::get_if<RemoteObject>(&v.data); remote != nullptr && *remote) {
            return ObjectRef{*remote};
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                "expected object reference, got " + std::string(v.kindName()));
    }
};

template <class I>
struct MarshalTraits<Proxy<I>> {
    static auto toBridge(const Proxy<I>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        return MarshalTraits<ObjectRef>::toBridge(v.object(), ctx);
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<Proxy<I>> {
        auto obj = MarshalTraits<ObjectRef>::fromBridge(v, ctx);
        if (!obj) {
            return Unexpected(std::move(obj).error());
        }
        if constexpr (ReflectedInterfaceType<I>) {
            if (obj->canAccessSync()) {
                for (const auto* desc = InterfaceDescriptorOf<I>(); const auto& req: desc->requirements) {
                    auto exists = obj->has(req.name);
                    if (!exists || !*exists) {
                        return BridgeUnexpected(BridgeErrorCode::MissingField,
                                                "object does not implement required member '" + std::string(req.name) +
                                                        "' of interface '" + std::string(desc->name) + "'");
                    }
                    if (req.isMethod) {
                        auto prop = obj->raw()->getProperty(req.name);
                        if (!prop || !std::holds_alternative<BridgeCallable>(prop->data)) {
                            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                                    "member '" + std::string(req.name) + "' of interface '" +
                                                            std::string(desc->name) + "' must be a function");
                        }
                    }
                }
            }
        }
        return Proxy<I>{std::move(*obj)};
    }
};

template <class T>
    requires ReflectedClassType<std::remove_const_t<T>>
struct MarshalTraits<std::shared_ptr<T>> {
    using Clean = std::remove_const_t<T>;

    static auto toBridge(const std::shared_ptr<T>& v, MarshalContext&) -> Expected<BridgeValue> {
        if (!v) {
            return BridgeValue{nullptr};
        }
        auto owner = CurrentOwnerPluginName();
        auto cell  = RevocableObjectCell::create(std::const_pointer_cast<Clean>(v),
                                                 const_cast<Clean*>(v.get()),
                                                 ClassDescriptorOf<Clean>(),
                                                 std::is_const_v<T>,
                                                 owner,
                                                 AcquirePluginActivity(owner));
        RegisterPluginObjectCell(owner, cell);
        return BridgeValue{std::move(cell)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<std::shared_ptr<T>> {
        if (v.isNull()) {
            return std::shared_ptr<T>{};
        }
        const auto* cellPtr = std::get_if<std::shared_ptr<RevocableObjectCell>>(&v.data);
        if (cellPtr == nullptr || !*cellPtr) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                    "expected object '" + std::string(shortTypeNameOf<Clean>.view()) + "', got " +
                                            std::string(v.kindName()));
        }
        const auto& cell = *cellPtr;
        if (!std::is_const_v<T> && cell->isConst()) {
            return BridgeUnexpected(BridgeErrorCode::ReadonlyViolation,
                                    "cannot pass read-only object '" + std::string(cell->typeName()) +
                                            "' as mutable reference");
        }
        auto [sharedVoid, rawPtr] = cell->shareRaw();
        const auto* desc          = cell->descriptor();
        if (!sharedVoid || rawPtr == nullptr || desc == nullptr) {
            return BridgeUnexpected(BridgeErrorCode::ObjectRevoked,
                                    "object '" + std::string(cell->typeName()) + "' is no longer available");
        }
        void* casted = desc->castTo(rawPtr, typeIdOf<Clean>);
        if (casted == nullptr) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                    "expected object '" + std::string(shortTypeNameOf<Clean>.view()) +
                                            "', got incompatible '" + std::string(desc->name) + "'");
        }
        return std::shared_ptr<T>{std::move(sharedVoid), static_cast<T*>(casted)};
    }
};

template <class T>
    requires ReflectedClassType<std::remove_const_t<T>>
struct MarshalTraits<std::weak_ptr<T>> {
    static auto toBridge(const std::weak_ptr<T>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        return MarshalTraits<std::shared_ptr<T>>::toBridge(v.lock(), ctx);
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<std::weak_ptr<T>> {
        auto sp = MarshalTraits<std::shared_ptr<T>>::fromBridge(v, ctx);
        if (!sp) {
            return Unexpected(std::move(sp).error());
        }
        return std::weak_ptr<T>{*sp};
    }
};

template <class T>
    requires ReflectedClassType<std::remove_const_t<T>>
struct MarshalTraits<Borrowed<T>> {
    using Clean = std::remove_const_t<T>;

    static auto toBridge(const Borrowed<T>& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        if (v.ptr == nullptr) {
            return BridgeValue{nullptr};
        }
        if (ctx.activeLease == nullptr) {
            return BridgeUnexpected(BridgeErrorCode::BorrowExpired,
                                    "borrowed object is only valid during synchronous calls");
        }
        BorrowedObjectHandle handle{
                .rawPtr      = const_cast<Clean*>(v.ptr),
                .descriptor  = ClassDescriptorOf<Clean>(),
                .isConst     = std::is_const_v<T>,
                .ownerPlugin = CurrentOwnerPluginName(),
                .lease       = nullptr,
        };
        auto subLease = std::make_shared<BorrowLease>();
        ctx.activeLease->addRevokeHook([subLease]() noexcept { subLease->revoke(); });
        handle.lease = std::move(subLease);
        return BridgeValue{std::move(handle)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext&) -> Expected<Borrowed<T>> {
        if (v.isNull()) {
            return Borrowed<T>{nullptr};
        }
        if (const auto* borrowed = std::get_if<BorrowedObjectHandle>(&v.data)) {
            if (!borrowed->alive()) {
                return BridgeUnexpected(BridgeErrorCode::BorrowExpired, "borrowed object has expired");
            }
            if (!std::is_const_v<T> && borrowed->isConst) {
                return BridgeUnexpected(BridgeErrorCode::ReadonlyViolation, "cannot mutably borrow a read-only object");
            }
            void* casted = borrowed->descriptor->castTo(borrowed->rawPtr, typeIdOf<Clean>);
            if (casted == nullptr) {
                return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                        "expected borrowed '" + std::string(shortTypeNameOf<Clean>.view()) +
                                                "', got '" + std::string(borrowed->descriptor->name) + "'");
            }
            return Borrowed<T>{static_cast<T*>(casted)};
        }
        if (const auto* cellPtr = std::get_if<std::shared_ptr<RevocableObjectCell>>(&v.data);
            cellPtr != nullptr && *cellPtr) {
            const auto& cell = *cellPtr;
            if (!std::is_const_v<T> && cell->isConst()) {
                return BridgeUnexpected(BridgeErrorCode::ReadonlyViolation, "cannot mutably borrow a read-only object");
            }
            auto [sharedVoid, rawPtr] = cell->shareRaw();
            const auto* desc          = cell->descriptor();
            if (!sharedVoid || rawPtr == nullptr || desc == nullptr || !cell->alive()) {
                return BridgeUnexpected(BridgeErrorCode::ObjectRevoked, "object is no longer available");
            }
            void* casted = desc->castTo(rawPtr, typeIdOf<Clean>);
            if (casted == nullptr) {
                return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                        "expected '" + std::string(shortTypeNameOf<Clean>.view()) + "', got '" +
                                                std::string(desc->name) + "'");
            }
            return Borrowed<T>{static_cast<T*>(casted)};
        }
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                "expected object '" + std::string(shortTypeNameOf<Clean>.view()) + "'");
    }
};

template <ReflectedAggregate T>
struct MarshalTraits<T> {
    static constexpr std::size_t kArity = aggregateArity<T>;

    static auto toBridge(const T& v, MarshalContext& ctx) -> Expected<BridgeValue> {
        BridgeValue::Object obj;
        obj.reserve(kArity);
        const auto           refs = TieAggregate(v);
        std::optional<Error> err;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if constexpr (!isAggregateFieldTransient<T, Is>) {
                            if (err) {
                                return;
                            }
                            constexpr auto kFieldName = aggregateFieldName<T, Is>;
                            auto           fieldVal   = Reflect::ToBridge(std::get<Is>(refs), ctx);
                            if (!fieldVal) {
                                err = PrependErrorPath(std::move(fieldVal).error(), "." + std::string(kFieldName));
                                return;
                            }
                            obj.emplace_back(std::string(kFieldName), std::move(*fieldVal));
                        }
                    }(),
                    ...);
        }(std::make_index_sequence<kArity>{});
        if (err) {
            return Unexpected(*err);
        }
        return BridgeValue{std::move(obj)};
    }

    static auto fromBridge(const BridgeValue& v, MarshalContext& ctx) -> Expected<T>
        requires std::default_initializable<T>
    {
        const auto* obj    = std::get_if<BridgeValue::Object>(&v.data);
        const auto* remote = std::get_if<RemoteObject>(&v.data);
        if (obj == nullptr && (remote == nullptr || !*remote)) {
            return BridgeUnexpected(BridgeErrorCode::TypeMismatch,
                                    "expected object for struct '" + std::string(shortTypeNameOf<T>.view()) +
                                            "', got " + std::string(v.kindName()));
        }

        T                    out{};
        auto                 refs = TieAggregate(out);
        std::optional<Error> err;

        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if constexpr (!isAggregateFieldTransient<T, Is>) {
                            if (err) {
                                return;
                            }
                            constexpr auto kFieldName = aggregateFieldName<T, Is>;
                            using FieldT              = std::remove_cvref_t<decltype(std::get<Is>(refs))>;

                            std::optional<BridgeValue> fetched;
                            const BridgeValue*         fieldPtr = nullptr;

                            if (obj != nullptr) {
                                fieldPtr = v.findField(kFieldName);
                            } else {
                                auto hasProp = (*remote)->hasProperty(kFieldName);
                                if (!hasProp) {
                                    err = PrependErrorPath(std::move(hasProp).error(), "." + std::string(kFieldName));
                                    return;
                                }
                                if (*hasProp) {
                                    auto rawProp = (*remote)->getProperty(kFieldName);
                                    if (!rawProp) {
                                        err = PrependErrorPath(std::move(rawProp).error(),
                                                               "." + std::string(kFieldName));
                                        return;
                                    }
                                    fetched.emplace(std::move(*rawProp));
                                    fieldPtr = &*fetched;
                                }
                            }

                            if (fieldPtr == nullptr) {
                                if constexpr (Detail::IsOptional<FieldT>::value) {
                                    std::get<Is>(refs) = std::nullopt;
                                    return;
                                } else {
                                    err = BridgeError(BridgeErrorCode::MissingField,
                                                      "." + std::string(kFieldName) + ": missing required field in '" +
                                                              std::string(shortTypeNameOf<T>.view()) + "'");
                                    return;
                                }
                            }

                            auto converted = Reflect::FromBridge<FieldT>(*fieldPtr, ctx);
                            if (!converted) {
                                err = PrependErrorPath(std::move(converted).error(), "." + std::string(kFieldName));
                                return;
                            }
                            std::get<Is>(refs) = std::move(*converted);
                        }
                    }(),
                    ...);
        }(std::make_index_sequence<kArity>{});

        if (err) {
            return Unexpected(*err);
        }
        return out;
    }
};

namespace Detail {
    template <class T>
    struct IsTypedBuffer : std::false_type {};

    template <TypedScalarElement U>
    struct IsTypedBuffer<TypedBuffer<U>> : std::true_type {
        using Element                      = std::remove_cv_t<U>;
        static constexpr auto kElementName = TypedBuffer<U>::kElementName;
    };

    template <class T>
    struct IsTypedView : std::false_type {};

    template <TypedScalarElement U>
    struct IsTypedView<TypedView<U>> : std::true_type {
        using Element                      = std::remove_cv_t<U>;
        static constexpr auto kElementName = TypedView<U>::kElementName;
    };

    template <class T>
    struct IsProxy : std::false_type {};

    template <class I>
    struct IsProxy<Proxy<I>> : std::true_type {};

    template <class T>
    struct IsReflectedClassPtr : std::false_type {};

    template <class U>
        requires ReflectedClassType<std::remove_const_t<U>>
    struct IsReflectedClassPtr<std::shared_ptr<U>> : std::true_type {
        using ClassType = std::remove_const_t<U>;
    };

    template <class U>
        requires ReflectedClassType<std::remove_const_t<U>>
    struct IsReflectedClassPtr<std::weak_ptr<U>> : std::true_type {
        using ClassType = std::remove_const_t<U>;
    };

    template <class T>
    struct IsBorrowedClass : std::false_type {};

    template <class U>
        requires ReflectedClassType<std::remove_const_t<U>>
    struct IsBorrowedClass<Borrowed<U>> : std::true_type {
        using ClassType = std::remove_const_t<U>;
    };

    template <class T>
    struct IsSchemaCallable : std::false_type {};

    template <class R, class... Args>
    struct IsSchemaCallable<Callable<R(Args...)>> : std::true_type {
        using ReturnType = R;
        using ArgsTuple  = std::tuple<Args...>;
    };

    template <class R, class... Args>
    struct IsSchemaCallable<std::function<R(Args...)>> : std::true_type {
        using ReturnType = R;
        using ArgsTuple  = std::tuple<Args...>;
    };

    template <class T>
    struct IsArrayContainer : std::false_type {};

    template <class U, class A>
        requires(!std::same_as<U, std::uint8_t>)
    struct IsArrayContainer<std::vector<U, A>> : std::true_type {
        using Element = U;
    };

    template <class U, std::size_t N>
        requires(!std::same_as<U, std::uint8_t>)
    struct IsArrayContainer<std::array<U, N>> : std::true_type {
        using Element = U;
    };

    template <class U, std::size_t E>
        requires(!std::same_as<std::remove_cv_t<U>, std::uint8_t>)
    struct IsArrayContainer<std::span<U, E>> : std::true_type {
        using Element = std::remove_cv_t<U>;
    };

    template <class T>
    struct IsStringMapContainer : std::false_type {};

    template <class V, class C, class A>
    struct IsStringMapContainer<std::map<std::string, V, C, A>> : std::true_type {
        using Value = V;
    };

    template <class V, class H, class E, class A>
    struct IsStringMapContainer<std::unordered_map<std::string, V, H, E, A>> : std::true_type {
        using Value = V;
    };

    template <class T>
    struct IsTupleLike : std::false_type {};

    template <class A, class B>
    struct IsTupleLike<std::pair<A, B>> : std::true_type {
        using Tuple = std::tuple<A, B>;
    };

    template <class... Ts>
    struct IsTupleLike<std::tuple<Ts...>> : std::true_type {
        using Tuple = std::tuple<Ts...>;
    };

    template <class T>
    struct IsVariantContainer : std::false_type {};

    template <class... Ts>
    struct IsVariantContainer<std::variant<Ts...>> : std::true_type {
        using Tuple = std::tuple<Ts...>;
    };
} // namespace Detail

template <class T>
[[nodiscard]] auto SchemaOf() -> const TypeSchema* {
    using Clean = std::remove_cvref_t<T>;
    if constexpr (std::is_void_v<Clean>) {
        static constexpr TypeSchema s{.kind = SchemaKind::Void, .name = "void", .typeId = typeIdOf<void>};
        return &s;
    } else if constexpr (std::same_as<Clean, std::nullptr_t>) {
        static constexpr TypeSchema s{.kind = SchemaKind::Null, .name = "null", .typeId = typeIdOf<std::nullptr_t>};
        return &s;
    } else if constexpr (std::same_as<Clean, bool>) {
        static constexpr TypeSchema s{.kind = SchemaKind::Bool, .name = "boolean", .typeId = typeIdOf<bool>};
        return &s;
    } else if constexpr (std::integral<Clean> && std::is_signed_v<Clean>) {
        static constexpr TypeSchema s{
                .kind = SchemaKind::Int64, .name = shortTypeNameOf<Clean>.view(), .typeId = typeIdOf<Clean>};
        return &s;
    } else if constexpr (std::integral<Clean> && std::is_unsigned_v<Clean>) {
        static constexpr TypeSchema s{
                .kind = SchemaKind::UInt64, .name = shortTypeNameOf<Clean>.view(), .typeId = typeIdOf<Clean>};
        return &s;
    } else if constexpr (std::floating_point<Clean>) {
        static constexpr TypeSchema s{.kind = SchemaKind::Float64, .name = "number", .typeId = typeIdOf<Clean>};
        return &s;
    } else if constexpr (std::is_enum_v<Clean>) {
        static constexpr TypeSchema s{
                .kind        = SchemaKind::Enum,
                .name        = shortTypeNameOf<Clean>.view(),
                .typeId      = typeIdOf<Clean>,
                .enumEntries = EnumDescriptorsOf<Clean>(),
        };
        return &s;
    } else if constexpr (std::same_as<Clean, std::string> || std::same_as<Clean, std::string_view> ||
                         std::same_as<Clean, const char*>) {
        static constexpr TypeSchema s{.kind = SchemaKind::String, .name = "string", .typeId = typeIdOf<std::string>};
        return &s;
    } else if constexpr (std::same_as<Clean, std::vector<std::uint8_t>> ||
                         std::same_as<Clean, std::span<const std::uint8_t>> || std::same_as<Clean, ByteBuffer> ||
                         std::same_as<Clean, ByteView>) {
        static constexpr TypeSchema s{.kind = SchemaKind::Bytes, .name = "bytes", .typeId = typeIdOf<Clean>};
        return &s;
    } else if constexpr (Detail::IsTypedBuffer<Clean>::value) {
        static const TypeSchema s{
                .kind        = SchemaKind::TypedBytes,
                .name        = Detail::IsTypedBuffer<Clean>::kElementName,
                .typeId      = typeIdOf<Clean>,
                .elementType = SchemaOf<typename Detail::IsTypedBuffer<Clean>::Element>(),
        };
        return &s;
    } else if constexpr (Detail::IsTypedView<Clean>::value) {
        static const TypeSchema s{
                .kind        = SchemaKind::TypedBytes,
                .name        = Detail::IsTypedView<Clean>::kElementName,
                .typeId      = typeIdOf<Clean>,
                .elementType = SchemaOf<typename Detail::IsTypedView<Clean>::Element>(),
        };
        return &s;
    } else if constexpr (Detail::IsOptional<Clean>::value) {
        static const TypeSchema s{
                .kind        = SchemaKind::Optional,
                .name        = shortTypeNameOf<Clean>.view(),
                .typeId      = typeIdOf<Clean>,
                .elementType = SchemaOf<typename Clean::value_type>(),
        };
        return &s;
    } else if constexpr (Detail::IsAsync<Clean>::value) {
        static const TypeSchema s{
                .kind        = SchemaKind::Async,
                .name        = "Async",
                .typeId      = typeIdOf<Clean>,
                .elementType = SchemaOf<typename Detail::IsAsync<Clean>::ValueType>(),
        };
        return &s;
    } else if constexpr (Detail::IsReflectedClassPtr<Clean>::value) {
        using C = Detail::IsReflectedClassPtr<Clean>::ClassType;
        static TypeSchema s{
                .kind   = SchemaKind::Class,
                .name   = Detail::ReflectedClassName<C>(),
                .typeId = typeIdOf<C>,
        };
        static std::once_flag initFlag;
        thread_local bool     initializing = false;
        if (!initializing) {
            std::call_once(initFlag, [] {
                initializing = true;
                s.classDesc  = ClassDescriptorOf<C>();
                initializing = false;
            });
        }
        return &s;
    } else if constexpr (ReflectedClassType<Clean>) {
        static TypeSchema s{
                .kind   = SchemaKind::Class,
                .name   = Detail::ReflectedClassName<Clean>(),
                .typeId = typeIdOf<Clean>,
        };
        static std::once_flag initFlag;
        thread_local bool     initializing = false;
        if (!initializing) {
            std::call_once(initFlag, [] {
                initializing = true;
                s.classDesc  = ClassDescriptorOf<Clean>();
                initializing = false;
            });
        }
        return &s;
    } else if constexpr (Detail::IsBorrowedClass<Clean>::value) {
        using C = Detail::IsBorrowedClass<Clean>::ClassType;
        static TypeSchema s{
                .kind   = SchemaKind::BorrowedClass,
                .name   = Detail::ReflectedClassName<C>(),
                .typeId = typeIdOf<Clean>,
        };
        static std::once_flag initFlag;
        thread_local bool     initializing = false;
        if (!initializing) {
            std::call_once(initFlag, [] {
                initializing = true;
                s.classDesc  = ClassDescriptorOf<C>();
                initializing = false;
            });
        }
        return &s;
    } else if constexpr (Detail::IsSchemaCallable<Clean>::value) {
        using Ret  = Detail::IsSchemaCallable<Clean>::ReturnType;
        using Args = Detail::IsSchemaCallable<Clean>::ArgsTuple;
        static const TypeSchema s{
                .kind     = SchemaKind::Callable,
                .name     = "Function",
                .typeId   = typeIdOf<Clean>,
                .callable = Detail::CallableSchemaOf<Ret, Args>(),
        };
        return &s;
    } else if constexpr (std::same_as<Clean, ObjectRef> || Detail::IsProxy<Clean>::value) {
        static constexpr TypeSchema s{.kind = SchemaKind::RemoteObject, .name = "object", .typeId = typeIdOf<Clean>};
        return &s;
    } else if constexpr (Detail::IsArrayContainer<Clean>::value) {
        static const TypeSchema s{
                .kind        = SchemaKind::Array,
                .name        = shortTypeNameOf<Clean>.view(),
                .typeId      = typeIdOf<Clean>,
                .elementType = SchemaOf<typename Detail::IsArrayContainer<Clean>::Element>(),
        };
        return &s;
    } else if constexpr (Detail::IsStringMapContainer<Clean>::value) {
        static const TypeSchema s{
                .kind      = SchemaKind::Map,
                .name      = shortTypeNameOf<Clean>.view(),
                .typeId    = typeIdOf<Clean>,
                .valueType = SchemaOf<typename Detail::IsStringMapContainer<Clean>::Value>(),
        };
        return &s;
    } else if constexpr (Detail::IsTupleLike<Clean>::value) {
        using Tup = Detail::IsTupleLike<Clean>::Tuple;
        static const TypeSchema s{
                .kind      = SchemaKind::Tuple,
                .name      = shortTypeNameOf<Clean>.view(),
                .typeId    = typeIdOf<Clean>,
                .itemTypes = Detail::ParamSchemasOf<Tup>(),
        };
        return &s;
    } else if constexpr (Detail::IsVariantContainer<Clean>::value) {
        using Tup = Detail::IsVariantContainer<Clean>::Tuple;
        static const TypeSchema s{
                .kind      = SchemaKind::Variant,
                .name      = shortTypeNameOf<Clean>.view(),
                .typeId    = typeIdOf<Clean>,
                .itemTypes = Detail::ParamSchemasOf<Tup>(),
        };
        return &s;
    } else if constexpr (requires {
                             { MarshalTraits<Clean>::schema() } -> std::same_as<const TypeSchema*>;
                         }) {
        return MarshalTraits<Clean>::schema();
    } else if constexpr (ReflectedAggregate<Clean>) {
        static constexpr std::size_t kArity = aggregateArity<Clean>;
        struct AggHolder {
            TypeSchema schema{
                    .kind = SchemaKind::Aggregate, .name = shortTypeNameOf<Clean>.view(), .typeId = typeIdOf<Clean>};
            std::array<FieldSchema, kArity> fields{};
        };
        static AggHolder      holder{};
        static std::once_flag initFlag;
        thread_local bool     initializing = false;
        if (!initializing) {
            std::call_once(initFlag, [] {
                initializing = true;
                struct ResetGuard {
                    bool& flag;
                    ~ResetGuard() {
                        flag = false;
                    }
                } guard{initializing};

                [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                    (
                            [&] {
                                using FT          = AggregateFieldType<Clean, Is>;
                                holder.fields[Is] = FieldSchema{
                                        .name        = aggregateFieldName<Clean, Is>,
                                        .type        = SchemaOf<FT>(),
                                        .readonly    = isAggregateFieldReadonly<Clean, Is>,
                                        .optional    = Detail::IsOptional<FT>::value,
                                        .transient   = isAggregateFieldTransient<Clean, Is>,
                                        .description = aggregateFieldDescription<Clean, Is>,
                                };
                            }(),
                            ...);
                }(std::make_index_sequence<kArity>{});
                holder.schema.fields = holder.fields;
            });
        }
        return &holder.schema;
    } else {
        static constexpr TypeSchema s{
                .kind = SchemaKind::Any, .name = shortTypeNameOf<Clean>.view(), .typeId = typeIdOf<Clean>};
        return &s;
    }
}

} // namespace CloverNT::Reflect
