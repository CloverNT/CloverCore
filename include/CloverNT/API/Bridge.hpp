#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/Reflect.hpp>

#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Bridge {

using BridgeHandleId                                   = std::uint64_t;
inline constexpr BridgeHandleId kInvalidBridgeHandleId = 0;

enum class Visibility : std::uint8_t {
    Private = 0, // Visible to all units under the same logical plugin (e.g. Mix#core, Mix#ui, Mix Renderer)
    Public  = 1, // Also visible to external plugins via Bridge::peer("<PluginName>")
};

enum class Exposure : std::uint8_t {
    MainOnly = 0, // Callable/subscribable from C++ and Main-process JS only
    Renderer = 1, // Also directly callable/subscribable from Renderer JS via multiplexed IPC gateway
};

enum class ExecutionPolicy : std::uint8_t {
    Inline     = 0, // Execute directly on caller thread (if thread-safe)
    JsThread   = 1, // Hop to Main JS Isolate thread via dispatcher
    WorkerPool = 2, // Offload execution onto BridgeRuntime background worker pool
};

enum class OverflowPolicy : std::uint8_t {
    DropOldest     = 0, // Evict oldest queued item when capacity is reached
    DropNewest     = 1, // Drop incoming item when capacity is reached
    CoalesceLatest = 2, // Keep only the latest item in queue (ideal for state/telemetry)
    Block          = 3, // Block producer until consumer drains space (forbidden on JS thread -> StreamFull)
};

struct ExposeOptions {
    Visibility visibility{Visibility::Private};
    bool       overwrite{true};
};

struct HandleOptions {
    Visibility      visibility{Visibility::Private};
    Exposure        exposure{Exposure::MainOnly};
    ExecutionPolicy execution{ExecutionPolicy::Inline};
    bool            overwrite{true};
};

struct StreamOptions {
    Visibility     visibility{Visibility::Private};
    Exposure       exposure{Exposure::MainOnly};
    std::size_t    capacity{1024};
    std::size_t    maxBatchSize{64};
    OverflowPolicy overflow{OverflowPolicy::DropOldest};
    bool           overwrite{true};
};

struct SharedMemoryOptions {
    Visibility visibility{Visibility::Private};
    bool       create{true};
};

enum class ScopedHandleKind : std::uint8_t {
    None               = 0,
    RpcHandler         = 1,
    StreamSubscription = 2,
};

class CloverNT_API ScopedHandle final {
public:
    ScopedHandle() noexcept = default;
    ScopedHandle(const BridgeHandleId id, const ScopedHandleKind kind) noexcept : mId(id), mKind(kind) {}

    ScopedHandle(const ScopedHandle&)            = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;

    ScopedHandle(ScopedHandle&& other) noexcept
        : mId(std::exchange(other.mId, kInvalidBridgeHandleId)),
          mKind(std::exchange(other.mKind, ScopedHandleKind::None)) {}

    ScopedHandle& operator=(ScopedHandle&& other) noexcept {
        if (this != &other) {
            reset();
            mId   = std::exchange(other.mId, kInvalidBridgeHandleId);
            mKind = std::exchange(other.mKind, ScopedHandleKind::None);
        }
        return *this;
    }

    ~ScopedHandle() {
        reset();
    }

    [[nodiscard]] auto id() const noexcept -> BridgeHandleId {
        return mId;
    }

    [[nodiscard]] auto kind() const noexcept -> ScopedHandleKind {
        return mKind;
    }

    [[nodiscard]] bool valid() const noexcept {
        return mId != kInvalidBridgeHandleId && mKind != ScopedHandleKind::None;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    auto release() noexcept -> BridgeHandleId {
        mKind = ScopedHandleKind::None;
        return std::exchange(mId, kInvalidBridgeHandleId);
    }

    void reset() noexcept;

private:
    BridgeHandleId   mId{kInvalidBridgeHandleId};
    ScopedHandleKind mKind{ScopedHandleKind::None};
};

namespace Detail {

    struct StreamItem {
        using MaterializeFn = auto (*)(const void* rawPtr) -> Expected<Reflect::BridgeValue>;

        Reflect::TypeId                             nativeTypeId{};
        std::shared_ptr<const void>                 nativePtr;
        MaterializeFn                               materialize{};
        mutable std::optional<Reflect::BridgeValue> bridgeValue;
        mutable std::mutex                          bridgeMutex;

        StreamItem() = default;

        explicit StreamItem(Reflect::BridgeValue val) noexcept : bridgeValue(std::move(val)) {}

        StreamItem(const Reflect::TypeId typeId, std::shared_ptr<const void> ptr, const MaterializeFn matFn) noexcept
            : nativeTypeId(typeId), nativePtr(std::move(ptr)), materialize(matFn) {}

        [[nodiscard]] auto ensureBridgeValue() const -> Expected<const Reflect::BridgeValue*> {
            std::lock_guard lock(bridgeMutex);
            if (bridgeValue.has_value()) {
                return &*bridgeValue;
            }
            if (nativePtr && materialize != nullptr) {
                auto converted = materialize(nativePtr.get());
                if (!converted) {
                    return unexpected(std::move(converted).error());
                }
                bridgeValue.emplace(std::move(*converted));
                return &*bridgeValue;
            }
            bridgeValue.emplace(Reflect::BridgeValue{nullptr});
            return &*bridgeValue;
        }
    };

    using StreamItemPtr = std::shared_ptr<const StreamItem>;

    class CloverNT_API RpcEndpointImpl {
    public:
        RpcEndpointImpl()                                  = default;
        virtual ~RpcEndpointImpl()                         = default;
        RpcEndpointImpl(const RpcEndpointImpl&)            = delete;
        RpcEndpointImpl& operator=(const RpcEndpointImpl&) = delete;

        [[nodiscard]] virtual auto ownerKey() const noexcept -> std::string_view                     = 0;
        [[nodiscard]] virtual auto options() const noexcept -> const HandleOptions&                  = 0;
        [[nodiscard]] virtual auto callableSchema() const noexcept -> const Reflect::CallableSchema* = 0;
        [[nodiscard]] virtual bool supportsWire() const noexcept                                     = 0;
        [[nodiscard]] virtual bool alive() const noexcept                                            = 0;
        virtual void               revoke() noexcept                                                 = 0;

        [[nodiscard]] virtual auto invokeSync(std::span<const Reflect::BridgeValue> args,
                                              Reflect::BorrowLease* activeLease) -> Expected<Reflect::BridgeValue> = 0;

        [[nodiscard]] virtual auto invokeAsync(std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync = 0;

        [[nodiscard]] virtual auto invokeWire(std::span<const std::uint8_t> requestFrame)
                -> Expected<Reflect::ByteBuffer> = 0;

        [[nodiscard]] virtual auto invokeWireAsync(std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync = 0;
    };

    using RpcEndpointPtr = std::shared_ptr<RpcEndpointImpl>;

    class CloverNT_API StreamChannelBackend {
    public:
        StreamChannelBackend()                                       = default;
        virtual ~StreamChannelBackend()                              = default;
        StreamChannelBackend(const StreamChannelBackend&)            = delete;
        StreamChannelBackend& operator=(const StreamChannelBackend&) = delete;

        [[nodiscard]] virtual auto pushItem(StreamItemPtr item) -> Expected<void> = 0;
        virtual void               close() noexcept                               = 0;
        [[nodiscard]] virtual bool isClosed() const noexcept                      = 0;
        [[nodiscard]] virtual auto pending() const noexcept -> std::size_t        = 0;
        [[nodiscard]] virtual auto droppedCount() const noexcept -> std::uint64_t = 0;
    };

    using StreamChannelBackendPtr = std::shared_ptr<StreamChannelBackend>;

    class CloverNT_API StreamSubscriberImpl {
    public:
        StreamSubscriberImpl()                                       = default;
        virtual ~StreamSubscriberImpl()                              = default;
        StreamSubscriberImpl(const StreamSubscriberImpl&)            = delete;
        StreamSubscriberImpl& operator=(const StreamSubscriberImpl&) = delete;

        [[nodiscard]] virtual auto ownerKey() const noexcept -> std::string_view = 0;
        [[nodiscard]] virtual bool wantsJsThread() const noexcept                = 0;
        [[nodiscard]] virtual bool alive() const noexcept                        = 0;
        virtual void               revoke() noexcept                             = 0;
        virtual void               onBatch(std::span<const StreamItemPtr> batch) = 0;
    };

    using StreamSubscriberPtr = std::shared_ptr<StreamSubscriberImpl>;

    template <class T>
    struct UnwrapRpcSyncReturn {
        using Type = T;
    };

    template <class T>
    struct UnwrapRpcSyncReturn<Expected<T>> {
        using Type = T;
    };

    template <class R, class ArgsTuple>
    consteval bool canSupportWireForSignature() {
        using AsyncInfo       = Reflect::Detail::IsAsync<R>;
        using InnerRet        = std::conditional_t<AsyncInfo::value,
                                                   typename UnwrapRpcSyncReturn<typename AsyncInfo::ValueType>::Type,
                                                   typename UnwrapRpcSyncReturn<R>::Type>;
        constexpr bool retOk  = std::is_void_v<InnerRet> || Reflect::WireEncodable<std::remove_cvref_t<InnerRet>>;
        constexpr bool argsOk = []<std::size_t... Is>(std::index_sequence<Is...>) {
            return (Reflect::WireDecodable<std::remove_cvref_t<std::tuple_element_t<Is, ArgsTuple>>> && ...);
        }(std::make_index_sequence<std::tuple_size_v<ArgsTuple>>{});
        return retOk && argsOk;
    }

    template <class Fn, class R, class ArgsTuple>
    class CppRpcEndpoint;

    template <class Fn, class R, class... Args>
    class CppRpcEndpoint<Fn, R, std::tuple<Args...>> final : public RpcEndpointImpl {
    public:
        using DecayedFn                     = std::decay_t<Fn>;
        using ArgsTuple                     = std::tuple<Args...>;
        using DecayedArgsTuple              = std::tuple<std::remove_cvref_t<Args>...>;
        static constexpr bool kSupportsWire = canSupportWireForSignature<R, DecayedArgsTuple>();

        CppRpcEndpoint(std::string ownerKey, const HandleOptions options, DecayedFn fn)
            : mOwnerKey(std::move(ownerKey)),
              mOptions(options),
              mSchema(Reflect::Detail::callableSchemaOf<R, ArgsTuple>()) {
            auto holder   = std::make_shared<DecayedFn>(std::move(fn));
            auto activity = Reflect::acquirePluginActivity(mOwnerKey);
            mCell         = std::make_shared<Reflect::RevocableObjectCell>(
                    holder, holder.get(), nullptr, false, mOwnerKey, std::move(activity), "BridgeRpcEndpoint");
            Reflect::registerPluginObjectCell(mOwnerKey, mCell);
        }

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] auto options() const noexcept -> const HandleOptions& override {
            return mOptions;
        }

        [[nodiscard]] auto callableSchema() const noexcept -> const Reflect::CallableSchema* override {
            return mSchema;
        }

        [[nodiscard]] bool supportsWire() const noexcept override {
            return kSupportsWire;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mCell && mCell->alive();
        }

        void revoke() noexcept override {
            if (mCell) {
                mCell->revoke();
            }
        }

        [[nodiscard]] auto invokeSync(std::span<const Reflect::BridgeValue> args, Reflect::BorrowLease* activeLease)
                -> Expected<Reflect::BridgeValue> override {
            if (!mCell) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "RPC endpoint is no longer available");
            }
            auto pinned = mCell->pin();
            if (!pinned) {
                return unexpected(std::move(pinned).error());
            }

            const Reflect::ScopedOwnerPlugin ownerScope(mOwnerKey);
            if (activeLease == nullptr) {
                std::optional<Reflect::BorrowScopeGuard> localBorrow;
                localBorrow.emplace();
                activeLease = localBorrow->lease().get();
            }
            Reflect::MarshalContext ctx{.activeLease = activeLease};
            auto unpacked = Reflect::Detail::unpackBridgeArgs<ArgsTuple>(args, ctx, std::index_sequence_for<Args...>{});
            if (!unpacked) {
                return unexpected(std::move(unpacked).error());
            }
            auto& callable = *static_cast<DecayedFn*>(pinned->rawPtr);
            return Reflect::Detail::invokeAndMarshalReturn<R>(ctx, [&]() -> decltype(auto) {
                return std::apply([&](auto&... callArgs) -> decltype(auto) { return callable(std::move(callArgs)...); },
                                  *unpacked);
            });
        }

        [[nodiscard]] auto invokeAsync(std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync override {
            auto state = std::make_shared<Reflect::BridgeAsyncState>();
            auto res   = invokeSync(args, nullptr);
            if (!res) {
                state->reject(std::move(res).error());
                return state;
            }
            if (const auto* nested = std::get_if<Reflect::BridgeAsync>(&res->data); nested != nullptr && *nested) {
                return *nested;
            }
            state->resolve(std::move(*res));
            return state;
        }

        [[nodiscard]] auto invokeWire(const std::span<const std::uint8_t> requestFrame)
                -> Expected<Reflect::ByteBuffer> override {
            if constexpr (!kSupportsWire) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::SchemaMismatch,
                                                 "endpoint signature does not support CloverWire binary encoding");
            } else if constexpr (Reflect::Detail::IsAsync<R>::value) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::PromiseReturnedToSyncCaller,
                        "async CloverWire endpoint must be invoked via asynchronous callWireAsync");
            } else {
                if (!mCell) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                     "RPC endpoint is no longer available");
                }
                auto pinned = mCell->pin();
                if (!pinned) {
                    return unexpected(std::move(pinned).error());
                }

                const Reflect::ScopedOwnerPlugin ownerScope(mOwnerKey);
                auto decodedArgs = Reflect::decodeWireArgs<DecayedArgsTuple>(std::as_bytes(requestFrame));
                if (!decodedArgs) {
                    return unexpected(std::move(decodedArgs).error());
                }
                auto& callable = *static_cast<DecayedFn*>(pinned->rawPtr);
                try {
                    if constexpr (std::is_void_v<R>) {
                        std::apply([&](auto&... a) { callable(std::move(a)...); }, *decodedArgs);
                        return Reflect::encodeWireVoid();
                    } else if constexpr (Reflect::Detail::IsExpected<R>::value) {
                        using ValT = Reflect::Detail::IsExpected<R>::ValueType;
                        auto ret   = std::apply([&](auto&... a) { return callable(std::move(a)...); }, *decodedArgs);
                        if (!ret) {
                            return Reflect::encodeWireError(ret.error());
                        }
                        if constexpr (std::is_void_v<ValT>) {
                            return Reflect::encodeWireVoid();
                        } else {
                            return Reflect::encodeWire(*ret);
                        }
                    } else {
                        auto ret = std::apply([&](auto&... a) { return callable(std::move(a)...); }, *decodedArgs);
                        return Reflect::encodeWire(ret);
                    }
                } catch (const std::exception& ex) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, ex.what());
                } catch (...) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     "CloverWire RPC handler threw an unknown exception");
                }
            }
        }

        [[nodiscard]] auto invokeWireAsync(std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync override {
            auto outState = std::make_shared<Reflect::BridgeAsyncState>();
            if constexpr (!kSupportsWire) {
                outState->reject(
                        Reflect::bridgeError(Reflect::BridgeErrorCode::SchemaMismatch,
                                             "endpoint signature does not support CloverWire binary encoding"));
                return outState;
            } else if constexpr (!Reflect::Detail::IsAsync<R>::value) {
                if (auto syncBuf = invokeWire(requestFrame); !syncBuf) {
                    outState->reject(std::move(syncBuf).error());
                } else if (auto bv = Reflect::toBridge(*syncBuf); bv) {
                    outState->resolve(std::move(*bv));
                } else {
                    outState->reject(std::move(bv).error());
                }
                return outState;
            } else {
                if (!mCell) {
                    outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                          "RPC endpoint is no longer available"));
                    return outState;
                }
                auto pinned = mCell->pin();
                if (!pinned) {
                    outState->reject(std::move(pinned).error());
                    return outState;
                }

                const Reflect::ScopedOwnerPlugin ownerScope(mOwnerKey);
                auto decodedArgs = Reflect::decodeWireArgs<DecayedArgsTuple>(std::as_bytes(std::span{requestFrame}));
                if (!decodedArgs) {
                    outState->reject(std::move(decodedArgs).error());
                    return outState;
                }
                auto& callable = *static_cast<DecayedFn*>(pinned->rawPtr);
                try {
                    using ValT   = Reflect::Detail::IsAsync<R>::ValueType;
                    auto asyncOp = std::apply([&](auto&... a) { return callable(std::move(a)...); }, *decodedArgs);
                    const std::string ownerCopy = mOwnerKey;
                    asyncOp.then([outState, ownerCopy](Expected<ValT> outcome) {
                        const Reflect::ScopedOwnerPlugin cbScope(ownerCopy);
                        Expected<Reflect::ByteBuffer>    frame = [&]() -> Expected<Reflect::ByteBuffer> {
                            if (!outcome) {
                                return Reflect::encodeWireError(outcome.error());
                            }
                            if constexpr (std::is_void_v<ValT>) {
                                return Reflect::encodeWireVoid();
                            } else {
                                return Reflect::encodeWire(*outcome);
                            }
                        }();
                        if (!frame) {
                            outState->reject(std::move(frame).error());
                        } else if (auto bv = Reflect::toBridge(*frame); bv) {
                            outState->resolve(std::move(*bv));
                        } else {
                            outState->reject(std::move(bv).error());
                        }
                    });
                    return outState;
                } catch (const std::exception& ex) {
                    outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed, ex.what()));
                    return outState;
                } catch (...) {
                    outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                          "CloverWire async RPC handler threw an unknown exception"));
                    return outState;
                }
            }
        }

    private:
        std::string                                   mOwnerKey;
        HandleOptions                                 mOptions;
        const Reflect::CallableSchema*                mSchema{};
        std::shared_ptr<Reflect::RevocableObjectCell> mCell;
    };

    template <class T, class Fn>
    class CppStreamSubscriber final : public StreamSubscriberImpl {
    public:
        using CleanT    = std::remove_cvref_t<T>;
        using DecayedFn = std::decay_t<Fn>;

        CppStreamSubscriber(std::string ownerKey, DecayedFn fn) : mOwnerKey(std::move(ownerKey)) {
            auto holder   = std::make_shared<DecayedFn>(std::move(fn));
            auto activity = Reflect::acquirePluginActivity(mOwnerKey);
            mCell         = std::make_shared<Reflect::RevocableObjectCell>(
                    holder, holder.get(), nullptr, false, mOwnerKey, std::move(activity), "BridgeStreamSubscriber");
            Reflect::registerPluginObjectCell(mOwnerKey, mCell);
        }

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] bool wantsJsThread() const noexcept override {
            return false;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mCell && mCell->alive();
        }

        void revoke() noexcept override {
            if (mCell) {
                mCell->revoke();
            }
        }

        void onBatch(const std::span<const StreamItemPtr> batch) override {
            if (batch.empty() || !mCell) {
                return;
            }
            auto pinned = mCell->pin();
            if (!pinned) {
                return;
            }

            const Reflect::ScopedOwnerPlugin ownerScope(mOwnerKey);
            std::vector<CleanT>              typedBatch;
            typedBatch.reserve(batch.size());
            for (const auto& itemPtr: batch) {
                if (!itemPtr) {
                    continue;
                }
                if (itemPtr->nativePtr && itemPtr->nativeTypeId == Reflect::typeIdOf<CleanT>) {
                    if constexpr (std::is_copy_constructible_v<CleanT>) {
                        typedBatch.push_back(*static_cast<const CleanT*>(itemPtr->nativePtr.get()));
                        continue;
                    }
                }
                auto bv = itemPtr->ensureBridgeValue();
                if (!bv) {
                    continue;
                }
                auto converted = Reflect::fromBridge<CleanT>(**bv);
                if (converted) {
                    typedBatch.push_back(std::move(*converted));
                }
            }
            if (typedBatch.empty()) {
                return;
            }

            auto& callback = *static_cast<DecayedFn*>(pinned->rawPtr);
            try {
                if constexpr (std::invocable<DecayedFn&, std::span<const CleanT>>) {
                    callback(std::span<const CleanT>(typedBatch));
                } else {
                    for (const auto& elem: typedBatch) {
                        callback(elem);
                    }
                }
            } catch (...) {}
        }

    private:
        std::string                                   mOwnerKey;
        std::shared_ptr<Reflect::RevocableObjectCell> mCell;
    };

    // Out-of-line runtime hooks implemented in BridgeRuntime.cpp
    CloverNT_API auto exposeValueImpl(std::string_view     callerOwnerKey,
                                      std::string_view     name,
                                      Reflect::BridgeValue value,
                                      const ExposeOptions& options) -> Expected<void>;

    CloverNT_API bool unexposeValueImpl(std::string_view callerOwnerKey, std::string_view name) noexcept;

    CloverNT_API bool
    hasValueImpl(std::string_view callerOwnerKey, std::string_view targetPlugin, std::string_view name) noexcept;

    CloverNT_API auto getValueImpl(std::string_view callerOwnerKey,
                                   std::string_view targetPlugin,
                                   std::string_view name) -> Expected<Reflect::BridgeValue>;

    CloverNT_API auto registerRpcImpl(std::string_view callerOwnerKey, std::string_view name, RpcEndpointPtr endpoint)
            -> Expected<BridgeHandleId>;

    CloverNT_API bool unregisterRpcByIdImpl(BridgeHandleId id) noexcept;
    CloverNT_API bool unregisterRpcByNameImpl(std::string_view callerOwnerKey, std::string_view name) noexcept;

    CloverNT_API auto lookupRpcSchemaImpl(std::string_view callerOwnerKey,
                                          std::string_view targetPlugin,
                                          std::string_view name,
                                          bool* outNeedsSnapshot = nullptr) noexcept -> const Reflect::CallableSchema*;

    CloverNT_API auto callRpcSyncImpl(std::string_view                      callerOwnerKey,
                                      std::string_view                      targetPlugin,
                                      std::string_view                      name,
                                      std::span<const Reflect::BridgeValue> args,
                                      Reflect::BorrowLease* activeLease) -> Expected<Reflect::BridgeValue>;

    CloverNT_API auto callRpcAsyncImpl(std::string_view                  callerOwnerKey,
                                       std::string_view                  targetPlugin,
                                       std::string_view                  name,
                                       std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync;

    CloverNT_API auto callRpcWireImpl(std::string_view              callerOwnerKey,
                                      std::string_view              targetPlugin,
                                      std::string_view              name,
                                      std::span<const std::uint8_t> requestFrame) -> Expected<Reflect::ByteBuffer>;

    CloverNT_API auto callRpcWireAsyncImpl(std::string_view              callerOwnerKey,
                                           std::string_view              targetPlugin,
                                           std::string_view              name,
                                           std::span<const std::uint8_t> requestFrame) -> Reflect::BridgeAsync;

    CloverNT_API auto createStreamImpl(std::string_view     callerOwnerKey,
                                       std::string_view     name,
                                       const StreamOptions& options) -> Expected<StreamChannelBackendPtr>;

    CloverNT_API auto openStreamImpl(std::string_view callerOwnerKey,
                                     std::string_view targetPlugin,
                                     std::string_view name) -> Expected<StreamChannelBackendPtr>;

    CloverNT_API auto subscribeStreamImpl(std::string_view    callerOwnerKey,
                                          std::string_view    targetPlugin,
                                          std::string_view    name,
                                          StreamSubscriberPtr subscriber) -> Expected<BridgeHandleId>;

    CloverNT_API bool unsubscribeStreamImpl(BridgeHandleId id) noexcept;

    CloverNT_API auto openSharedMemoryImpl(std::string_view           callerOwnerKey,
                                           std::string_view           targetPlugin,
                                           std::string_view           name,
                                           std::size_t                byteLength,
                                           const SharedMemoryOptions& options) -> Expected<Reflect::ByteBuffer>;

    CloverNT_API bool closeSharedMemoryImpl(std::string_view callerOwnerKey, std::string_view name) noexcept;

    CloverNT_API auto clearPluginImpl(std::string_view ownerKey) -> Expected<void>;
    CloverNT_API auto waitPluginIdleImpl(std::string_view ownerKey) -> Expected<void>;

} // namespace Detail

template <class T>
    requires(Reflect::ToBridgeConvertible<T>)
class Stream final {
public:
    using ValueType = std::remove_cvref_t<T>;

    Stream() = default;
    explicit Stream(Detail::StreamChannelBackendPtr backend) noexcept : mBackend(std::move(backend)) {}

    [[nodiscard]] bool valid() const noexcept {
        return mBackend != nullptr;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    [[nodiscard]] auto push(ValueType item) const -> Expected<void> {
        if (!mBackend) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::StreamClosed, "stream handle is empty");
        }
        auto                                    ptr   = std::make_shared<const ValueType>(std::move(item));
        const Detail::StreamItem::MaterializeFn matFn = +[](const void* rawPtr) -> Expected<Reflect::BridgeValue> {
            return Reflect::toBridge(*static_cast<const ValueType*>(rawPtr));
        };
        auto wrapped = std::make_shared<const Detail::StreamItem>(Reflect::typeIdOf<ValueType>, std::move(ptr), matFn);
        return mBackend->pushItem(std::move(wrapped));
    }

    void close() const noexcept {
        if (mBackend) {
            mBackend->close();
        }
    }

    [[nodiscard]] bool isClosed() const noexcept {
        return !mBackend || mBackend->isClosed();
    }

    [[nodiscard]] auto pending() const noexcept -> std::size_t {
        return mBackend ? mBackend->pending() : 0;
    }

    [[nodiscard]] auto droppedCount() const noexcept -> std::uint64_t {
        return mBackend ? mBackend->droppedCount() : 0;
    }

private:
    Detail::StreamChannelBackendPtr mBackend;
};

template <class T, class Fn>
concept StreamSubscriberCallback = Reflect::FromBridgeConvertible<T> &&
                                   (std::invocable<std::decay_t<Fn>&, std::span<const std::remove_cvref_t<T>>> ||
                                    std::invocable<std::decay_t<Fn>&, const std::remove_cvref_t<T>&>);

class PeerScope final {
public:
    explicit PeerScope(std::string targetPlugin, std::string callerOwnerKey = {})
        : mTargetPlugin(std::move(targetPlugin)), mCallerOwnerKey(std::move(callerOwnerKey)) {}

    [[nodiscard]] auto targetPlugin() const noexcept -> std::string_view {
        return mTargetPlugin;
    }

    [[nodiscard]] bool has(const std::string_view name) const noexcept {
        const auto caller = callerKey();
        return Detail::hasValueImpl(caller, mTargetPlugin, name);
    }

    template <Reflect::FromBridgeConvertible T>
    [[nodiscard]] auto get(const std::string_view name) const -> Expected<T> {
        const auto caller = callerKey();
        auto       raw    = Detail::getValueImpl(caller, mTargetPlugin, name);
        if (!raw) {
            return unexpected(std::move(raw).error());
        }
        return Reflect::fromBridge<T>(*raw);
    }

    template <class R = void, class... Args>
        requires((std::is_void_v<R> || Reflect::FromBridgeConvertible<R>) &&
                 (Reflect::ToBridgeConvertible<Args> && ...))
    [[nodiscard]] auto call(const std::string_view name, const Args&... args) const -> Expected<R> {
        const auto                      caller = callerKey();
        const Reflect::BorrowScopeGuard borrowScope;
        Reflect::MarshalContext         ctx{.activeLease = borrowScope.lease().get()};
        auto                            packed = Reflect::Detail::packBridgeArgs(ctx, args...);
        if (!packed) {
            return unexpected(Reflect::prependErrorPath(std::move(packed).error(), name));
        }
        auto rawRet = Detail::callRpcSyncImpl(caller, mTargetPlugin, name, *packed, borrowScope.lease().get());
        if (!rawRet) {
            return unexpected(std::move(rawRet).error());
        }
        if constexpr (std::is_void_v<R>) {
            return {};
        } else {
            if (std::holds_alternative<Reflect::BridgeAsync>(rawRet->data)) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::PromiseReturnedToSyncCaller,
                        "RPC endpoint '" + std::string(name) +
                                "' returned a Promise where a synchronous return value was expected");
            }
            return Reflect::fromBridge<R>(*rawRet, ctx);
        }
    }

    template <class R = void, class... Args>
        requires((std::is_void_v<R> || Reflect::FromBridgeConvertible<R>) &&
                 (Reflect::ToBridgeConvertible<Args> && ...))
    [[nodiscard]] auto callAsync(const std::string_view name, const Args&... args) const -> Reflect::Async<R> {
        const auto              caller = callerKey();
        Reflect::MarshalContext ctx{};
        auto                    packed = Reflect::Detail::packBridgeArgs(ctx, args...);
        if (!packed) {
            return Reflect::Async<R>::rejected(Reflect::prependErrorPath(std::move(packed).error(), name));
        }
        return Reflect::Async<R>{Detail::callRpcAsyncImpl(caller, mTargetPlugin, name, std::move(*packed))};
    }

    [[nodiscard]] auto callWire(const std::string_view name, const std::span<const std::uint8_t> requestFrame) const
            -> Expected<Reflect::ByteBuffer> {
        const auto caller = callerKey();
        return Detail::callRpcWireImpl(caller, mTargetPlugin, name, requestFrame);
    }

    [[nodiscard]] auto callWireAsync(const std::string_view              name,
                                     const std::span<const std::uint8_t> requestFrame) const
            -> Reflect::Async<Reflect::ByteBuffer> {
        const auto caller = callerKey();
        return Reflect::Async<Reflect::ByteBuffer>{
                Detail::callRpcWireAsyncImpl(caller, mTargetPlugin, name, requestFrame)};
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] auto openStream(const std::string_view name) const -> Expected<Stream<T>> {
        const auto caller  = callerKey();
        auto       backend = Detail::openStreamImpl(caller, mTargetPlugin, name);
        if (!backend) {
            return unexpected(std::move(backend).error());
        }
        return Stream<T>{std::move(*backend)};
    }

    template <class T, class Fn>
        requires StreamSubscriberCallback<T, Fn>
    [[nodiscard]] auto subscribe(const std::string_view name, Fn&& callback) const -> Expected<ScopedHandle> {
        auto caller = callerKey();
        auto sub =
                std::make_shared<Detail::CppStreamSubscriber<T, std::decay_t<Fn>>>(caller, std::forward<Fn>(callback));
        auto id = Detail::subscribeStreamImpl(caller, mTargetPlugin, name, std::move(sub));
        if (!id) {
            return unexpected(std::move(id).error());
        }
        return ScopedHandle{*id, ScopedHandleKind::StreamSubscription};
    }

    [[nodiscard]] auto openSharedMemory(const std::string_view     name,
                                        const std::size_t          byteLength = 0,
                                        const SharedMemoryOptions& options    = {.visibility = Visibility::Public,
                                                                                 .create     = false}) const
            -> Expected<Reflect::ByteBuffer> {
        const auto caller = callerKey();
        return Detail::openSharedMemoryImpl(caller, mTargetPlugin, name, byteLength, options);
    }

private:
    [[nodiscard]] auto callerKey() const -> std::string {
        return mCallerOwnerKey.empty() ? Reflect::currentOwnerPluginName() : mCallerOwnerKey;
    }

    std::string mTargetPlugin;
    std::string mCallerOwnerKey;
};

class CloverNT_API Bridge final {
public:
    Bridge() = delete;

    // =========================================================================
    // 1. Service & Object Registry (expose / get / has / unexpose)
    // =========================================================================

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] static auto expose(const std::string_view name, const T& value, const ExposeOptions& options = {})
            -> Expected<void> {
        const auto owner = Reflect::currentOwnerPluginName();
        auto       bv    = Reflect::toBridge(value);
        if (!bv) {
            return unexpected(Reflect::prependErrorPath(std::move(bv).error(), name));
        }
        return Detail::exposeValueImpl(owner, name, std::move(*bv), options);
    }

    static bool unexpose(const std::string_view name) noexcept {
        const auto owner = Reflect::currentOwnerPluginName();
        return Detail::unexposeValueImpl(owner, name);
    }

    [[nodiscard]] static bool has(const std::string_view name) noexcept {
        const auto owner = Reflect::currentOwnerPluginName();
        return Detail::hasValueImpl(owner, {}, name);
    }

    template <Reflect::FromBridgeConvertible T>
    [[nodiscard]] static auto get(const std::string_view name) -> Expected<T> {
        const auto owner = Reflect::currentOwnerPluginName();
        auto       raw   = Detail::getValueImpl(owner, {}, name);
        if (!raw) {
            return unexpected(std::move(raw).error());
        }
        return Reflect::fromBridge<T>(*raw);
    }

    // =========================================================================
    // 2. Typed & Binary RPC (handle / call / callAsync / callWire)
    // =========================================================================

    template <Reflect::MonomorphicCallable Fn>
    [[nodiscard]] static auto handle(const std::string_view name, Fn&& fn, const HandleOptions& options = {})
            -> Expected<ScopedHandle> {
        using Decayed = std::decay_t<Fn>;
        using Traits  = Reflect::CallableTraits<Decayed>;
        auto owner    = Reflect::currentOwnerPluginName();
        auto endpoint = std::make_shared<
                Detail::CppRpcEndpoint<Decayed, typename Traits::ReturnType, typename Traits::ArgsTuple>>(
                owner, options, std::forward<Fn>(fn));
        auto id = Detail::registerRpcImpl(owner, name, std::move(endpoint));
        if (!id) {
            return unexpected(std::move(id).error());
        }
        return ScopedHandle{*id, ScopedHandleKind::RpcHandler};
    }

    static bool unhandle(const BridgeHandleId id) noexcept {
        return Detail::unregisterRpcByIdImpl(id);
    }

    static bool unhandle(const std::string_view name) noexcept {
        const auto owner = Reflect::currentOwnerPluginName();
        return Detail::unregisterRpcByNameImpl(owner, name);
    }

    template <class R = void, class... Args>
        requires((std::is_void_v<R> || Reflect::FromBridgeConvertible<R>) &&
                 (Reflect::ToBridgeConvertible<Args> && ...))
    [[nodiscard]] static auto call(const std::string_view name, const Args&... args) -> Expected<R> {
        const auto owner = Reflect::currentOwnerPluginName();
        return PeerScope{{}, owner}.call<R>(name, args...);
    }

    template <class R = void, class... Args>
        requires((std::is_void_v<R> || Reflect::FromBridgeConvertible<R>) &&
                 (Reflect::ToBridgeConvertible<Args> && ...))
    [[nodiscard]] static auto callAsync(const std::string_view name, const Args&... args) -> Reflect::Async<R> {
        const auto owner = Reflect::currentOwnerPluginName();
        return PeerScope{{}, owner}.callAsync<R>(name, args...);
    }

    [[nodiscard]] static auto callWire(const std::string_view name, const std::span<const std::uint8_t> requestFrame)
            -> Expected<Reflect::ByteBuffer> {
        const auto owner = Reflect::currentOwnerPluginName();
        return Detail::callRpcWireImpl(owner, {}, name, requestFrame);
    }

    [[nodiscard]] static auto callWireAsync(const std::string_view              name,
                                            const std::span<const std::uint8_t> requestFrame)
            -> Reflect::Async<Reflect::ByteBuffer> {
        const auto owner = Reflect::currentOwnerPluginName();
        return Reflect::Async<Reflect::ByteBuffer>{Detail::callRpcWireAsyncImpl(owner, {}, name, requestFrame)};
    }

    // =========================================================================
    // 3. High-Throughput Bounded MPSC Stream<T>
    // =========================================================================

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] static auto createStream(const std::string_view name, const StreamOptions& options = {})
            -> Expected<Stream<T>> {
        const auto owner   = Reflect::currentOwnerPluginName();
        auto       backend = Detail::createStreamImpl(owner, name, options);
        if (!backend) {
            return unexpected(std::move(backend).error());
        }
        return Stream<T>{std::move(*backend)};
    }

    template <Reflect::ToBridgeConvertible T>
    [[nodiscard]] static auto openStream(const std::string_view name) -> Expected<Stream<T>> {
        const auto owner   = Reflect::currentOwnerPluginName();
        auto       backend = Detail::openStreamImpl(owner, {}, name);
        if (!backend) {
            return unexpected(std::move(backend).error());
        }
        return Stream<T>{std::move(*backend)};
    }

    template <class T, class Fn>
        requires StreamSubscriberCallback<T, Fn>
    [[nodiscard]] static auto subscribe(const std::string_view name, Fn&& callback) -> Expected<ScopedHandle> {
        auto owner = Reflect::currentOwnerPluginName();
        auto sub =
                std::make_shared<Detail::CppStreamSubscriber<T, std::decay_t<Fn>>>(owner, std::forward<Fn>(callback));
        auto id = Detail::subscribeStreamImpl(owner, {}, name, std::move(sub));
        if (!id) {
            return unexpected(std::move(id).error());
        }
        return ScopedHandle{*id, ScopedHandleKind::StreamSubscription};
    }

    static bool unsubscribe(const BridgeHandleId id) noexcept {
        return Detail::unsubscribeStreamImpl(id);
    }

    // =========================================================================
    // 4. Zero-Latency Named SharedMemory (SharedArrayBuffer)
    // =========================================================================

    [[nodiscard]] static auto
    openSharedMemory(const std::string_view name, const std::size_t byteLength, const SharedMemoryOptions& options = {})
            -> Expected<Reflect::ByteBuffer> {
        const auto owner = Reflect::currentOwnerPluginName();
        return Detail::openSharedMemoryImpl(owner, {}, name, byteLength, options);
    }

    static bool closeSharedMemory(const std::string_view name) noexcept {
        const auto owner = Reflect::currentOwnerPluginName();
        return Detail::closeSharedMemoryImpl(owner, name);
    }

    // =========================================================================
    // 5. Cross-Plugin Access & Lifecycle
    // =========================================================================

    [[nodiscard]] static auto peer(const std::string_view targetPlugin) -> PeerScope {
        return PeerScope{std::string(targetPlugin), Reflect::currentOwnerPluginName()};
    }

    [[nodiscard]] static auto clearPlugin(const std::string_view ownerKey) -> Expected<void> {
        return Detail::clearPluginImpl(ownerKey);
    }

    [[nodiscard]] static auto waitPluginIdle(const std::string_view ownerKey) -> Expected<void> {
        return Detail::waitPluginIdleImpl(ownerKey);
    }
};

} // namespace CloverNT::Bridge
